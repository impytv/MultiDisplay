#pragma once

/* The display's own key (ECDSA P-256), made the first time and kept in NVS:
 * what the update site knows it by, for error reports (main/report.c,
 * server/feil/) and shared pictures (main/share.c, server/deling/). The
 * private half never leaves the display; the site keeps the public half,
 * and for sharing only takes a key someone has approved there. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "http_util.h"

/* The signature (DER, base64) of the text whose SHA-256 is `sha`, and the
 * public key (DER, base64) to check it with. Needs some 3 KB of stack.
 * False if the key can't be made or read, or it doesn't fit. */
bool display_key_sign(const uint8_t sha[32], char *key_b64, size_t key_len, char *sig_b64, size_t sig_len);

/* The key's id as the site shows it: the first 16 hex digits of the
 * SHA-256 of its public half (DER), into out (17). False without a key. */
bool display_key_id(char out[17]);

/* A request to the update site signed with the key: the headers'
 * values. */
typedef struct {
    char key[180];  /* the public key, DER, base64 */
    char sig[112];  /* the signature, DER, base64 */
    char when[24];  /* the time it was signed (Unix) */
    char nonce[33]; /* once only: 16 random bytes in hex */
} display_key_req_t;

/* Sign `method` of `path` (what follows the service's folder, query and
 * all) with `body` (NULL for none) for the service `what` (share_util.h's
 * SIGNED_FOR_*). Needs the clock set, and some 3.5 KB of stack. False if
 * it can't be signed. */
bool display_key_sign_request(const char *what, const char *method, const char *path, const uint8_t *body,
                              size_t body_len, display_key_req_t *out);

/* GET `path` (what follows the service's folder) of the service at `base`
 * (its address, ending in '/'), signed for `what` with the headers
 * X-Skjerm-Nokkel, -Tid, -Nonce and -Signatur; the body into *out (up to
 * out->max). The certificate is checked for https. ESP_ERR_INVALID_STATE
 * before the clock is set or without a key. Over a connection kept open
 * till display_key_close: the weather task's only. */
esp_err_t display_key_get(const char *what, const char *base, const char *path, int timeout_ms, http_buf_t *out,
                          const char *tag);
/* Park that connection (http_kept_park). The weather task's. */
void display_key_close(void);
