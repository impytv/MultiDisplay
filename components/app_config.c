#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_config.h"

#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "app_config";

#define NVS_NS "multidisplay"

/* Overwrite dst with NVS string key `key` only if it is present and fits;
 * otherwise dst keeps whatever default was seeded into it. */
static void load_str(nvs_handle_t h, const char *key, char *dst, size_t dst_len)
{
    size_t len = 0;
    if (nvs_get_str(h, key, NULL, &len) != ESP_OK || len == 0 || len > dst_len) {
        return;
    }
    nvs_get_str(h, key, dst, &len);
}

/* Per-location APP_SHOW_* bits: the low byte of each under `key` (as
 * firmware from before APP_SHOW_SAT stored them all, and still reads), the
 * high byte under `key_hi`. false if `key` was never saved. */
static bool load_bits(nvs_handle_t h, const char *key, const char *key_hi, uint16_t *bits)
{
    uint8_t lo[APP_CONFIG_MAX_LOCATIONS], hi[APP_CONFIG_MAX_LOCATIONS] = { 0 };
    size_t len = sizeof(lo);
    if (nvs_get_blob(h, key, lo, &len) != ESP_OK || len != sizeof(lo)) {
        return false;
    }
    len = sizeof(hi);
    if (nvs_get_blob(h, key_hi, hi, &len) != ESP_OK || len != sizeof(hi)) {
        memset(hi, 0, sizeof(hi)); /* saved before APP_SHOW_SAT */
    }
    for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
        bits[i] = (uint16_t)(lo[i] | (hi[i] << 8));
    }
    return true;
}

static esp_err_t save_bits(nvs_handle_t h, const char *key, const char *key_hi, const uint16_t *bits)
{
    uint8_t lo[APP_CONFIG_MAX_LOCATIONS], hi[APP_CONFIG_MAX_LOCATIONS];
    for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
        lo[i] = (uint8_t)bits[i];
        hi[i] = (uint8_t)(bits[i] >> 8);
    }
    esp_err_t err = nvs_set_blob(h, key, lo, sizeof(lo));
    return err == ESP_OK ? nvs_set_blob(h, key_hi, hi, sizeof(hi)) : err;
}

/* What the cameras after the first belong to: the places and their first
 * cameras, summed (FNV-1a). Firmware before 1.49 changes those and leaves
 * the others be, which must not end up at another place. */
static uint32_t road_more_of(const app_config_t *c)
{
    uint32_t sum = 2166136261u;
    for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
        const char *const parts[] = { c->locations[i].lat, c->locations[i].lon, c->road_cam[i] };
        for (int k = 0; k < 3; k++) {
            for (const char *p = parts[k];; p++) {
                sum = (sum ^ (uint8_t)*p) * 16777619u;
                if (*p == '\0') {
                    break;
                }
            }
        }
    }
    return sum;
}

/* The cameras after the first as saved, under "roadmorex": the locations'
 * by ';' ("11_1,22_2;;33_3"), as NVS is short of room and most have none.
 * 1.49 kept them, three at most, as a blob of ROAD_MORE_149 bytes each. */
#define ROAD_MORE_TEXT (APP_CONFIG_MAX_LOCATIONS * APP_CONFIG_ROAD_MORE_MAX)
#define ROAD_MORE_149  (3 * APP_CONFIG_ROAD_CAM_MAX)

/* After the locations and their first cameras: they must be the same. */
static void load_road_more(nvs_handle_t h, app_config_t *out)
{
    memset(out->road_more, 0, sizeof(out->road_more));
    uint32_t of = 0;
    char *t = calloc(1, ROAD_MORE_TEXT);
    if (t == NULL || nvs_get_u32(h, "roadmoreof", &of) != ESP_OK || of != road_more_of(out)) {
        free(t);
        return;
    }
    size_t len = APP_CONFIG_MAX_LOCATIONS * ROAD_MORE_149;
    if (nvs_get_blob(h, "roadmore", t, &len) == ESP_OK) { /* there only till the next save */
        for (size_t i = 0; i < len / ROAD_MORE_149; i++) {
            snprintf(out->road_more[i], sizeof(out->road_more[i]), "%.*s", ROAD_MORE_149 - 1, t + i * ROAD_MORE_149);
        }
    } else {
        t[0] = '\0';
        load_str(h, "roadmorex", t, ROAD_MORE_TEXT);
        const char *p = t;
        for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
            const size_t n = strcspn(p, ";");
            if (n < sizeof(out->road_more[i])) {
                memcpy(out->road_more[i], p, n); /* zeroed above */
            }
            p += n + (p[n] == ';');
        }
    }
    free(t);
}

static esp_err_t erase_if_there(nvs_handle_t h, const char *key)
{
    const esp_err_t err = nvs_erase_key(h, key);
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

static esp_err_t save_road_more(nvs_handle_t h, const app_config_t *cfg)
{
    char *t = calloc(1, ROAD_MORE_TEXT);
    if (t == NULL) {
        return ESP_ERR_NO_MEM;
    }
    size_t n = 0, end = 0; /* end: after the last location with any */
    for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
        n += (size_t)snprintf(t + n, ROAD_MORE_TEXT - n, "%s%s", i > 0 ? ";" : "", cfg->road_more[i]);
        end = cfg->road_more[i][0] != '\0' ? n : end;
    }
    t[end] = '\0';
    esp_err_t err = end > 0 ? nvs_set_str(h, "roadmorex", t) : erase_if_there(h, "roadmorex");
    free(t);
    if (err == ESP_OK && end > 0) {
        err = nvs_set_u32(h, "roadmoreof", road_more_of(cfg));
    }
    return err == ESP_OK ? erase_if_there(h, "roadmore") : err;
}

/* Whatever was stored, leave every location with at least one screen and a
 * radar range inside the allowed span. */
static void sanitize_view_settings(app_config_t *c)
{
    for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
        c->show[i] &= APP_SHOW_ALL;
        if (c->show[i] == 0) {
            c->show[i] = APP_SHOW_WEATHER;
        }
        if (c->radar_km[i] < APP_CONFIG_RADAR_KM_MIN || c->radar_km[i] > APP_CONFIG_RADAR_KM_MAX) {
            c->radar_km[i] = APP_CONFIG_RADAR_KM_DEFAULT;
        }
        if (c->ship_km[i] < APP_CONFIG_SHIP_KM_MIN || c->ship_km[i] > APP_CONFIG_SHIP_KM_MAX) {
            c->ship_km[i] = APP_CONFIG_SHIP_KM_DEFAULT;
        }
        if (c->rain_km[i] < APP_CONFIG_RAIN_KM_MIN || c->rain_km[i] > APP_CONFIG_RAIN_KM_MAX) {
            c->rain_km[i] = APP_CONFIG_RAIN_KM_DEFAULT;
        }
        if (c->road_km[i] < APP_CONFIG_ROAD_KM_MIN || c->road_km[i] > APP_CONFIG_ROAD_KM_MAX) {
            c->road_km[i] = APP_CONFIG_ROAD_KM_DEFAULT;
        }
        c->road_cam[i][APP_CONFIG_ROAD_CAM_MAX - 1] = '\0';
        if (!app_config_road_cam_valid(c->road_cam[i])) {
            c->road_cam[i][0] = '\0'; /* the nearest */
        }
        c->road_more[i][APP_CONFIG_ROAD_MORE_MAX - 1] = '\0';
        if (!app_config_road_more_valid(c->road_more[i])) {
            c->road_more[i][0] = '\0';
        }
        c->road_routes[i][APP_CONFIG_ROAD_ROUTES_MAX - 1] = '\0';
        if (!app_config_road_routes_valid(c->road_routes[i])) {
            c->road_routes[i][0] = '\0'; /* the nearest */
        }
        if (c->ship_min_len_m[i] > APP_CONFIG_SHIP_MIN_LEN_MAX) {
            c->ship_min_len_m[i] = 0;
        }
        if (c->ship_near_km[i] > APP_CONFIG_SHIP_NEAR_KM_MAX) {
            c->ship_near_km[i] = 0;
        }
        if (c->ship_near_min_len_m[i] > APP_CONFIG_SHIP_MIN_LEN_MAX) {
            c->ship_near_min_len_m[i] = 0;
        }
        app_location_t *sa = &c->ship_at[i];
        sa->name[APP_CONFIG_NAME_MAX - 1] = sa->lat[APP_CONFIG_COORD_MAX - 1] = sa->lon[APP_CONFIG_COORD_MAX - 1] = '\0';
        if (!app_config_coord_valid(sa->lat, true) || !app_config_coord_valid(sa->lon, false)) {
            memset(sa, 0, sizeof(*sa)); /* no place of its own: the location's */
        }
    }
    if (c->theme != APP_THEME_DARK) {
        c->theme = APP_THEME_LIGHT;
    }
    if (c->xmas > APP_XMAS_SEASON) {
        c->xmas = APP_XMAS_SEASON; /* the default */
    }
    c->dim_enabled = c->dim_enabled ? 1 : 0;
    c->night_off = c->night_off ? 1 : 0;
    {
        static const uint8_t wake[] = APP_CONFIG_NIGHT_WAKE_CHOICES;
        bool ok = false;
        for (size_t i = 0; i < sizeof(wake); i++) {
            ok |= c->night_wake_min == wake[i];
        }
        if (!ok) {
            c->night_wake_min = APP_CONFIG_NIGHT_WAKE_DEFAULT;
        }
    }
    if (c->dim_start >= 24 * 60 || c->dim_end >= 24 * 60) {
        c->dim_start = APP_CONFIG_DIM_START_DEFAULT;
        c->dim_end = APP_CONFIG_DIM_END_DEFAULT;
    }
    if (c->title_px < APP_CONFIG_TITLE_PX_MIN || c->title_px > APP_CONFIG_TITLE_PX_MAX) {
        c->title_px = APP_CONFIG_TITLE_PX_DEFAULT;
    }
    if (c->text_px < APP_CONFIG_TEXT_PX_MIN || c->text_px > APP_CONFIG_TEXT_PX_MAX) {
        c->text_px = APP_CONFIG_TEXT_PX_DEFAULT;
    }
    for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
        c->auto_show[i] &= APP_SHOW_ALL;
    }
    if (c->auto_idle_min > APP_CONFIG_AUTO_IDLE_MIN_MAX) {
        c->auto_idle_min = 0;
    }
    if (c->auto_dwell_s < APP_CONFIG_AUTO_DWELL_S_MIN || c->auto_dwell_s > APP_CONFIG_AUTO_DWELL_S_MAX) {
        c->auto_dwell_s = APP_CONFIG_AUTO_DWELL_S_DEFAULT;
    }
    c->auto_overview = c->auto_overview ? 1 : 0;
    c->ov_show = c->ov_show ? 1 : 0;
    c->nav_ip = c->nav_ip ? 1 : 0;
    c->nav_qr = c->nav_qr ? 1 : 0;
    c->auto_night_pause = c->auto_night_pause ? 1 : 0;
    for (int i = 0; i < APP_ROT_PLANS; i++) {
        app_rot_plan_t *r = &c->rot_plan[i];
        r->on = r->on ? 1 : 0;
        r->workdays = r->workdays ? 1 : 0;
        r->kinds &= (1u << STOP_KINDS) - 1;
        if (r->from >= 24 * 60 || r->to >= 24 * 60) {
            r->on = 0;
            r->from = r->to = 0;
        }
    }
    c->ota_auto = c->ota_auto ? 1 : 0;
    c->screen_ctl = c->screen_ctl ? 1 : 0;
    c->nav_page = c->nav_page ? 1 : 0;
    c->swipe_nav = c->swipe_nav ? 1 : 0;
    if (c->ota_at >= 24 * 60) {
        c->ota_at = APP_CONFIG_OTA_AT_DEFAULT;
    }
    if (c->ota_every_h < APP_CONFIG_OTA_EVERY_H_MIN || c->ota_every_h > APP_CONFIG_OTA_EVERY_H_MAX) {
        c->ota_every_h = APP_CONFIG_OTA_EVERY_H_DEFAULT;
    }
    char host[APP_CONFIG_DEVNAME_MAX];
    app_config_hostname(c->device_name, host, sizeof(host));
    snprintf(c->device_name, sizeof(c->device_name), "%s", host[0] ? host : APP_CONFIG_DEVNAME_DEFAULT);
    c->title_bold = c->title_bold ? 1 : 0;
    c->text_bold = c->text_bold ? 1 : 0;
    c->cal_show = c->cal_show ? 1 : 0;
    c->cal_rotate = c->cal_rotate ? 1 : 0;
    c->sat_show = c->sat_show ? 1 : 0;
    c->sat_rotate = c->sat_rotate ? 1 : 0;
    if (c->sat_zoom != 2 && c->sat_zoom != 3) {
        c->sat_zoom = APP_CONFIG_SAT_ZOOM_DEFAULT;
    }
    c->sat_visible = c->sat_visible ? 1 : 0;
    c->mon_show = c->mon_show ? 1 : 0;
    c->mon_rotate = c->mon_rotate ? 1 : 0;
    c->mon_moon = c->mon_moon ? 1 : 0;
    c->mon_astro = c->mon_astro ? 1 : 0;
    c->mon_cal = c->mon_cal ? 1 : 0;
    c->clk_show = c->clk_show ? 1 : 0;
    c->clk_in = c->clk_in ? 1 : 0;
    c->sp_show = c->sp_show ? 1 : 0;
    c->sp_rotate = c->sp_rotate ? 1 : 0;
    c->sp_start = c->sp_start ? 1 : 0;
    c->sp_dark = c->sp_dark ? 1 : 0;
    c->so_show = c->so_show ? 1 : 0;
    c->so_rotate = c->so_rotate ? 1 : 0;
    c->so_start = c->so_start ? 1 : 0;
    c->so_dark = c->so_dark ? 1 : 0;
    c->iss_show = c->iss_show ? 1 : 0;
    c->iss_rotate = c->iss_rotate ? 1 : 0;
    c->al_show = c->al_show ? 1 : 0;
    c->al_rotate = c->al_rotate ? 1 : 0;
    c->pic_show = c->pic_show ? 1 : 0;
    c->pic_rotate = c->pic_rotate ? 1 : 0;
    {
        static const uint16_t secs[] = APP_CONFIG_PIC_SECS;
        bool known = false;
        for (size_t k = 0; k < sizeof(secs) / sizeof(secs[0]); k++) {
            known |= c->pic_secs == secs[k];
        }
        if (!known) {
            c->pic_secs = APP_CONFIG_PIC_SECS_DEFAULT;
        }
    }
    c->share_dl = c->share_dl ? 1 : 0;
    c->share_groups[SHARE_GROUPS_MAX - 1] = '\0';
    {
        char g[SHARE_GROUPS_MAX];
        if (!share_groups_clean(c->share_groups, g, sizeof(g))) {
            g[0] = '\0';
        }
        snprintf(c->share_groups, sizeof(c->share_groups), "%s", g);
    }
    {
        char nick[SHARE_NICK_MAX];
        c->share_nick[SHARE_NICK_MAX - 1] = '\0';
        share_nick_clean(c->share_nick, nick, sizeof(nick));
        snprintf(c->share_nick, sizeof(c->share_nick), "%s", nick);
    }
    c->so_room[APP_CONFIG_SONOS_ROOM_MAX - 1] = '\0';
    c->so_radios[APP_CONFIG_SONOS_RADIOS_MAX - 1] = '\0';
    c->sp_client_id[APP_CONFIG_SPOTIFY_ID_MAX - 1] = '\0';
    if (!app_config_spotify_id_valid(c->sp_client_id)) {
        c->sp_client_id[0] = '\0';
    }
    c->ota_url[APP_CONFIG_OTA_URL_MAX - 1] = '\0';
    if (!app_config_ota_url_valid(c->ota_url)) {
        snprintf(c->ota_url, sizeof(c->ota_url), "%s", CONFIG_MULTIDISPLAY_OTA_DEFAULT_URL);
    }
    c->clk_rotate = c->clk_rotate ? 1 : 0;
    if (c->clk_out > c->location_count) {
        c->clk_out = 1; /* a location since removed: the first */
    }
    if (c->iss_loc > c->location_count) {
        c->iss_loc = 1;
    }
    if (c->temp_offset_dc < -APP_CONFIG_TEMP_OFFSET_MAX || c->temp_offset_dc > APP_CONFIG_TEMP_OFFSET_MAX) {
        c->temp_offset_dc = 0;
    }
    for (int i = 0; i < APP_CONFIG_CAL_FEEDS; i++) {
        c->cal_url[i][APP_CONFIG_CAL_URL_MAX - 1] = '\0';
        if (!app_config_cal_url_valid(c->cal_url[i])) {
            c->cal_url[i][0] = '\0';
        }
    }
}

static void seed_defaults(app_config_t *out)
{
    snprintf(out->wifi_ssid, sizeof(out->wifi_ssid), "%s", CONFIG_MULTIDISPLAY_WIFI_SSID);
    snprintf(out->wifi_pass, sizeof(out->wifi_pass), "%s", CONFIG_MULTIDISPLAY_WIFI_PASSWORD);
    snprintf(out->locations[0].name, sizeof(out->locations[0].name), "%s", CONFIG_MULTIDISPLAY_LOCATION_NAME);
    snprintf(out->locations[0].lat, sizeof(out->locations[0].lat), "%s", CONFIG_MULTIDISPLAY_LATITUDE);
    snprintf(out->locations[0].lon, sizeof(out->locations[0].lon), "%s", CONFIG_MULTIDISPLAY_LONGITUDE);
    out->location_count = 1;
    out->dim_enabled = 1;
    out->night_wake_min = APP_CONFIG_NIGHT_WAKE_DEFAULT;
    out->dim_start = APP_CONFIG_DIM_START_DEFAULT;
    out->dim_end = APP_CONFIG_DIM_END_DEFAULT;
    out->title_px = APP_CONFIG_TITLE_PX_DEFAULT;
    out->text_px = APP_CONFIG_TEXT_PX_DEFAULT;
    out->auto_dwell_s = APP_CONFIG_AUTO_DWELL_S_DEFAULT;
    out->auto_night_pause = 1;
    out->rot_plan[0] = (app_rot_plan_t){ .workdays = 1, .from = 6 * 60, .to = 9 * 60 };
    out->rot_plan[1] = (app_rot_plan_t){ .from = 17 * 60, .to = 22 * 60 };
    out->ov_show = 1;
    out->nav_ip = 0;
    out->nav_qr = 1;
    out->nav_page = 1;
    out->swipe_nav = 1;
    out->mon_moon = 1;
    out->mon_astro = 1;
    out->sp_start = 1;
    out->so_start = 1;
    snprintf(out->so_radios, sizeof(out->so_radios), "%s", APP_CONFIG_SONOS_RADIOS_DEFAULT);
    out->clk_out = 1;
    out->iss_loc = 1;
    out->pic_secs = APP_CONFIG_PIC_SECS_DEFAULT;
    out->sat_zoom = APP_CONFIG_SAT_ZOOM_DEFAULT;
    snprintf(out->ota_url, sizeof(out->ota_url), "%s", CONFIG_MULTIDISPLAY_OTA_DEFAULT_URL);
    out->ota_at = APP_CONFIG_OTA_AT_DEFAULT;
    out->ota_every_h = APP_CONFIG_OTA_EVERY_H_DEFAULT;
    snprintf(out->device_name, sizeof(out->device_name), "%s", APP_CONFIG_DEVNAME_DEFAULT);
    for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
        out->show[i] = APP_SHOW_WEATHER;
        out->radar_km[i] = APP_CONFIG_RADAR_KM_DEFAULT;
        out->ship_km[i] = APP_CONFIG_SHIP_KM_DEFAULT;
        out->rain_km[i] = APP_CONFIG_RAIN_KM_DEFAULT;
        out->road_km[i] = APP_CONFIG_ROAD_KM_DEFAULT;
    }
    out->xmas = APP_XMAS_SEASON; /* decorated through Christmas unless turned off */
}

esp_err_t app_config_load(app_config_t *out)
{
    memset(out, 0, sizeof(*out));
    seed_defaults(out);

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        /* Never opened / never written - everything is default. */
        return ESP_OK;
    }

    load_str(h, "ssid", out->wifi_ssid, sizeof(out->wifi_ssid));
    load_str(h, "pass", out->wifi_pass, sizeof(out->wifi_pass));

    size_t blob_len = sizeof(out->locations);
    if (nvs_get_blob(h, "locs", out->locations, &blob_len) == ESP_OK) {
        uint8_t cnt = 1;
        nvs_get_u8(h, "loccnt", &cnt);
        if (cnt < 1) {
            cnt = 1;
        } else if (cnt > APP_CONFIG_MAX_LOCATIONS) {
            cnt = APP_CONFIG_MAX_LOCATIONS;
        }
        out->location_count = cnt;
    } else {
        out->location_count = 1;
    }

    /* Per-location screens and radar ranges: the weather only, and the
     * default range, if never saved. */
    if (!load_bits(h, "show", "showhi", out->show)) {
        for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
            out->show[i] = APP_SHOW_WEATHER;
        }
    }
    size_t len = sizeof(out->radar_km);
    if (nvs_get_blob(h, "radarkms", out->radar_km, &len) != ESP_OK || len != sizeof(out->radar_km)) {
        for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
            out->radar_km[i] = APP_CONFIG_RADAR_KM_DEFAULT;
        }
    }
    len = sizeof(out->ship_km);
    if (nvs_get_blob(h, "shipkms", out->ship_km, &len) != ESP_OK || len != sizeof(out->ship_km)) {
        for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
            out->ship_km[i] = APP_CONFIG_SHIP_KM_DEFAULT;
        }
    }
    len = sizeof(out->rain_km);
    if (nvs_get_blob(h, "rainkms", out->rain_km, &len) != ESP_OK || len != sizeof(out->rain_km)) {
        for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
            out->rain_km[i] = APP_CONFIG_RAIN_KM_DEFAULT;
        }
    }
    len = sizeof(out->road_km);
    if (nvs_get_blob(h, "roadkms", out->road_km, &len) != ESP_OK || len != sizeof(out->road_km)) {
        for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
            out->road_km[i] = APP_CONFIG_ROAD_KM_DEFAULT;
        }
    }
    len = sizeof(out->road_cam); /* the nearest cameras if never saved */
    if (nvs_get_blob(h, "roadcams", out->road_cam, &len) != ESP_OK || len != sizeof(out->road_cam)) {
        memset(out->road_cam, 0, sizeof(out->road_cam));
    }
    load_road_more(h, out);
    len = sizeof(out->road_routes); /* the nearest routes if never saved */
    if (nvs_get_blob(h, "roadrts", out->road_routes, &len) != ESP_OK || len != sizeof(out->road_routes)) {
        memset(out->road_routes, 0, sizeof(out->road_routes));
    }
    len = sizeof(out->ship_min_len_m);
    if (nvs_get_blob(h, "shipminlens", out->ship_min_len_m, &len) != ESP_OK ||
        len != sizeof(out->ship_min_len_m)) {
        memset(out->ship_min_len_m, 0, sizeof(out->ship_min_len_m)); /* every ship if never saved */
    }
    len = sizeof(out->ship_near_km); /* no inner circle if never saved */
    if (nvs_get_blob(h, "shipnearkms", out->ship_near_km, &len) != ESP_OK || len != sizeof(out->ship_near_km)) {
        memset(out->ship_near_km, 0, sizeof(out->ship_near_km));
    }
    len = sizeof(out->ship_near_min_len_m);
    if (nvs_get_blob(h, "shipnearlens", out->ship_near_min_len_m, &len) != ESP_OK ||
        len != sizeof(out->ship_near_min_len_m)) {
        memset(out->ship_near_min_len_m, 0, sizeof(out->ship_near_min_len_m));
    }
    len = sizeof(out->ship_at); /* ships around the location itself if never saved */
    if (nvs_get_blob(h, "shipat", out->ship_at, &len) != ESP_OK || len != sizeof(out->ship_at)) {
        memset(out->ship_at, 0, sizeof(out->ship_at));
    }
    if (!load_bits(h, "autoshow", "autoshowhi", out->auto_show)) {
        memset(out->auto_show, 0, sizeof(out->auto_show)); /* nothing in the rotation if never saved */
    }
    nvs_get_u16(h, "autoidle", &out->auto_idle_min); /* off if never saved */
    nvs_get_u16(h, "autodwell", &out->auto_dwell_s);
    nvs_get_u8(h, "autoov", &out->auto_overview);
    nvs_get_u8(h, "ovshow", &out->ov_show); /* keeps the default (shown) if never saved */
    nvs_get_u8(h, "ovip", &out->nav_ip);
    nvs_get_u8(h, "ovqr", &out->nav_qr); /* likewise */
    nvs_get_u8(h, "autonight", &out->auto_night_pause); /* keeps the default (on) if never saved */
    len = sizeof(out->departures); /* no departure boards if never saved */
    if (nvs_get_blob(h, "deps", out->departures, &len) != ESP_OK || len != sizeof(out->departures)) {
        memset(out->departures, 0, sizeof(out->departures));
    }
    for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
        out->departures[i][APP_CONFIG_DEPARTURES_MAX - 1] = '\0';
    }
    load_str(h, "aisid", out->ais_client_id, sizeof(out->ais_client_id));
    load_str(h, "aissec", out->ais_client_secret, sizeof(out->ais_client_secret));
    load_str(h, "yremail", out->yr_email, sizeof(out->yr_email));
    load_str(h, "webpass", out->web_pass, sizeof(out->web_pass));
    nvs_get_u8(h, "otaauto", &out->ota_auto); /* off if never saved */
    nvs_get_u16(h, "otaat", &out->ota_at);     /* 03:30 every 24 hours if never saved */
    nvs_get_u8(h, "otaevery", &out->ota_every_h);
    load_str(h, "otaurl", out->ota_url, sizeof(out->ota_url)); /* keeps the default if never saved */
    load_str(h, "devname", out->device_name, sizeof(out->device_name));
    nvs_get_u8(h, "scrctl", &out->screen_ctl); /* off if never saved */
    nvs_get_u8(h, "navpage", &out->nav_page);  /* on if never saved */
    nvs_get_u8(h, "swipenav", &out->swipe_nav); /* on if never saved */
    if (!app_config_email_valid(out->yr_email)) {
        out->yr_email[0] = '\0';
    }
    nvs_get_u8(h, "theme", &out->theme); /* leaves the light default if never saved */
    nvs_get_u8(h, "xmas", &out->xmas); /* the season's if never saved: a display updated to this gets it */
    nvs_get_u8(h, "dimon", &out->dim_enabled); /* these three keep the defaults if never saved */
    nvs_get_u8(h, "nightoff", &out->night_off); /* dims if never saved */
    nvs_get_u8(h, "nightwake", &out->night_wake_min);
    nvs_get_u16(h, "dimstart", &out->dim_start);
    nvs_get_u16(h, "dimend", &out->dim_end);
    nvs_get_u8(h, "titlepx", &out->title_px); /* the font settings too */
    nvs_get_u8(h, "titlebold", &out->title_bold);
    nvs_get_u8(h, "textpx", &out->text_px);
    nvs_get_u8(h, "textbold", &out->text_bold);
    nvs_get_u8(h, "calshow", &out->cal_show); /* no calendar if never saved */
    nvs_get_u8(h, "calrot", &out->cal_rotate);
    nvs_get_u8(h, "satshow", &out->sat_show); /* no satellite image if never saved */
    nvs_get_u8(h, "satrot", &out->sat_rotate);
    nvs_get_u8(h, "satzoom", &out->sat_zoom); /* 0 if never saved: the default, from sanitizing */
    nvs_get_u8(h, "satvis", &out->sat_visible);
    nvs_get_u8(h, "monshow", &out->mon_show); /* no month calendar if never saved */
    nvs_get_u8(h, "monrot", &out->mon_rotate);
    nvs_get_u8(h, "monmoon", &out->mon_moon); /* both on if never saved */
    nvs_get_u8(h, "monastro", &out->mon_astro);
    nvs_get_u8(h, "moncal", &out->mon_cal); /* off if never saved */
    nvs_get_u8(h, "clkshow", &out->clk_show); /* no clock screen if never saved */
    nvs_get_u8(h, "clkrot", &out->clk_rotate);
    const bool clkin_saved = nvs_get_u8(h, "clkin", &out->clk_in) == ESP_OK;
    nvs_get_u8(h, "spshow", &out->sp_show); /* no Spotify screen if never saved */
    nvs_get_u8(h, "sprot", &out->sp_rotate);
    nvs_get_u8(h, "spstart", &out->sp_start); /* the rotation may start from it if never saved */
    nvs_get_u8(h, "spdark", &out->sp_dark);   /* the theme's if never saved */
    load_str(h, "spid", out->sp_client_id, sizeof(out->sp_client_id));
    nvs_get_u8(h, "soshow", &out->so_show); /* no Sonos screen if never saved */
    nvs_get_u8(h, "sorot", &out->so_rotate);
    nvs_get_u8(h, "sostart", &out->so_start); /* the rotation may start from it if never saved */
    nvs_get_u8(h, "sodark", &out->so_dark);
    load_str(h, "soroom", out->so_room, sizeof(out->so_room));
    load_str(h, "soradios", out->so_radios, sizeof(out->so_radios)); /* the default if never saved */
    nvs_get_u8(h, "issshow", &out->iss_show); /* no ISS screen if never saved */
    nvs_get_u8(h, "issrot", &out->iss_rotate);
    nvs_get_u8(h, "issloc", &out->iss_loc); /* the first location if never saved */
    nvs_get_u8(h, "alshow", &out->al_show); /* no alarm screen if never saved */
    nvs_get_u8(h, "alrot", &out->al_rotate);
    nvs_get_u8(h, "picshow", &out->pic_show); /* no picture screen if never saved */
    nvs_get_u8(h, "picrot", &out->pic_rotate);
    nvs_get_u16(h, "picsec", &out->pic_secs); /* the default if never saved */
    nvs_get_u8(h, "shdl", &out->share_dl); /* nothing downloaded if never saved */
    load_str(h, "shgrp", out->share_groups, sizeof(out->share_groups));
    load_str(h, "shnick", out->share_nick, sizeof(out->share_nick));
    size_t plan_len = sizeof(out->rot_plan);
    app_rot_plan_t plans[APP_ROT_PLANS];
    if (nvs_get_blob(h, "rotplans", plans, &plan_len) == ESP_OK && plan_len == sizeof(plans)) {
        memcpy(out->rot_plan, plans, sizeof(plans)); /* the defaults, off, if never saved */
    }
    nvs_get_u8(h, "clkout", &out->clk_out); /* the first location if never saved */
    nvs_get_u16(h, "tempoff", (uint16_t *)&out->temp_offset_dc); /* uncalibrated if never saved */
    if (!clkin_saved) {
        out->clk_in = out->temp_offset_dc != 0; /* indoors if calibrated (it was shown by default) */
    }
    for (int i = 0; i < APP_CONFIG_CAL_FEEDS; i++) {
        char key[] = "calurl0";
        key[6] = (char)('0' + i);
        load_str(h, key, out->cal_url[i], sizeof(out->cal_url[i]));
    }
    nvs_close(h);
    sanitize_view_settings(out);

    return ESP_OK;
}

void app_config_log(const app_config_t *cfg)
{
    ESP_LOGI(TAG, "%u location(s), %s theme, fonts %u px%s / %u px%s, BarentsWatch credentials %s, "
             "yr contact %s, setup password %s", cfg->location_count, cfg->theme == APP_THEME_DARK ? "dark" : "light",
             cfg->title_px, cfg->title_bold ? " bold" : "", cfg->text_px, cfg->text_bold ? " bold" : "",
             (cfg->ais_client_id[0] && cfg->ais_client_secret[0]) ? "set" : "missing",
             cfg->yr_email[0] ? "set" : "none", cfg->web_pass[0] ? "set" : "none");
    ESP_LOGI(TAG, "overview %s; auto rotation: after %u min idle, %u s per screen, overview %s, %s at night",
             cfg->ov_show ? "shown" : "not shown", cfg->auto_idle_min, cfg->auto_dwell_s,
             cfg->auto_overview ? "included" : "not included",
             cfg->auto_night_pause ? "paused" : "running");
    ESP_LOGI(TAG, "firmware updates: %s from '%s'; name '%s'; screen control %s", cfg->ota_auto ? "automatic" : "manual",
             cfg->ota_url, cfg->device_name, cfg->screen_ctl ? "on" : "off");
    int feeds = 0;
    for (int i = 0; i < APP_CONFIG_CAL_FEEDS; i++) {
        feeds += cfg->cal_url[i][0] != '\0';
    }
    ESP_LOGI(TAG, "calendar: %s%s, %d calendar(s)", cfg->cal_show ? "shown" : "not shown",
             cfg->cal_rotate ? ", in the rotation" : "", feeds);
    ESP_LOGI(TAG, "satellite image of Europe: %s%s; close-ups x%u; %s", cfg->sat_show ? "shown" : "not shown",
             cfg->sat_rotate ? ", in the rotation" : "", cfg->sat_zoom,
             cfg->sat_visible ? "visible light by day" : "infrared always");
    ESP_LOGI(TAG, "month calendar: %s%s%s%s%s", cfg->mon_show ? "shown" : "not shown",
             cfg->mon_rotate ? ", in the rotation" : "", cfg->mon_moon ? ", moon phases" : "",
             cfg->mon_astro ? ", astronomy" : "", cfg->mon_cal ? ", calendar events" : "");
    ESP_LOGI(TAG, "clock: %s%s, indoors %s, temperature offset %+.1f, outdoors at location %u",
             cfg->clk_show ? "shown" : "not shown", cfg->clk_rotate ? ", in the rotation" : "",
             cfg->clk_in ? "shown" : "not shown", cfg->temp_offset_dc / 10.0,
             cfg->clk_out);
    ESP_LOGI(TAG, "Spotify: %s%s%s%s, client ID %s", cfg->sp_show ? "shown" : "not shown",
             cfg->sp_rotate ? ", in the rotation" : "", cfg->sp_start ? "" : ", the rotation not started from it",
             cfg->sp_dark ? ", dark" : "", cfg->sp_client_id[0] ? "set" : "not set");
    ESP_LOGI(TAG, "Sonos: %s%s%s%s, room %s, radio '%s'", cfg->so_show ? "shown" : "not shown",
             cfg->so_rotate ? ", in the rotation" : "", cfg->so_start ? "" : ", the rotation not started from it",
             cfg->so_dark ? ", dark" : "", cfg->so_room[0] ? "set" : "any", cfg->so_radios);
    ESP_LOGI(TAG, "ISS: %s%s, marking location %u", cfg->iss_show ? "shown" : "not shown",
             cfg->iss_rotate ? ", in the rotation" : "", cfg->iss_loc);
    for (int i = 0; i < cfg->location_count; i++) {
        ESP_LOGI(TAG, "  [%d] show%s%s%s%s%s%s%s%s%s%s%s, radar range %u km, ship range %u km around %s, "
                 "ships from %u m (%u m within %u km), rain range %u km, departures %s, "
                 "traffic %u km, camera %s, rotation 0x%03x",
                 i,
                 (cfg->show[i] & APP_SHOW_WEATHER) ? " weather" : "",
                 (cfg->show[i] & APP_SHOW_RADAR) ? " radar" : "",
                 (cfg->show[i] & APP_SHOW_SHIPS) ? " ships" : "",
                 (cfg->show[i] & APP_SHOW_RAIN) ? " rain" : "",
                 (cfg->show[i] & APP_SHOW_DEPARTURES) ? " departures" : "",
                 (cfg->show[i] & APP_SHOW_WEEK) ? " week" : "",
                 (cfg->show[i] & APP_SHOW_AIR) ? " air" : "",
                 (cfg->show[i] & APP_SHOW_TIDE) ? " tide" : "",
                 (cfg->show[i] & APP_SHOW_SAT) ? " satellite" : "",
                 (cfg->show[i] & APP_SHOW_ROAD) ? " traffic" : "",
                 (cfg->show[i] & APP_SHOW_AURORA) ? " aurora" : "",
                 cfg->radar_km[i], cfg->ship_km[i], cfg->ship_at[i].lat[0] ? "a place of their own" : "it", cfg->ship_min_len_m[i],
                 cfg->ship_near_min_len_m[i], cfg->ship_near_km[i], cfg->rain_km[i],
                 cfg->departures[i][0] ? "set" : "none", cfg->road_km[i], cfg->road_cam[i][0] ? "chosen" : "nearest",
                 cfg->auto_show[i]);
    }
    for (int i = 0; i < APP_ROT_PLANS; i++) {
        const app_rot_plan_t *r = &cfg->rot_plan[i];
        if (r->on) {
            ESP_LOGI(TAG, "rotation %02u:%02u-%02u:%02u%s: kinds 0x%06lx", r->from / 60, r->from % 60, r->to / 60,
                     r->to % 60, r->workdays ? " Mon-Fri" : "", (unsigned long)r->kinds);
        }
    }
}

uint32_t app_config_rot_kinds(const app_config_t *cfg, int wday, int min)
{
    for (int i = 0; i < APP_ROT_PLANS; i++) {
        const app_rot_plan_t *r = &cfg->rot_plan[i];
        if (!r->on || r->kinds == 0) {
            continue;
        }
        const bool wraps = r->from > r->to;
        if (wraps ? (min < r->from && min >= r->to) : (min < r->from || min >= r->to)) {
            continue;
        }
        const int day = wraps && min < r->to ? (wday + 6) % 7 : wday; /* the day it began */
        if (!r->workdays || (day >= 1 && day <= 5)) {
            return r->kinds;
        }
    }
    return 0;
}

esp_err_t app_config_save(const app_config_t *cfg)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }

    uint8_t cnt = cfg->location_count;
    if (cnt < 1) {
        cnt = 1;
    } else if (cnt > APP_CONFIG_MAX_LOCATIONS) {
        cnt = APP_CONFIG_MAX_LOCATIONS;
    }

    err = nvs_set_str(h, "ssid", cfg->wifi_ssid);
    if (err == ESP_OK) err = nvs_set_str(h, "pass", cfg->wifi_pass);
    if (err == ESP_OK) err = nvs_set_blob(h, "locs", cfg->locations, sizeof(cfg->locations));
    if (err == ESP_OK) err = nvs_set_u8(h, "loccnt", cnt);
    if (err == ESP_OK) err = save_bits(h, "show", "showhi", cfg->show);
    if (err == ESP_OK) err = nvs_set_blob(h, "radarkms", cfg->radar_km, sizeof(cfg->radar_km));
    if (err == ESP_OK) err = nvs_set_blob(h, "shipkms", cfg->ship_km, sizeof(cfg->ship_km));
    if (err == ESP_OK) err = nvs_set_blob(h, "shipminlens", cfg->ship_min_len_m, sizeof(cfg->ship_min_len_m));
    if (err == ESP_OK) err = nvs_set_blob(h, "shipnearkms", cfg->ship_near_km, sizeof(cfg->ship_near_km));
    if (err == ESP_OK) err = nvs_set_blob(h, "shipnearlens", cfg->ship_near_min_len_m, sizeof(cfg->ship_near_min_len_m));
    if (err == ESP_OK) err = nvs_set_blob(h, "shipat", cfg->ship_at, sizeof(cfg->ship_at));
    if (err == ESP_OK) err = nvs_set_blob(h, "rainkms", cfg->rain_km, sizeof(cfg->rain_km));
    if (err == ESP_OK) err = nvs_set_blob(h, "deps", cfg->departures, sizeof(cfg->departures));
    if (err == ESP_OK) err = nvs_set_blob(h, "roadkms", cfg->road_km, sizeof(cfg->road_km));
    if (err == ESP_OK) err = nvs_set_blob(h, "roadcams", cfg->road_cam, sizeof(cfg->road_cam));
    if (err == ESP_OK) err = save_road_more(h, cfg);
    if (err == ESP_OK) err = nvs_set_blob(h, "roadrts", cfg->road_routes, sizeof(cfg->road_routes));
    if (err == ESP_OK) err = save_bits(h, "autoshow", "autoshowhi", cfg->auto_show);
    if (err == ESP_OK) err = nvs_set_u16(h, "autoidle", cfg->auto_idle_min);
    if (err == ESP_OK) err = nvs_set_u16(h, "autodwell", cfg->auto_dwell_s);
    if (err == ESP_OK) err = nvs_set_u8(h, "autoov", cfg->auto_overview ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "ovshow", cfg->ov_show ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "ovip", cfg->nav_ip ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "ovqr", cfg->nav_qr ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "autonight", cfg->auto_night_pause ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_blob(h, "rotplans", cfg->rot_plan, sizeof(cfg->rot_plan));
    if (err == ESP_OK) err = nvs_set_str(h, "aisid", cfg->ais_client_id);
    if (err == ESP_OK) err = nvs_set_str(h, "aissec", cfg->ais_client_secret);
    if (err == ESP_OK) err = nvs_set_str(h, "yremail", cfg->yr_email);
    if (err == ESP_OK) err = nvs_set_str(h, "webpass", cfg->web_pass);
    if (err == ESP_OK) err = nvs_set_u8(h, "otaauto", cfg->ota_auto ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u16(h, "otaat", cfg->ota_at);
    if (err == ESP_OK) err = nvs_set_u8(h, "otaevery", cfg->ota_every_h);
    if (err == ESP_OK) err = nvs_set_str(h, "otaurl", cfg->ota_url);
    if (err == ESP_OK) err = nvs_set_str(h, "devname", cfg->device_name);
    if (err == ESP_OK) err = nvs_set_u8(h, "scrctl", cfg->screen_ctl ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "navpage", cfg->nav_page ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "swipenav", cfg->swipe_nav ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "theme", cfg->theme == APP_THEME_DARK ? APP_THEME_DARK : APP_THEME_LIGHT);
    if (err == ESP_OK) err = nvs_set_u8(h, "xmas", cfg->xmas <= APP_XMAS_SEASON ? cfg->xmas : APP_XMAS_SEASON);
    if (err == ESP_OK) err = nvs_set_u8(h, "dimon", cfg->dim_enabled ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "nightoff", cfg->night_off ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "nightwake", cfg->night_wake_min);
    if (err == ESP_OK) err = nvs_set_u16(h, "dimstart", cfg->dim_start);
    if (err == ESP_OK) err = nvs_set_u16(h, "dimend", cfg->dim_end);
    if (err == ESP_OK) err = nvs_set_u8(h, "titlepx", cfg->title_px);
    if (err == ESP_OK) err = nvs_set_u8(h, "titlebold", cfg->title_bold ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "textpx", cfg->text_px);
    if (err == ESP_OK) err = nvs_set_u8(h, "textbold", cfg->text_bold ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "calshow", cfg->cal_show ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "calrot", cfg->cal_rotate ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "satshow", cfg->sat_show ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "satrot", cfg->sat_rotate ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "satzoom", cfg->sat_zoom);
    if (err == ESP_OK) err = nvs_set_u8(h, "satvis", cfg->sat_visible ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "monshow", cfg->mon_show ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "monrot", cfg->mon_rotate ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "monmoon", cfg->mon_moon ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "monastro", cfg->mon_astro ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "moncal", cfg->mon_cal ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "clkshow", cfg->clk_show ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "clkrot", cfg->clk_rotate ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "clkin", cfg->clk_in ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "spshow", cfg->sp_show ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "sprot", cfg->sp_rotate ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "spstart", cfg->sp_start ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "spdark", cfg->sp_dark ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_str(h, "spid", cfg->sp_client_id);
    if (err == ESP_OK) err = nvs_set_u8(h, "soshow", cfg->so_show ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "sorot", cfg->so_rotate ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "sostart", cfg->so_start ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "sodark", cfg->so_dark ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_str(h, "soroom", cfg->so_room);
    if (err == ESP_OK) err = nvs_set_str(h, "soradios", cfg->so_radios);
    if (err == ESP_OK) err = nvs_set_u8(h, "issshow", cfg->iss_show ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "issrot", cfg->iss_rotate ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "issloc", cfg->iss_loc);
    if (err == ESP_OK) err = nvs_set_u8(h, "alshow", cfg->al_show ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "alrot", cfg->al_rotate ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "picshow", cfg->pic_show ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(h, "picrot", cfg->pic_rotate ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u16(h, "picsec", cfg->pic_secs);
    if (err == ESP_OK) err = nvs_set_u8(h, "shdl", cfg->share_dl ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_str(h, "shgrp", cfg->share_groups);
    if (err == ESP_OK) err = nvs_set_str(h, "shnick", cfg->share_nick);
    if (err == ESP_OK) err = nvs_set_u8(h, "clkout", cfg->clk_out);
    if (err == ESP_OK) err = nvs_set_u16(h, "tempoff", (uint16_t)cfg->temp_offset_dc);
    for (int i = 0; err == ESP_OK && i < APP_CONFIG_CAL_FEEDS; i++) {
        char key[] = "calurl0";
        key[6] = (char)('0' + i);
        err = nvs_set_str(h, key, cfg->cal_url[i]);
    }
    if (err == ESP_OK) err = nvs_set_u8(h, "prov", 1);
    if (err == ESP_OK) err = nvs_commit(h);

    nvs_close(h);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "saved: %u location(s)", cnt);
    } else {
        ESP_LOGE(TAG, "save failed: %s", esp_err_to_name(err));
    }
    return err;
}

bool app_config_is_provisioned(void)
{
    /* A build that already carries a real WiFi SSID in sdkconfig (not the
     * "myssid" placeholder) is considered set up - it connects straight away
     * and the web page is only for later edits. A fresh build with the
     * placeholder starts in the setup portal. Either way, a Save through the
     * portal takes over from then on. */
    if (strcmp(CONFIG_MULTIDISPLAY_WIFI_SSID, "myssid") != 0) {
        return true;
    }

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    uint8_t prov = 0;
    esp_err_t err = nvs_get_u8(h, "prov", &prov);
    nvs_close(h);
    return err == ESP_OK && prov != 0;
}

void app_config_hostname(const char *in, char *out, size_t out_len)
{
    size_t n = 0;
    bool dash = false; /* a '-' is due before the next letter */
    for (const unsigned char *p = (const unsigned char *)in; *p && n + 1 < out_len; p++) {
        const char *add = NULL;
        char one[2] = { 0, 0 };
        if (*p >= 'A' && *p <= 'Z') {
            one[0] = (char)(*p - 'A' + 'a');
        } else if ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9')) {
            one[0] = (char)*p;
        } else if (p[0] == 0xC3 && p[1] != 0) { /* æ ø å Æ Ø Å in UTF-8 */
            const unsigned char c = p[1] | 0x20;
            add = (c == 0xA6) ? "ae" : (c == 0xB8) ? "o" : (c == 0xA5) ? "aa" : NULL;
            p++;
        } else if (*p == ' ' || *p == '-' || *p == '_' || *p == '.') {
            dash = n > 0;
            continue;
        } else {
            continue; /* anything else: left out */
        }
        if (add == NULL) {
            add = one;
        }
        if (dash && n + 1 < out_len) {
            out[n++] = '-';
        }
        dash = false;
        for (; *add && n + 1 < out_len; add++) {
            out[n++] = *add;
        }
    }
    while (n > 0 && out[n - 1] == '-') {
        n--;
    }
    out[n] = '\0';
}

/* The folder of the manifest at `ota_url` (http:// or https://, or https://
 * only with `https`) and `sub` in it, into out; "" if it isn't one. */
static void site_url(const char *ota_url, bool https, const char *sub, char *out, size_t out_len)
{
    out[0] = '\0';
    const char *host = NULL;
    if (!https && strncmp(ota_url, "http://", 7) == 0) {
        host = ota_url + 7;
    } else if (strncmp(ota_url, "https://", 8) == 0) {
        host = ota_url + 8;
    }
    if (host == NULL || *host == '\0' || *host == '/') {
        return;
    }
    /* Up to the last '/' of the path (the manifest's folder), leaving out
     * any query; just the host if there is no path. */
    size_t len = strcspn(ota_url, "?#");
    size_t dir = (size_t)(host - ota_url) + strcspn(host, "/?#");
    for (size_t i = dir; i < len; i++) {
        if (ota_url[i] == '/') {
            dir = i;
        }
    }
    if (dir + strlen(sub) + 2 > out_len) {
        return;
    }
    snprintf(out, out_len, "%.*s/%s", (int)dir, ota_url, sub);
}

void app_config_guide_url(const char *ota_url, char *out, size_t out_len)
{
    site_url(ota_url, false, "bruk/", out, out_len);
}

void app_config_report_url(const char *ota_url, char *out, size_t out_len)
{
    site_url(ota_url, false, "feil/", out, out_len);
}

void app_config_share_url(const char *ota_url, char *out, size_t out_len)
{
    site_url(ota_url, false, "deling/", out, out_len);
}

bool app_config_road_cam_valid(const char *id)
{
    if (strlen(id) >= APP_CONFIG_ROAD_CAM_MAX) {
        return false;
    }
    for (const char *p = id; *p; p++) {
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '_' ||
              *p == '-')) {
            return false;
        }
    }
    return true;
}

/* Whether `ids`, shorter than `size`, is "" or 1 to `most` ids by commas. */
static bool ids_valid(const char *ids, size_t size, int most)
{
    if (ids[0] == '\0') {
        return true;
    }
    if (strlen(ids) >= size) {
        return false;
    }
    int n = 0;
    for (const char *p = ids;;) {
        const char *comma = strchr(p, ',');
        const size_t len = comma ? (size_t)(comma - p) : strlen(p);
        char id[APP_CONFIG_ROAD_CAM_MAX];
        if (len == 0 || len >= sizeof(id) || ++n > most) {
            return false;
        }
        memcpy(id, p, len);
        id[len] = '\0';
        if (!app_config_road_cam_valid(id)) {
            return false;
        }
        if (comma == NULL) {
            return true;
        }
        p = comma + 1;
    }
}

bool app_config_road_routes_valid(const char *ids)
{
    return ids_valid(ids, APP_CONFIG_ROAD_ROUTES_MAX, APP_CONFIG_ROAD_ROUTES_N);
}

bool app_config_road_more_valid(const char *ids)
{
    return ids_valid(ids, APP_CONFIG_ROAD_MORE_MAX, APP_CONFIG_ROAD_CAMS - 1);
}

int app_config_road_cams(const app_config_t *cfg, int loc)
{
    const char *p = cfg->road_more[loc];
    int n = p[0] != '\0' ? 2 : 1;
    for (; *p; p++) {
        n += *p == ',';
    }
    return n;
}

void app_config_road_cam_id(const app_config_t *cfg, int loc, int n, char id[APP_CONFIG_ROAD_CAM_MAX])
{
    const char *p = n == 0 ? cfg->road_cam[loc] : cfg->road_more[loc];
    for (int k = 1; k < n && p != NULL; k++) {
        p = strchr(p, ',');
        p = p != NULL ? p + 1 : NULL;
    }
    snprintf(id, APP_CONFIG_ROAD_CAM_MAX, "%.*s", p != NULL ? (int)strcspn(p, ",") : 0, p != NULL ? p : "");
}

void app_config_road_url(const char *ota_url, char *out, size_t out_len)
{
    site_url(ota_url, false, "veg/", out, out_len);
}

void app_config_radio_url(const char *ota_url, const char *file, char *out, size_t out_len)
{
    site_url(ota_url, false, "bruk/radio/", out, out_len);
    const size_t n = strlen(out);
    if (n > 0 && n + strlen(file) < out_len) {
        memcpy(out + n, file, strlen(file) + 1);
    } else {
        out[0] = '\0';
    }
}

void app_config_radio_stream_url(const char *ota_url, const char *key, char *out, size_t out_len)
{
    out[0] = '\0';
    if (strncmp(ota_url, "http://", 7) != 0) {
        return;
    }
    site_url(ota_url, false, "radio/", out, out_len);
    const size_t n = strlen(out);
    if (n > 0 && n + strlen(key) + strlen(".mp3") < out_len) {
        snprintf(out + n, out_len - n, "%s.mp3", key);
    } else {
        out[0] = '\0';
    }
}

void app_config_spotify_redirect(const char *ota_url, char *out, size_t out_len)
{
    site_url(ota_url, true, "spotify/", out, out_len);
}

bool app_config_temp_offset_from(int ref_dc, int chip_dc, int16_t *out)
{
    const int dc = ref_dc - chip_dc;
    if (ref_dc < APP_CONFIG_TEMP_REF_MIN || ref_dc > APP_CONFIG_TEMP_REF_MAX || dc < -APP_CONFIG_TEMP_OFFSET_MAX ||
        dc > APP_CONFIG_TEMP_OFFSET_MAX) {
        return false;
    }
    *out = (int16_t)dc;
    return true;
}

bool app_config_ota_url_valid(const char *url)
{
    if (url[0] == '\0') {
        return true;
    }
    const char *rest = strncmp(url, "http://", 7) == 0    ? url + 7
                       : strncmp(url, "https://", 8) == 0 ? url + 8
                                                          : NULL;
    if (rest == NULL || *rest == '\0' || *rest == '/') {
        return false;
    }
    for (const char *c = rest; *c; c++) {
        if (!isalnum((unsigned char)*c) && strchr("-._~:/?#[]@!$&()*+,;=%", *c) == NULL) {
            return false;
        }
    }
    return true;
}

bool app_config_spotify_id_valid(const char *id)
{
    if (strlen(id) != APP_CONFIG_SPOTIFY_ID_MAX - 1) {
        return id[0] == '\0';
    }
    for (const char *c = id; *c; c++) {
        if (!isxdigit((unsigned char)*c)) {
            return false;
        }
    }
    return true;
}

void app_config_sanitize(app_config_t *cfg)
{
    sanitize_view_settings(cfg);
}

bool app_config_coord_valid(const char *text, bool is_latitude)
{
    if (text == NULL || text[0] == '\0') {
        return false;
    }
    char *end = NULL;
    double v = strtod(text, &end);
    if (end == text || *end != '\0') {
        return false;
    }
    double limit = is_latitude ? 90.0 : 180.0;
    return v >= -limit && v <= limit;
}

const app_location_t *app_config_ship_centre(const app_config_t *cfg, int i)
{
    return cfg->ship_at[i].lat[0] != '\0' ? &cfg->ship_at[i] : &cfg->locations[i];
}

bool app_config_cal_url_valid(const char *text)
{
    if (text == NULL || (strncmp(text, "https://", 8) != 0 && strncmp(text, "http://", 7) != 0 &&
                         strncmp(text, "webcal://", 9) != 0)) {
        return false;
    }
    for (const char *c = text; *c; c++) {
        if ((unsigned char)*c <= ' ' || (unsigned char)*c >= 0x7f) {
            return false;
        }
    }
    return true;
}

bool app_config_email_valid(const char *text)
{
    if (text == NULL) {
        return false;
    }
    const char *at = strchr(text, '@');
    if (at == NULL || at == text || at[1] == '\0' || strchr(at + 1, '@') != NULL) {
        return false;
    }
    for (const char *c = text; *c; c++) {
        if ((unsigned char)*c <= ' ' || *c == 0x7f || *c == '(' || *c == ')') {
            return false;
        }
    }
    return true;
}

/* The screen on show as saved: the kind and the location's coordinates, as
 * text ("18 59.9139 10.7522"), and a traffic screen's camera after its
 * first ("18 59.9139 10.7522 1"). */
#define LAST_VIEW_MAX (8 + 2 * APP_CONFIG_COORD_MAX)

static void last_view_text(char *out, size_t len, uint8_t kind, const app_location_t *loc, uint8_t cam)
{
    if (loc != NULL && cam > 0) {
        snprintf(out, len, "%u %s %s %u", kind, loc->lat, loc->lon, cam);
    } else if (loc != NULL) {
        snprintf(out, len, "%u %s %s", kind, loc->lat, loc->lon);
    } else {
        snprintf(out, len, "%u", kind);
    }
}

esp_err_t app_config_save_last_view(uint8_t kind, const app_location_t *loc, uint8_t cam)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    char t[LAST_VIEW_MAX];
    last_view_text(t, sizeof(t), kind, loc, cam);
    err = nvs_set_str(h, "viewat", t);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

int app_config_find_last_view(const app_config_t *cfg, const uint8_t *kinds, const int8_t *locs,
                              const uint8_t *cams, int n)
{
    nvs_handle_t h;
    uint8_t number = 0;
    char was[LAST_VIEW_MAX] = "";
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        load_str(h, "viewat", was, sizeof(was));
        nvs_get_u8(h, "view", &number); /* 1.47 and before */
        nvs_close(h);
    }
    if (was[0] == '\0') {
        return number < n ? number : 0;
    }
    int same_kind = 0;
    for (int i = n - 1; i >= 0; i--) {
        same_kind = kinds[i] == atoi(was) ? i : same_kind;
    }
    for (int i = 0; i < n; i++) {
        char t[LAST_VIEW_MAX];
        last_view_text(t, sizeof(t), kinds[i], locs[i] >= 0 ? &cfg->locations[locs[i]] : NULL,
                       cams[i]);
        if (strcmp(t, was) == 0) {
            return i;
        }
    }
    return same_kind;
}

esp_err_t app_config_save_web_pass(const char *kept)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, "webpass", kept);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t app_config_save_xmas_now(uint8_t on)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u8(h, "xmasnow", on ? 1 : 0);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

uint8_t app_config_load_xmas_now(void)
{
    nvs_handle_t h;
    uint8_t on = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "xmasnow", &on); /* leaves `on` at 0 if never saved */
        nvs_close(h);
    }
    return on ? 1 : 0;
}
