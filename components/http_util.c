#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <time.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "civil_time.h"
#include "gunzip.h"
#include "http_util.h"

/* A failure sooner than this is a dead connection, not a slow server. */
#define HTTP_QUICK_FAIL_US (3 * 1000 * 1000)

void http_buf_reset(http_buf_t *b)
{
    b->len = 0;
    if (b->buf != NULL) {
        b->buf[0] = '\0';
    }
}

void http_buf_free(http_buf_t *b)
{
    heap_caps_free(b->buf);
    b->buf = NULL;
    b->len = b->cap = 0;
}

esp_err_t http_buf_append(http_buf_t *b, const void *data, size_t len, const char *tag)
{
    const size_t need = b->len + len + 1;
    if (need > b->max) {
        ESP_LOGE(tag, "Response over %u bytes, aborting", (unsigned)b->max);
        return ESP_FAIL;
    }
    if (need > b->cap) {
        /* Doubling: a realloc per chunk would copy the body over and over. */
        size_t cap = b->cap ? b->cap * 2 : 16 * 1024;
        while (cap < need) {
            cap *= 2;
        }
        char *nb = heap_caps_realloc(b->buf, cap, MALLOC_CAP_SPIRAM);
        if (nb == NULL) {
            ESP_LOGE(tag, "Out of memory growing response buffer to %u", (unsigned)cap);
            return ESP_FAIL;
        }
        b->buf = nb;
        b->cap = cap;
    }
    memcpy(b->buf + b->len, data, len);
    b->len += len;
    b->buf[b->len] = '\0';
    return ESP_OK;
}

bool http_retry_worthwhile(bool reused, int64_t started_us)
{
    return reused && esp_timer_get_time() - started_us < HTTP_QUICK_FAIL_US;
}

static void *json_malloc(size_t sz)
{
    return heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
}

static void json_free(void *ptr)
{
    heap_caps_free(ptr);
}

void json_use_psram(void)
{
    static bool done;
    if (!done) {
        done = true;
        cJSON_Hooks hooks = { .malloc_fn = json_malloc, .free_fn = json_free };
        cJSON_InitHooks(&hooks);
    }
}

/* Whether a date and time read from a server are in range: they come from
 * the network, and out-of-range ones would overflow the arithmetic. */
static bool civil_ok(int y, int mo, int d, int h, int mi, int se)
{
    return y >= 1900 && y <= 2200 && mo >= 1 && mo <= 12 && d >= 1 && d <= 31 && h >= 0 && h <= 23 && mi >= 0 &&
           mi <= 59 && se >= 0 && se <= 60;
}

int64_t iso8601_to_epoch(const char *s)
{
    int y, mo, d, h, mi, se, n = 0;
    if (s == NULL || sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &mo, &d, &h, &mi, &se, &n) != 6 ||
        !civil_ok(y, mo, d, h, mi, se)) {
        return 0;
    }
    const char *z = s + n;
    if (*z == '.') { /* fractional seconds */
        z++;
        while (isdigit((unsigned char)*z)) {
            z++;
        }
    }
    int off = 0;
    if (*z == '+' || *z == '-') {
        int oh = 0, om = 0;
        sscanf(z + 1, "%2d:%2d", &oh, &om);
        if (oh < 0 || oh > 23 || om < 0 || om > 59) {
            return 0;
        }
        off = (oh * 60 + om) * 60 * (*z == '-' ? -1 : 1);
    }
    return days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + se - off;
}

int64_t http_date_to_epoch(const char *s)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4];
    int d, y, h, mi, se;
    if (s == NULL || sscanf(s, "%*3s, %2d %3s %4d %2d:%2d:%2d", &d, mon, &y, &h, &mi, &se) != 6 ||
        !civil_ok(y, 1, d, h, mi, se)) {
        return 0;
    }
    const char *m = strstr(months, mon);
    if (m == NULL || strlen(mon) != 3) {
        return 0;
    }
    return days_from_civil(y, (int)(m - months) / 3 + 1, d) * 86400 + h * 3600 + mi * 60 + se;
}

typedef struct {
    http_buf_t buf;
    http_cache_t *cache; /* where Last-Modified/Expires go, or NULL */
    bool gzip;           /* this reply is compressed */
    gunzip_t *gz;        /* unpacking it */
    int gz_state;        /* gunzip_feed's last answer */
    bool bad;            /* a piece was lost: the rest is no use */
} get_ctx_t;

/* The clock counts as set from this date on (as main's PLAUSIBLE_EPOCH_S). */
#define CLOCK_PLAUSIBLE_S 1672531200
static time_t s_clock_from_http;

time_t http_clock_set_at(void)
{
    return s_clock_from_http;
}

/* Until NTP has answered, a response's Date sets the clock. */
static void clock_from_date(const char *value)
{
    if (time(NULL) > CLOCK_PLAUSIBLE_S) {
        return;
    }
    const int64_t t = http_date_to_epoch(value);
    if (t > CLOCK_PLAUSIBLE_S) {
        struct timeval tv = { .tv_sec = (time_t)t };
        settimeofday(&tv, NULL);
        s_clock_from_http = (time_t)t;
        ESP_LOGI("http_util", "Clock set from an HTTP Date header");
    }
}

static bool take_unpacked(void *arg, const uint8_t *p, size_t n)
{
    return http_buf_append(arg, p, n, "http_util") == ESP_OK;
}

/* A piece of a 200's body, unpacked if it is compressed. */
static esp_err_t take_piece(get_ctx_t *ctx, esp_http_client_event_t *evt)
{
    if (ctx->gzip) {
        if (ctx->gz == NULL && (ctx->gz = gunzip_open()) == NULL) {
            ESP_LOGE("http_util", "No memory to unpack the reply");
            return ESP_FAIL;
        }
        ctx->gz_state = gunzip_feed(ctx->gz, evt->data, (size_t)evt->data_len, take_unpacked, &ctx->buf);
        return ctx->gz_state < 0 ? ESP_FAIL : ESP_OK;
    }
    if (ctx->buf.buf == NULL) {
        /* The length is known: room for just that, rather than doubling. */
        const int64_t len = esp_http_client_get_content_length(evt->client);
        if (len > 0 && (uint64_t)len < ctx->buf.max &&
            (ctx->buf.buf = heap_caps_malloc((size_t)len + 1, MALLOC_CAP_SPIRAM)) != NULL) {
            ctx->buf.cap = (size_t)len + 1;
        }
    }
    return http_buf_append(&ctx->buf, evt->data, evt->data_len, "http_util");
}

/* The client goes on with the next piece whatever is answered here, so a
 * piece lost is remembered: the body would have a hole in it. */
static esp_err_t take_body(get_ctx_t *ctx, esp_http_client_event_t *evt)
{
    if (!ctx->bad) {
        ctx->bad = take_piece(ctx, evt) != ESP_OK;
    }
    return ctx->bad ? ESP_FAIL : ESP_OK;
}

static esp_err_t get_body_handler(esp_http_client_event_t *evt)
{
    get_ctx_t *ctx = evt->user_data;
    if (evt->event_id == HTTP_EVENT_HEADER_SENT) {
        ctx->gzip = false; /* another reply: after a redirect */
        return ESP_OK;
    }
    if (evt->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(evt->header_key, "Content-Encoding") == 0) {
        ctx->gzip = strcasecmp(evt->header_value, "gzip") == 0;
        return ESP_OK;
    }
    if (evt->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(evt->header_key, "Date") == 0) {
        clock_from_date(evt->header_value);
        return ESP_OK;
    }
    if (evt->event_id == HTTP_EVENT_ON_HEADER && ctx->cache != NULL) {
        if (strcasecmp(evt->header_key, "Last-Modified") == 0) {
            snprintf(ctx->cache->last_modified, sizeof(ctx->cache->last_modified), "%s", evt->header_value);
        } else if (strcasecmp(evt->header_key, "Expires") == 0) {
            ctx->cache->expires = http_date_to_epoch(evt->header_value);
        }
        return ESP_OK;
    }
    /* Only a 200's body: an error page over the cap would be logged as too
     * long instead of by its status. */
    if (evt->event_id != HTTP_EVENT_ON_DATA || esp_http_client_get_status_code(evt->client) != 200) {
        return ESP_OK;
    }
    return take_body(ctx, evt);
}

/* The kept-alive connection to api.met.no (see http_met_close). */
#define MET_PREFIX "https://api.met.no/"
static http_kept_t s_met;

void http_kept_park(http_kept_t *k)
{
    if (k->client != NULL && k->open) {
        esp_http_client_close(k->client);
    }
    k->open = false;
}

void http_kept_drop(http_kept_t *k)
{
    if (k->client != NULL) {
        esp_http_client_cleanup(k->client);
    }
    k->client = NULL;
    k->open = false;
}

void http_met_close(void)
{
    http_kept_park(&s_met);
}

/* One GET of `url` into ctx, over `kept`'s connection (NULL: one of its
 * own), with more `headers` (name, value, ..., NULL; or NULL). ESP_OK and
 * the status in *status, or the transport error. */
static esp_err_t get_once(http_kept_t *kept, const char *url, const char *user_agent, int timeout_ms, bool verify,
                          const char *if_modified_since, const char *const *headers, get_ctx_t *ctx, int *status)
{
    esp_http_client_handle_t client = kept != NULL ? kept->client : NULL;
    if (client == NULL) {
        const esp_http_client_config_t config = {
            .url = url,
            .event_handler = get_body_handler,
            .user_data = ctx,
            .timeout_ms = timeout_ms,
            .keep_alive_enable = kept != NULL,
            .crt_bundle_attach = verify ? esp_crt_bundle_attach : NULL,
            .buffer_size = 2048, /* over 1 KB: in PSRAM */
            .buffer_size_tx = 1024, /* a signed ask's headers are over the 512 there are */
            /* The next connection resumes this one's TLS session. */
            .save_client_session = kept != NULL && strncmp(url, "https://", 8) == 0,
        };
        client = esp_http_client_init(&config);
        if (client == NULL) {
            return ESP_FAIL;
        }
        if (kept != NULL) {
            kept->client = client;
        }
    } else {
        esp_http_client_set_url(client, url);
        esp_http_client_set_user_data(client, ctx);
        esp_http_client_set_timeout_ms(client, timeout_ms);
    }
    esp_http_client_set_header(client, "User-Agent", user_agent);
    esp_http_client_set_header(client, "Accept-Encoding", "gzip");
    if (if_modified_since != NULL && if_modified_since[0] != '\0') {
        esp_http_client_set_header(client, "If-Modified-Since", if_modified_since);
    } else {
        esp_http_client_delete_header(client, "If-Modified-Since");
    }
    for (int i = 0; headers != NULL && headers[i] != NULL && headers[i + 1] != NULL; i += 2) {
        esp_http_client_set_header(client, headers[i], headers[i + 1]);
    }
    esp_err_t err = esp_http_client_perform(client);
    *status = esp_http_client_get_status_code(client);
    if (ctx->gz != NULL) {
        gunzip_close(ctx->gz);
        ctx->gz = NULL;
        if (err == ESP_OK && !ctx->bad && ctx->gz_state != 1) {
            ESP_LOGE("http_util", "The compressed reply ended early");
            err = ESP_FAIL;
        }
    }
    if (err == ESP_OK && ctx->bad) {
        ESP_LOGE("http_util", "The reply couldn't be kept whole");
        err = ESP_FAIL;
    }
    if (kept == NULL) {
        esp_http_client_cleanup(client);
    } else if (err != ESP_OK) {
        http_kept_drop(kept); /* may be half-dead: start clean next time */
    } else {
        kept->open = true;
    }
    return err;
}

esp_err_t http_get_kept(http_kept_t *kept, const char *url, const char *user_agent, int timeout_ms, bool verify,
                        http_buf_t *b, const char *tag, const char *const *headers, bool *stale)
{
    const bool reused = kept->client != NULL && kept->open;
    const int64_t started = esp_timer_get_time();
    get_ctx_t ctx = { .buf = { .max = b->max } };
    int status = 0;
    *stale = false;
    const esp_err_t err = get_once(kept, url, user_agent, timeout_ms, verify, NULL, headers, &ctx, &status);
    if (err != ESP_OK) {
        http_buf_free(&ctx.buf);
        *stale = http_retry_worthwhile(reused, started);
        if (!*stale) {
            ESP_LOGE(tag, "HTTP request failed: %s", esp_err_to_name(err));
        }
        return err;
    }
    if (status != 200) {
        http_buf_free(&ctx.buf);
        ESP_LOGE(tag, "Unexpected HTTP status %d", status);
        return ESP_FAIL;
    }
    http_buf_free(b);
    *b = ctx.buf;
    return ESP_OK;
}

esp_err_t http_get_body_cached(const char *url, const char *user_agent, int timeout_ms, size_t max, char **body,
                               const char *tag, http_cache_t *cache, bool ignore_expires)
{
    *body = NULL;
    const time_t now = time(NULL);
    if (cache != NULL && !ignore_expires && cache->expires != 0 && now < cache->expires) {
        return HTTP_NOT_MODIFIED; /* not expired yet: don't even ask */
    }
    /* The headers of a 304 or a new body replace these. */
    http_cache_t fresh = { 0 };
    get_ctx_t ctx = { .buf = { .max = max }, .cache = cache ? &fresh : NULL };
    const char *ims = cache != NULL ? cache->last_modified : NULL;
    http_kept_t *kept = strncmp(url, MET_PREFIX, strlen(MET_PREFIX)) == 0 ? &s_met : NULL;
    const bool reused = kept != NULL && kept->client != NULL && kept->open;
    const int64_t started = esp_timer_get_time();
    int status = 0;
    esp_err_t err = get_once(kept, url, user_agent, timeout_ms, false, ims, NULL, &ctx, &status);
    if (err != ESP_OK && http_retry_worthwhile(reused, started)) {
        /* The server closed the kept connection while it was idle. */
        http_buf_free(&ctx.buf);
        ctx = (get_ctx_t){ .buf = { .max = max }, .cache = cache ? &fresh : NULL };
        fresh = (http_cache_t){ 0 };
        err = get_once(kept, url, user_agent, timeout_ms, false, ims, NULL, &ctx, &status);
    }
    http_buf_t b = ctx.buf;

    if (err == ESP_OK && status == 304 && cache != NULL) {
        cache->expires = fresh.expires;
        http_buf_free(&b);
        return HTTP_NOT_MODIFIED;
    }
    if (err != ESP_OK) {
        ESP_LOGE(tag, "HTTP request failed: %s", esp_err_to_name(err));
    } else if (status != 200) {
        ESP_LOGE(tag, "Unexpected HTTP status %d", status);
        err = ESP_FAIL;
    } else if (b.buf == NULL) {
        err = ESP_FAIL;
    }
    if (err != ESP_OK) {
        http_buf_free(&b);
        return err;
    }
    if (cache != NULL) {
        *cache = fresh;
    }
    *body = b.buf;
    return ESP_OK;
}

esp_err_t http_get_body(const char *url, const char *user_agent, int timeout_ms, size_t max, char **body,
                        const char *tag)
{
    return http_get_body_cached(url, user_agent, timeout_ms, max, body, tag, NULL, false);
}

#define STREAM_PIECE     2048
#define STREAM_REDIRECTS 5

/* http_get_stream, with room in `reserve` (if not NULL) for the body its
 * Content-Length says is coming. */
static esp_err_t get_stream(const char *url, const char *user_agent, int timeout_ms, size_t max, bool verify,
                            bool (*chunk)(const char *data, size_t len, void *ctx), void *ctx, const char *tag,
                            http_buf_t *reserve, const char *const *headers)
{
    const esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = timeout_ms,
        .crt_bundle_attach = verify ? esp_crt_bundle_attach : NULL,
        .buffer_size = 2048,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return ESP_FAIL;
    }
    esp_http_client_set_header(client, "User-Agent", user_agent);
    for (int i = 0; headers != NULL && headers[i] != NULL && headers[i + 1] != NULL; i += 2) {
        esp_http_client_set_header(client, headers[i], headers[i + 1]);
    }
    char *piece = heap_caps_malloc(STREAM_PIECE, MALLOC_CAP_SPIRAM);
    esp_err_t err = piece ? ESP_OK : ESP_ERR_NO_MEM;
    int status = 0;
    int64_t length = 0;
    for (int hop = 0; err == ESP_OK && hop <= STREAM_REDIRECTS; hop++) {
        if ((err = esp_http_client_open(client, 0)) != ESP_OK) {
            break;
        }
        length = esp_http_client_fetch_headers(client);
        status = esp_http_client_get_status_code(client);
        if (status >= 301 && status <= 308 && status != 304 && hop < STREAM_REDIRECTS) {
            esp_http_client_set_redirection(client); /* the Location becomes the URL */
            esp_http_client_close(client);
            continue;
        }
        break;
    }
    size_t total = 0;
    if (err == ESP_OK && status == 200 && reserve && length > 0 && (uint64_t)length < max &&
        (size_t)length + 1 > reserve->cap) {
        char *nb = heap_caps_realloc(reserve->buf, (size_t)length + 1, MALLOC_CAP_SPIRAM);
        if (nb) { /* else grown as it comes, if it can be */
            reserve->buf = nb;
            reserve->cap = (size_t)length + 1;
        }
    }
    if (err == ESP_OK && status == 200) {
        for (;;) {
            const int n = esp_http_client_read(client, piece, STREAM_PIECE);
            if (n < 0) {
                err = ESP_FAIL;
                ESP_LOGE(tag, "Reading the reply failed");
                break;
            }
            if (n == 0) {
                if (!esp_http_client_is_complete_data_received(client)) {
                    err = ESP_FAIL;
                    ESP_LOGE(tag, "The reply ended early");
                }
                break;
            }
            total += (size_t)n;
            if (total > max) {
                ESP_LOGE(tag, "Reply over %u bytes, stopping", (unsigned)max);
                err = ESP_FAIL;
                break;
            }
            if (!chunk(piece, (size_t)n, ctx)) {
                err = ESP_FAIL;
                break;
            }
        }
    } else if (err == ESP_OK) {
        ESP_LOGE(tag, "Unexpected HTTP status %d", status);
        err = ESP_FAIL;
    } else {
        ESP_LOGE(tag, "HTTP request failed: %s", esp_err_to_name(err));
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    heap_caps_free(piece);
    return err;
}

esp_err_t http_get_stream(const char *url, const char *user_agent, int timeout_ms, size_t max, bool verify,
                          bool (*chunk)(const char *data, size_t len, void *ctx), void *ctx, const char *tag)
{
    return get_stream(url, user_agent, timeout_ms, max, verify, chunk, ctx, tag, NULL, NULL);
}

typedef struct {
    http_buf_t *b;
    const char *tag;
} buf_ctx_t;

static bool buf_chunk(const char *data, size_t len, void *ctx)
{
    const buf_ctx_t *c = ctx;
    return http_buf_append(c->b, data, len, c->tag) == ESP_OK;
}

esp_err_t http_get_buf(const char *url, const char *user_agent, int timeout_ms, bool verify, http_buf_t *b,
                       const char *tag)
{
    return http_get_buf_hdrs(url, user_agent, timeout_ms, verify, b, tag, NULL);
}

esp_err_t http_get_buf_hdrs(const char *url, const char *user_agent, int timeout_ms, bool verify, http_buf_t *b,
                            const char *tag, const char *const *headers)
{
    buf_ctx_t c = { b, tag };
    return get_stream(url, user_agent, timeout_ms, b->max, verify, buf_chunk, &c, tag, b, headers);
}
