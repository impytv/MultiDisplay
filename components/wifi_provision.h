#ifndef _WIFI_PROVISION_H_
#define _WIFI_PROVISION_H_

#include "esp_err.h"
#include "esp_http_server.h"
#include "app_config.h"

/* Called with short human-readable status lines so the caller can show them
 * on the display (e.g. "Kobler til <ssid>...", or the portal instructions).
 * May be NULL. Invoked from the provisioning task. */
typedef void (*wifi_provision_status_fn)(const char *msg);

/**
 * Bring up networking:
 *
 *  - If the device has never been set up, or the BOOT button (GPIO0) is held
 *    at boot, or the stored WiFi credentials fail to connect, start the
 *    captive setup portal: a "Værtavla-XXXX" access point serving a
 *    config web page at http://192.168.4.1/. Saving the form writes NVS and
 *    reboots - so in that case this function never returns.
 *
 *  - Otherwise connect in station mode using `cfg` and return ESP_OK once an
 *    IP is obtained. The same config web page is then also served on the
 *    station IP for later changes.
 *
 * NVS must already be initialised. `cfg` is copied.
 */
/* The setup password as typed made into the form it is kept in (a salted
 * PBKDF2 hash, web_auth.h), into out (at least WEB_AUTH_STORED_LEN + 1);
 * "" stays "". False if it can't be made. Takes a moment (PBKDF2). */
bool wifi_provision_pass_keep(const char *typed, char *out, size_t len);

esp_err_t wifi_provision_connect(const app_config_t *cfg, wifi_provision_status_fn status);

/* Have wifi_provision_connect call `fn` once the network stack is up, just
 * before connecting (e.g. to start SNTP, which must see the DHCP answer). */
void wifi_provision_before_connect(void (*fn)(void));

/**
 * The station's current IP address as a string (e.g. "192.168.0.77"), or ""
 * if it has never associated. Safe to call from any task - set once from the
 * WiFi event handler on IP_EVENT_STA_GOT_IP and never freed.
 */
const char *wifi_provision_get_ip(void);

/* Whether the station is connected with an IP right now. */
bool wifi_provision_is_up(void);

/**
 * Serve GET `uri` with `handler` on the config web server (which is running
 * once wifi_provision_connect has returned), ahead of its catch-all page.
 */
esp_err_t wifi_provision_add_get_handler(const char *uri, esp_err_t (*handler)(httpd_req_t *req));

/* The same for POST `uri`. */
esp_err_t wifi_provision_add_post_handler(const char *uri, esp_err_t (*handler)(httpd_req_t *req));

/* GET `uri` as a page of its own, behind the setup page's password: a
 * browser without it gets the login form, and comes back after. */
esp_err_t wifi_provision_add_page_handler(const char *uri, esp_err_t (*handler)(httpd_req_t *req));

/* For a GET that changes something: false, with the 403 sent, if it came
 * from another site's page (Sec-Fetch-Site), as an <img> there would. */
bool wifi_provision_not_cross_site(httpd_req_t *req);

/* What a page starts with: the charset, the viewport and the setup page's
 * look (/setup.css). */
const char *wifi_provision_page_head(void);

/* GET `uri` with no password asked: for a page another site sends the
 * browser to (the Spotify login's return), which the login cookie, being
 * SameSite=Strict, doesn't come with. The handler must check the request
 * itself. */
esp_err_t wifi_provision_add_open_get_handler(const char *uri, esp_err_t (*handler)(httpd_req_t *req));

/* `method` on `uri` with no password asked, for devices on the network
 * (the Sonos speakers' NOTIFY). Only the Host is checked; the handler must
 * check the rest. */
esp_err_t wifi_provision_add_open_handler(const char *uri, httpd_method_t method,
                                          esp_err_t (*handler)(httpd_req_t *req));

#endif
