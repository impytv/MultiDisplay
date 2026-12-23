#include "display_key.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/base64.h"
#include "mbedtls/ecp.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "clock.h"
#include "share_util.h"
#include "yr_client.h"

static const char *TAG = "key";

#define APP_KEY_URL_MAX 640

/* The reports' and the sharing's tasks: not both making the key at once. */
static SemaphoreHandle_t s_lock;
static portMUX_TYPE s_init = portMUX_INITIALIZER_UNLOCKED;

static int rng(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    esp_fill_random(buf, len);
    return 0;
}

static void lock(void)
{
    taskENTER_CRITICAL(&s_init);
    static StaticSemaphore_t buf;
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutexStatic(&buf);
    }
    taskEXIT_CRITICAL(&s_init);
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

/* The key from NVS, made and kept the first time (under the lock). Kept in
 * the namespace the error reports have used since 1.33, so a display keeps
 * the key the site already knows. */
static bool key_load(mbedtls_pk_context *pk)
{
    nvs_handle_t h;
    if (nvs_open("feil", NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    uint8_t der[160];
    size_t len = sizeof(der);
    bool ok = nvs_get_blob(h, "key", der, &len) == ESP_OK && mbedtls_pk_parse_key(pk, der, len, NULL, 0, rng, NULL) == 0;
    if (!ok) {
        mbedtls_pk_free(pk);
        mbedtls_pk_init(pk);
        int n = -1;
        if (mbedtls_pk_setup(pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) == 0 &&
            mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(*pk), rng, NULL) == 0) {
            n = mbedtls_pk_write_key_der(pk, der, sizeof(der)); /* at the end of der */
        }
        ok = n > 0 && nvs_set_blob(h, "key", der + sizeof(der) - n, (size_t)n) == ESP_OK && nvs_commit(h) == ESP_OK;
        ESP_LOGI(TAG, "New key for the display: %s", ok ? "kept" : "failed");
    }
    nvs_close(h);
    return ok;
}

/* The public half (DER) at the end of spki: its start, and its length in
 * *len. NULL if it doesn't fit. */
static const uint8_t *public_der(mbedtls_pk_context *pk, uint8_t *spki, size_t cap, size_t *len)
{
    const int n = mbedtls_pk_write_pubkey_der(pk, spki, cap);
    if (n <= 0) {
        return NULL;
    }
    *len = (size_t)n;
    return spki + cap - n;
}

bool display_key_sign(const uint8_t sha[32], char *key_b64, size_t key_len, char *sig_b64, size_t sig_len)
{
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    uint8_t spki[128], sig[MBEDTLS_PK_SIGNATURE_MAX_SIZE];
    size_t n = 0, der_len = 0, out = 0;
    lock();
    bool ok = key_load(&pk);
    const uint8_t *der = ok ? public_der(&pk, spki, sizeof(spki), &der_len) : NULL;
    ok = der != NULL &&
         mbedtls_base64_encode((unsigned char *)key_b64, key_len, &out, der, der_len) == 0 &&
         mbedtls_pk_sign(&pk, MBEDTLS_MD_SHA256, sha, 32, sig, sizeof(sig), &n, rng, NULL) == 0 &&
         mbedtls_base64_encode((unsigned char *)sig_b64, sig_len, &out, sig, n) == 0;
    xSemaphoreGive(s_lock);
    mbedtls_pk_free(&pk);
    return ok;
}

bool display_key_id(char out[17])
{
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    uint8_t spki[128], sha[32];
    size_t der_len = 0;
    lock();
    const uint8_t *der = key_load(&pk) ? public_der(&pk, spki, sizeof(spki), &der_len) : NULL;
    xSemaphoreGive(s_lock);
    mbedtls_pk_free(&pk);
    if (der == NULL) {
        out[0] = '\0';
        return false;
    }
    mbedtls_sha256(der, der_len, sha, 0);
    for (int i = 0; i < 8; i++) {
        snprintf(out + 2 * i, 3, "%02x", sha[i]);
    }
    return true;
}

bool display_key_sign_request(const char *what, const char *method, const char *path, const uint8_t *body,
                              size_t body_len, display_key_req_t *out)
{
    uint8_t rnd[16], sha[32], text_sha[32];
    char text[480];
    esp_fill_random(rnd, sizeof(rnd));
    for (int i = 0; i < 16; i++) {
        snprintf(out->nonce + 2 * i, 3, "%02x", rnd[i]);
    }
    const int64_t now = (int64_t)time(NULL);
    mbedtls_sha256(body ? body : (const uint8_t *)"", body ? body_len : 0, sha, 0);
    const size_t n = signed_text_for(what, method, path, now, out->nonce, sha, text, sizeof(text));
    if (n == 0) {
        return false;
    }
    mbedtls_sha256((const uint8_t *)text, n, text_sha, 0);
    if (!display_key_sign(text_sha, out->key, sizeof(out->key), out->sig, sizeof(out->sig))) {
        ESP_LOGE(TAG, "Couldn't sign");
        return false;
    }
    snprintf(out->when, sizeof(out->when), "%lld", (long long)now);
    return true;
}

/* The connection to the update site (display_key_get; the weather task's). */
static http_kept_t s_kept;

void display_key_close(void)
{
    http_kept_park(&s_kept);
}

esp_err_t display_key_get(const char *what, const char *base, const char *path, int timeout_ms, http_buf_t *out,
                          const char *tag)
{
    if (!clock_is_set()) {
        return ESP_ERR_INVALID_STATE; /* the site refuses a time far off */
    }
    /* In PSRAM: the weather task's stack has a TLS handshake on top. */
    struct work {
        char url[APP_KEY_URL_MAX];
        display_key_req_t sig;
    } *w = heap_caps_malloc(sizeof(struct work), MALLOC_CAP_SPIRAM);
    if (w == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_OK;
    const int n = snprintf(w->url, sizeof(w->url), "%s%s", base, path);
    if (n < 0 || (size_t)n >= sizeof(w->url)) {
        err = ESP_ERR_INVALID_SIZE;
    } else if (!display_key_sign_request(what, "GET", path, NULL, 0, &w->sig)) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        bool stale = false;
        const char *const headers[] = { "X-Skjerm-Nokkel", w->sig.key, "X-Skjerm-Tid", w->sig.when,
                                        "X-Skjerm-Nonce", w->sig.nonce, "X-Skjerm-Signatur", w->sig.sig, NULL };
        const bool https = strncmp(w->url, "https://", 8) == 0;
        http_buf_reset(out);
        err = http_get_kept(&s_kept, w->url, yr_client_user_agent(), timeout_ms, https, out, tag, headers, &stale);
        /* The server had closed the kept connection: once more, signed
         * again as a nonce counts once. */
        if (stale) {
            err = display_key_sign_request(what, "GET", path, NULL, 0, &w->sig)
                      ? http_get_kept(&s_kept, w->url, yr_client_user_agent(), timeout_ms, https, out, tag, headers,
                                      &stale)
                      : ESP_ERR_INVALID_STATE;
        }
    }
    heap_caps_free(w);
    return err;
}
