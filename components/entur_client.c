#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "entur_client.h"

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "http_util.h"

static const char *TAG = "entur_client";

#define ENTUR_JP_URL          "https://api.entur.io/journey-planner/v3/graphql"
/* Entur asks every client to identify itself as "<company>-<application>". */
#define ENTUR_CLIENT_NAME     "trondve-multidisplay"
#define ENTUR_HTTP_TIMEOUT_MS 15000
/* Departures asked for per stop, at most. */
#define ENTUR_MAX_CALLS       200
/* ~450 bytes per call; at most ENTUR_MAX_STOPS * ENTUR_MAX_CALLS calls. */
#define ENTUR_MAX_RESPONSE_LEN (512 * 1024)


/* --------------------------------------------------------------------------
 * Selection text
 * ------------------------------------------------------------------------ */

/* Entur IDs are "CODESPACE:Type:Value"; allowing only these characters also
 * keeps them safe to put straight into the GraphQL query text. */
static bool id_char_ok(char c)
{
    return isalnum((unsigned char)c) || c == ':' || c == '_' || c == '-' || c == '.';
}

/* Copy [s, e) trimmed of spaces into dst; false if empty, too long or with a
 * character an ID can't have. */
static bool take_id(const char *s, const char *e, char *dst, size_t dst_len)
{
    while (s < e && isspace((unsigned char)*s)) s++;
    while (e > s && isspace((unsigned char)e[-1])) e--;
    size_t n = (size_t)(e - s);
    if (n == 0 || n >= dst_len) {
        return false;
    }
    for (const char *c = s; c < e; c++) {
        if (!id_char_ok(*c)) {
            return false;
        }
    }
    memcpy(dst, s, n);
    dst[n] = '\0';
    return true;
}

static const char *find_in(const char *s, const char *e, char c)
{
    const char *p = memchr(s, c, (size_t)(e - s));
    return p ? p : e;
}

/* The direction after a line ID's '/': "in", "out", or "v<stop>[+<stop>]". */
static void parse_direction(const char *s, const char *e, entur_line_sel_t *line)
{
    while (s < e && isspace((unsigned char)*s)) s++;
    while (e > s && isspace((unsigned char)e[-1])) e--;
    char dir[48];
    size_t n = (size_t)(e - s);
    if (n == 0 || n >= sizeof(dir)) {
        return;
    }
    memcpy(dir, s, n);
    dir[n] = '\0';
    if (strcasecmp(dir, "in") == 0 || strcasecmp(dir, "inbound") == 0) {
        line->dirs = ENTUR_DIR_IN;
    } else if (strcasecmp(dir, "out") == 0 || strcasecmp(dir, "outbound") == 0) {
        line->dirs = ENTUR_DIR_OUT;
    } else if (dir[0] == 'v' || dir[0] == 'V') {
        const char *p = dir + 1;
        while (isdigit((unsigned char)*p) && line->via_count < ENTUR_MAX_VIA) {
            char *end;
            line->via[line->via_count++] = (uint32_t)strtoul(p, &end, 10);
            p = (*end == '+') ? end + 1 : end;
        }
        if (*p != '\0') {
            ESP_LOGW(TAG, "%s: bad direction '%s'", line->id, dir);
            line->via_count = 0;
        }
    }
}

/* The '#' entry's heading names, '|' between them, in [s, e). Each keeps
 * its place (a line's "#n" counts them), cut short to fit at a whole UTF-8
 * character. */
static void parse_sections(const char *s, const char *e, entur_selection_t *out)
{
    while (s <= e && out->section_count < ENTUR_MAX_SECTIONS) {
        const char *n_end = find_in(s, e, '|');
        const char *a = s, *b = n_end;
        while (a < b && isspace((unsigned char)*a)) a++;
        while (b > a && isspace((unsigned char)b[-1])) b--;
        size_t n = (size_t)(b - a);
        if (n >= ENTUR_SECTION_MAX) {
            n = ENTUR_SECTION_MAX - 1;
            while (n > 0 && ((unsigned char)a[n] & 0xC0) == 0x80) {
                n--; /* not in the middle of a character */
            }
        }
        char *dst = out->section[out->section_count++];
        memcpy(dst, a, n);
        dst[n] = '\0';
        s = n_end + 1;
    }
}

bool entur_parse_selection(const char *text, entur_selection_t *out)
{
    memset(out, 0, sizeof(*out));
    if (text == NULL) {
        return false;
    }
    const char *p = text;
    const char *end = text + strlen(text);
    while (p < end) {
        const char *stop_end = find_in(p, end, ';');
        const char *eq = find_in(p, stop_end, '=');
        const char *first = p;
        while (first < stop_end && isspace((unsigned char)*first)) first++;
        if (first < stop_end && *first == '#') {
            if (out->section_count == 0) {
                parse_sections(first + 1, stop_end, out);
            }
            p = stop_end + 1;
            continue;
        }
        if (out->stop_count >= ENTUR_MAX_STOPS) {
            ESP_LOGW(TAG, "more than %d stops; the rest are ignored", ENTUR_MAX_STOPS);
            break;
        }
        entur_stop_sel_t *st = &out->stops[out->stop_count];
        char id[ENTUR_ID_MAX];
        const char *at = find_in(p, eq, '@');
        if (take_id(p, at, id, sizeof(id))) {
            if (at < eq) {
                const long h = strtol(at + 1, NULL, 10);
                if (h >= 0 && h <= ENTUR_START_MAX_H) {
                    st->start_h = (uint8_t)h;
                } else {
                    ESP_LOGW(TAG, "%s: bad start '%.*s'", id, (int)(eq - at), at);
                }
            }
            bool digits = true;
            for (const char *c = id; *c; c++) {
                digits &= isdigit((unsigned char)*c) != 0;
            }
            if (digits) {
                snprintf(st->stop_id, sizeof(st->stop_id), "NSR:StopPlace:%.25s", id);
            } else {
                snprintf(st->stop_id, sizeof(st->stop_id), "%s", id);
            }
            const char *l = (eq < stop_end) ? eq + 1 : stop_end;
            while (l < stop_end) {
                const char *l_end = find_in(l, stop_end, ',');
                const char *hash = find_in(l, l_end, '#');
                const char *slash = find_in(l, hash, '/');
                entur_line_sel_t line = { 0 };
                if (take_id(l, slash, line.id, sizeof(line.id))) {
                    if (slash < hash) {
                        parse_direction(slash + 1, hash, &line);
                    }
                    if (hash < l_end) {
                        const long sec = strtol(hash + 1, NULL, 10);
                        line.section = (sec > 0 && sec <= ENTUR_MAX_SECTIONS) ? (uint8_t)sec : 0;
                    }
                    if (st->line_count < ENTUR_MAX_LINES) {
                        st->lines[st->line_count++] = line;
                    } else {
                        ESP_LOGW(TAG, "%s: more than %d lines; %s ignored", st->stop_id, ENTUR_MAX_LINES, line.id);
                    }
                } else if (l_end > l) {
                    ESP_LOGW(TAG, "%s: bad line entry '%.*s'", st->stop_id, (int)(l_end - l), l);
                }
                l = l_end + 1;
            }
            out->stop_count++;
        } else if (eq > p) {
            ESP_LOGW(TAG, "bad stop entry '%.*s'", (int)(stop_end - p), p);
        }
        p = stop_end + 1;
    }
    /* A "#n" without a name n goes under its stop. */
    for (int i = 0; i < out->stop_count; i++) {
        for (int l = 0; l < out->stops[i].line_count; l++) {
            entur_line_sel_t *line = &out->stops[i].lines[l];
            if (line->section > out->section_count || (line->section && out->section[line->section - 1][0] == '\0')) {
                line->section = 0;
            }
        }
    }
    return out->stop_count > 0;
}

/* --------------------------------------------------------------------------
 * HTTP
 * ------------------------------------------------------------------------ */

static http_buf_t s_resp = { .max = ENTUR_MAX_RESPONSE_LEN };
static http_kept_t s_kept; /* the weather task's */

static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    if (evt->event_id != HTTP_EVENT_ON_DATA) {
        return ESP_OK;
    }
    return http_buf_append(&s_resp, evt->data, evt->data_len, TAG);
}

void entur_client_close(void)
{
    http_kept_park(&s_kept);
}

/* One POST of `body`; returns the HTTP status, or -1 on transport error.
 * `*reused` says whether it went over a kept-alive connection. */
static int post_query(const char *body, bool *reused)
{
    http_buf_reset(&s_resp);
    *reused = s_kept.client != NULL && s_kept.open;
    if (s_kept.client == NULL) {
        esp_http_client_config_t cfg = {
            .url = ENTUR_JP_URL,
            .method = HTTP_METHOD_POST,
            .event_handler = http_event_handler,
            .timeout_ms = ENTUR_HTTP_TIMEOUT_MS,
            .keep_alive_enable = true,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .save_client_session = true, /* resumed after a parking */
        };
        s_kept.client = esp_http_client_init(&cfg);
        if (s_kept.client == NULL) {
            return -1;
        }
        esp_http_client_set_header(s_kept.client, "Content-Type", "application/json");
        esp_http_client_set_header(s_kept.client, "ET-Client-Name", ENTUR_CLIENT_NAME);
    }
    esp_http_client_set_post_field(s_kept.client, body, (int)strlen(body));
    esp_err_t err = esp_http_client_perform(s_kept.client);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "request failed: %s", esp_err_to_name(err));
        http_kept_drop(&s_kept);
        return -1;
    }
    s_kept.open = true;
    return esp_http_client_get_status_code(s_kept.client);
}

/* --------------------------------------------------------------------------
 * Query and response
 * ------------------------------------------------------------------------ */

/* %s: the journey's stops, when a "/v" direction needs them (where they
 * are, for replacement buses: see goes_via). */
#define CALL_FIELDS                                                               \
    "realtime cancellation aimedDepartureTime expectedDepartureTime "             \
    "destinationDisplay{frontText} quay{id publicCode} "                          \
    "serviceJourney{directionType transportSubmode%s line{id publicCode transportMode "            \
    "presentation{colour textColour}}} "                                          \
    "situations{summary{value language} description{value language}}"

static bool stop_has_via(const entur_stop_sel_t *st)
{
    for (int l = 0; l < st->line_count; l++) {
        if (st->lines[l].via_count > 0) {
            return true;
        }
    }
    return false;
}

#define CLOCK_SET_S 1672531200 /* 2023: before it, the clock isn't set yet */

/* The GraphQL text at `now`: one aliased stopPlace per stop (s0, s1, ...).
 * NULL if it doesn't fit. */
static char *build_query(const entur_selection_t *sel, time_t now)
{
    const size_t cap = 8192;
    char *q = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (q == NULL) {
        return NULL;
    }
    size_t n = snprintf(q, cap, "{");
    for (int i = 0; i < sel->stop_count && n < cap; i++) {
        const entur_stop_sel_t *st = &sel->stops[i];
        /* The next ENTUR_PER_GROUP departures of every line and destination,
         * however often the others go: a plain "next N departures" at a busy
         * stop is all frequent lines, and the rare ones never show. The total
         * is only a cap on the response. */
        char start[48] = "";
        if (st->start_h > 0 && now > CLOCK_SET_S) {
            const time_t from = now + st->start_h * 3600;
            struct tm utc;
            gmtime_r(&from, &utc);
            strftime(start, sizeof(start), "startTime:\"%Y-%m-%dT%H:%M:%SZ\",", &utc);
        }
        n += snprintf(q + n, cap - n,
                      "s%d:stopPlace(id:\"%s\"){name estimatedCalls(%stimeRange:86400,numberOfDepartures:%d,"
                      "numberOfDeparturesPerLineAndDestinationDisplay:%d,"
                      "arrivalDeparture:departures,includeCancelledTrips:true",
                      i, st->stop_id, start, ENTUR_MAX_CALLS, ENTUR_PER_GROUP);
        if (st->line_count && n < cap) {
            n += snprintf(q + n, cap - n, ",whiteListed:{lines:[");
            for (int l = 0; l < st->line_count && n < cap; l++) {
                bool again = false; /* listed once per direction */
                for (int k = 0; k < l; k++) {
                    again |= strcmp(st->lines[k].id, st->lines[l].id) == 0;
                }
                if (!again) {
                    n += snprintf(q + n, cap - n, "%s\"%s\"", l ? "," : "", st->lines[l].id);
                }
            }
            if (n < cap) {
                n += snprintf(q + n, cap - n, "]}");
            }
        }
        if (n < cap) {
            n += snprintf(q + n, cap - n, "){" CALL_FIELDS "}}", stop_has_via(st) ? " quays{id latitude longitude stopPlace{id}}" : "");
        }
    }
    /* Where the via stops are, once each, as v<number>. */
    for (int i = 0; i < sel->stop_count && n < cap; i++) {
        for (int l = 0; l < sel->stops[i].line_count; l++) {
            const entur_line_sel_t *line = &sel->stops[i].lines[l];
            for (int v = 0; v < line->via_count && n < cap; v++) {
                char alias[16]; /* after the '}' that ends what comes before */
                snprintf(alias, sizeof(alias), "}v%lu:", (unsigned long)line->via[v]);
                if (strstr(q, alias) == NULL) {
                    n += snprintf(q + n, cap - n, "%sstopPlace(id:\"NSR:StopPlace:%lu\"){latitude longitude}", alias + 1,
                                  (unsigned long)line->via[v]);
                }
            }
        }
    }
    if (n < cap) {
        n += snprintf(q + n, cap - n, "}");
    }
    if (n >= cap) {
        ESP_LOGE(TAG, "query too long");
        free(q);
        return NULL;
    }
    return q;
}


static const char *str_at(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static bool parse_hex_colour(const char *s, uint32_t *out)
{
    if (s == NULL || strlen(s) != 6) {
        return false;
    }
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 16);
    if (*end != '\0') {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

/* Line numbers in natural order: "2" < "10" < "10E" < "N12". */
static int compare_codes(const char *a, const char *b)
{
    if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
        long na = strtol(a, NULL, 10), nb = strtol(b, NULL, 10);
        if (na != nb) {
            return na < nb ? -1 : 1;
        }
    }
    return strcmp(a, b);
}

static int compare_groups(const void *pa, const void *pb)
{
    const entur_group_t *a = pa, *b = pb;
    if (a->section != b->section) {
        /* The user's headings in their order, then the stops' own. */
        return (a->section ? a->section : 255) < (b->section ? b->section : 255) ? -1 : 1;
    }
    if (a->stop != b->stop) {
        return a->stop < b->stop ? -1 : 1;
    }
    int c = compare_codes(a->code, b->code);
    if (c != 0) {
        return c;
    }
    return (a->calls[0].expected > b->calls[0].expected) - (a->calls[0].expected < b->calls[0].expected);
}

typedef struct {
    char line_id[ENTUR_ID_MAX];
    char dir[40];
} group_key_t;

/* Whether journey `sj` is a bus in place of a train. */
static bool replacement_bus(const cJSON *sj)
{
    const char *sub = str_at(sj, "transportSubmode");
    return sub != NULL && strcmp(sub, "railReplacementBus") == 0;
}

static bool lat_lon(const cJSON *obj, double *lat, double *lon)
{
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(obj, "latitude");
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(obj, "longitude");
    if (!cJSON_IsNumber(a) || !cJSON_IsNumber(o)) {
        return false;
    }
    *lat = a->valuedouble;
    *lon = o->valuedouble;
    return true;
}

/* The squared distance between two points a few km apart, in degrees of
 * latitude: enough to tell nearer from farther. */
static double dist2(double lat1, double lon1, double lat2, double lon2)
{
    const double dx = (lon2 - lon1) * cos(lat1 * M_PI / 180.0);
    const double dy = lat2 - lat1;
    return dx * dx + dy * dy;
}

/* Whether journey `sj`, at the quay `quay_id`, calls at one of `line`'s
 * via stops later on. A replacement bus takes the roads, and stops at none
 * of the stations: it goes that way if a stop of its later on is well
 * nearer to a via stop (`vias`: the query's "v<number>" places) than this
 * one is. */
static bool goes_via(const entur_line_sel_t *line, const cJSON *sj, const char *quay_id, const cJSON *vias)
{
    const cJSON *quays = cJSON_GetObjectItemCaseSensitive(sj, "quays");
    const bool bus = replacement_bus(sj);
    const cJSON *here = NULL; /* got to this stop */
    double here_d2[ENTUR_MAX_VIA], via_lat[ENTUR_MAX_VIA], via_lon[ENTUR_MAX_VIA];
    bool via_at[ENTUR_MAX_VIA] = { false };
    const cJSON *q;
    cJSON_ArrayForEach(q, quays)
    {
        double lat, lon;
        if (here == NULL) {
            const char *id = str_at(q, "id");
            if (id != NULL && quay_id != NULL && strcmp(id, quay_id) == 0) {
                here = q;
                for (int v = 0; bus && v < line->via_count; v++) {
                    char alias[16];
                    snprintf(alias, sizeof(alias), "v%lu", (unsigned long)line->via[v]);
                    via_at[v] = lat_lon(q, &lat, &lon) &&
                                lat_lon(cJSON_GetObjectItemCaseSensitive(vias, alias), &via_lat[v], &via_lon[v]);
                    if (via_at[v]) {
                        here_d2[v] = dist2(lat, lon, via_lat[v], via_lon[v]);
                    }
                }
            }
            continue;
        }
        const char *sp = str_at(cJSON_GetObjectItemCaseSensitive(q, "stopPlace"), "id");
        const char *num = sp ? strrchr(sp, ':') : NULL;
        const uint32_t n = num ? (uint32_t)strtoul(num + 1, NULL, 10) : 0;
        const bool at = bus && lat_lon(q, &lat, &lon);
        for (int v = 0; v < line->via_count; v++) {
            if (line->via[v] == n) {
                return true;
            }
            /* "Well nearer": within 3/4 of the distance from here. */
            if (at && via_at[v] && dist2(lat, lon, via_lat[v], via_lon[v]) < here_d2[v] * (0.75 * 0.75)) {
                return true;
            }
        }
    }
    return false;
}

/* Keep the call unless its line is listed with other directions only.
 * `*entry` is the listing it goes with: the first that wants it (a line
 * may be listed once per direction), or NULL if the line isn't listed. */
static bool direction_wanted(const entur_stop_sel_t *st, const char *line_id, const char *dir_type,
                             const cJSON *sj, const char *quay_id, const cJSON *vias,
                             const entur_line_sel_t **entry)
{
    const uint8_t d = (dir_type && strcmp(dir_type, "inbound") == 0) ? ENTUR_DIR_IN
                    : (dir_type && strcmp(dir_type, "outbound") == 0) ? ENTUR_DIR_OUT : 0;
    bool listed = false;
    *entry = NULL;
    for (int i = 0; i < st->line_count; i++) {
        const entur_line_sel_t *l = &st->lines[i];
        if (strcmp(l->id, line_id) != 0) {
            continue;
        }
        listed = true;
        const bool wanted = l->via_count > 0 ? goes_via(l, sj, quay_id, vias)
                                             : (l->dirs == 0 || d == 0 || (l->dirs & d) != 0);
        if (wanted) {
            *entry = l;
            return true;
        }
    }
    return !listed;
}

/* The Norwegian text of a situation's summary/description list (or the
 * first, if none is Norwegian); NULL if empty. */
static const char *norwegian(const cJSON *texts)
{
    const cJSON *t;
    const char *first = NULL;
    cJSON_ArrayForEach(t, texts)
    {
        const char *v = str_at(t, "value");
        const char *lang = str_at(t, "language");
        if (v == NULL || v[0] == '\0') {
            continue;
        }
        if (lang != NULL && lang[0] == 'n') { /* "no", "nob", "nno", "nb", "nn" */
            return v;
        }
        first = first ? first : v;
    }
    return first;
}

/* A call's first disruption notice as "Summary: description" into `out`. */
static void call_notice(const cJSON *call, char *out, size_t out_len)
{
    const cJSON *sit = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(call, "situations"), 0);
    if (sit == NULL) {
        return;
    }
    const char *sum = norwegian(cJSON_GetObjectItemCaseSensitive(sit, "summary"));
    const char *desc = norwegian(cJSON_GetObjectItemCaseSensitive(sit, "description"));
    if (sum && desc && strncmp(desc, sum, strlen(sum)) != 0) {
        snprintf(out, out_len, "%s: %s", sum, desc);
    } else if (sum || desc) {
        snprintf(out, out_len, "%s", sum ? sum : desc);
    }
}

/* Group the calls of stop `si` per line + direction into `out`, the first
 * ENTUR_PER_GROUP calls of each (the API lists them in departure order). */
static void add_stop_calls(const cJSON *calls, const entur_stop_sel_t *st, int si, const cJSON *vias,
                           entur_departures_t *out, group_key_t *keys)
{
    const cJSON *call;
    cJSON_ArrayForEach(call, calls)
    {
        const cJSON *sj = cJSON_GetObjectItemCaseSensitive(call, "serviceJourney");
        const cJSON *line = cJSON_GetObjectItemCaseSensitive(sj, "line");
        const char *line_id = str_at(line, "id");
        if (line_id == NULL) {
            continue;
        }
        const char *dir_type = str_at(sj, "directionType");
        const char *quay_id = str_at(cJSON_GetObjectItemCaseSensitive(call, "quay"), "id");
        const entur_line_sel_t *entry;
        if (!direction_wanted(st, line_id, dir_type, sj, quay_id, vias, &entry)) {
            continue;
        }
        const char *front = str_at(cJSON_GetObjectItemCaseSensitive(call, "destinationDisplay"), "frontText");
        /* One row per direction; without one, per destination - except
         * when a "/v" direction was picked, which is one way already. */
        char via[16] = "";
        if (entry != NULL && entry->via_count > 0) {
            snprintf(via, sizeof(via), "via%d", (int)(entry - st->lines));
        }
        const char *dir = via[0] ? via
                        : (dir_type && strcmp(dir_type, "unknown") != 0) ? dir_type : (front ? front : "");

        int g;
        for (g = 0; g < out->group_count; g++) {
            if (out->groups[g].stop == si && strcmp(keys[g].line_id, line_id) == 0 &&
                strncmp(keys[g].dir, dir, sizeof(keys[g].dir) - 1) == 0) {
                break;
            }
        }
        if (g == out->group_count) {
            if (out->group_count >= ENTUR_MAX_GROUPS) {
                continue;
            }
            out->group_count++;
            entur_group_t *ng = &out->groups[g];
            memset(ng, 0, sizeof(*ng));
            snprintf(keys[g].line_id, sizeof(keys[g].line_id), "%s", line_id);
            snprintf(keys[g].dir, sizeof(keys[g].dir), "%s", dir);
            ng->stop = (uint8_t)si;
            ng->section = entry ? entry->section : 0;
            const char *code = str_at(line, "publicCode");
            const char *mode = str_at(line, "transportMode");
            snprintf(ng->code, sizeof(ng->code), "%s", code ? code : "?");
            snprintf(ng->mode, sizeof(ng->mode), "%s", mode ? mode : "");
            snprintf(ng->dest, sizeof(ng->dest), "%s", front ? front : "");
            const cJSON *pres = cJSON_GetObjectItemCaseSensitive(line, "presentation");
            ng->has_colour = parse_hex_colour(str_at(pres, "colour"), &ng->colour);
            if (!parse_hex_colour(str_at(pres, "textColour"), &ng->text_colour)) {
                ng->text_colour = 0xFFFFFF;
            }
        }
        entur_group_t *grp = &out->groups[g];
        if (grp->call_count >= ENTUR_PER_GROUP) {
            continue;
        }
        const bool bus = replacement_bus(sj);
        if (grp->quay[0] == '\0' && !bus) {
            /* The trains' track, not the replacement bus's stop. */
            const char *quay = str_at(cJSON_GetObjectItemCaseSensitive(call, "quay"), "publicCode");
            snprintf(grp->quay, sizeof(grp->quay), "%s", quay ? quay : "");
        }
        if (grp->notice[0] == '\0') {
            call_notice(call, grp->notice, sizeof(grp->notice));
        }
        entur_call_t *c = &grp->calls[grp->call_count++];
        c->expected = iso8601_to_epoch(str_at(call, "expectedDepartureTime"));
        c->aimed = iso8601_to_epoch(str_at(call, "aimedDepartureTime"));
        c->realtime = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(call, "realtime"));
        c->cancelled = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(call, "cancellation"));
        c->replacement_bus = bus;
    }
}

/* "Buss for tog" first in the notice of a row with a replacement bus,
 * unless Entur's own notice already says so. */
static void note_replacement(entur_group_t *grp)
{
    static const char BUS[] = "Buss for tog";
    bool any = false;
    for (int k = 0; k < grp->call_count; k++) {
        any |= grp->calls[k].replacement_bus;
    }
    if (!any || strstr(grp->notice, BUS + 1) != NULL) { /* "Buss"/"buss for tog" */
        return;
    }
    char was[sizeof(grp->notice)];
    memcpy(was, grp->notice, sizeof(was));
    snprintf(grp->notice, sizeof(grp->notice), was[0] ? "%s. %s" : "%s", BUS, was);
}

#define MIXED_START 0xFF /* while the headings' lines are gone through */

static bool parse_response(const char *json, const entur_selection_t *sel, entur_departures_t *out)
{
    json_use_psram();
    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        ESP_LOGE(TAG, "Failed to parse JSON response");
        return false;
    }
    bool ok = false;
    group_key_t *keys = heap_caps_calloc(ENTUR_MAX_GROUPS, sizeof(*keys), MALLOC_CAP_SPIRAM);
    const cJSON *errors = cJSON_GetObjectItemCaseSensitive(root, "errors");
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsArray(errors) && cJSON_GetArraySize(errors) > 0) {
        const char *msg = str_at(cJSON_GetArrayItem(errors, 0), "message");
        ESP_LOGE(TAG, "Journey Planner: %s", msg ? msg : "error");
    }
    if (keys == NULL || !cJSON_IsObject(data)) {
        goto done;
    }

    out->stop_count = sel->stop_count;
    /* The headings that some line goes under; and the stops with lines
     * that go under none, which keep a heading of their own. */
    out->section_count = sel->section_count;
    for (int i = 0; i < sel->stop_count; i++) {
        const entur_stop_sel_t *st = &sel->stops[i];
        out->stop_rest[i] = st->line_count == 0;
        out->stop_start_h[i] = st->start_h;
        for (int l = 0; l < st->line_count; l++) {
            const int sec = st->lines[l].section;
            if (sec == 0) {
                out->stop_rest[i] = true;
            } else {
                if (out->section[sec - 1][0] == '\0') { /* its first line */
                    out->section_start_h[sec - 1] = st->start_h;
                } else if (out->section_start_h[sec - 1] != st->start_h) {
                    out->section_start_h[sec - 1] = MIXED_START;
                }
                memcpy(out->section[sec - 1], sel->section[sec - 1], ENTUR_SECTION_MAX);
            }
        }
    }
    for (int k = 0; k < out->section_count; k++) {
        if (out->section_start_h[k] == MIXED_START) {
            out->section_start_h[k] = 0;
        }
    }
    for (int i = 0; i < sel->stop_count; i++) {
        char alias[16];
        snprintf(alias, sizeof(alias), "s%d", i);
        const cJSON *sp = cJSON_GetObjectItemCaseSensitive(data, alias);
        const char *name = str_at(sp, "name");
        snprintf(out->stop_name[i], sizeof(out->stop_name[i]), "%s", name ? name : sel->stops[i].stop_id);
        if (sp == NULL || cJSON_IsNull(sp)) {
            ESP_LOGW(TAG, "stop %s not found", sel->stops[i].stop_id);
            continue;
        }
        add_stop_calls(cJSON_GetObjectItemCaseSensitive(sp, "estimatedCalls"), &sel->stops[i], i, data, out, keys);
    }
    for (int g = 0; g < out->group_count; g++) {
        note_replacement(&out->groups[g]);
    }
    qsort(out->groups, out->group_count, sizeof(out->groups[0]), compare_groups);
    out->valid = true;
    ok = true;

done:
    free(keys);
    cJSON_Delete(root);
    return ok;
}

esp_err_t entur_client_fetch(const entur_selection_t *sel, entur_departures_t *out)
{
    memset(out, 0, sizeof(*out));
    const time_t now = time(NULL);
    out->no_clock = now <= CLOCK_SET_S;
    if (sel->stop_count == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    char *query = build_query(sel, now);
    if (query == NULL) {
        return ESP_ERR_NO_MEM;
    }
    json_use_psram();
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "query", query);
    char *body = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    free(query);
    if (body == NULL) {
        return ESP_ERR_NO_MEM;
    }

    bool reused;
    const int64_t started = esp_timer_get_time();
    int status = post_query(body, &reused);
    if (status == -1 && http_retry_worthwhile(reused, started)) {
        status = post_query(body, &reused); /* kept-alive connection dropped by the server */
    }
    cJSON_free(body);
    if (status != 200 || s_resp.buf == NULL) {
        ESP_LOGW(TAG, "fetch failed: status=%d %.300s", status, s_resp.buf ? s_resp.buf : "");
        entur_client_close();
        return ESP_FAIL;
    }
    if (!parse_response(s_resp.buf, sel, out)) {
        ESP_LOGW(TAG, "unparseable response (%u bytes)", (unsigned)s_resp.len);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "%d stop(s), %d line rows (%u bytes)", out->stop_count, out->group_count,
             (unsigned)s_resp.len);
    return ESP_OK;
}
