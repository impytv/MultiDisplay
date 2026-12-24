/* The traffic screen: a road camera, the road weather by it, and the
 * traffic messages around a location - Statens vegvesen's data through
 * the update site's veg/ service (components/road_client.c,
 * server/veg/veg.py), which holds the login to it.
 *
 *  - Left: a camera's picture (one chosen on the setup page, or the
 *    nearest; with more than one chosen, a screen for each), with its name, the road and when it was taken under it,
 *    and the road weather measured nearest the camera.
 *  - Right: the traffic messages in force now within the location's
 *    radius, nearest first: what (closures in red), where and how far.
 *
 * The messages and the weather are fetched every few minutes, the picture
 * every minute while the screen is on show. The picture's pixels (PSRAM)
 * are only kept while it is. */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "misc/cache/instance/lv_image_cache.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"

#include "app.h"
#include "diag.h"
#include "display_key.h"
#include "draw.h"
#include "nb_text.h"
#include "road.h"
#include "road_client.h"
#include "share_util.h"
#include "theme.h"
#include "waveshare_rgb_lcd_port.h"

static const char *TAG = "road";

#define RD_X         12
#define RD_TOP       56
#define RD_IMG_W     448 /* both multiples of 16, so the decoder adds no padding */
#define RD_IMG_H     336
#define RD_COL_X     (RD_X + RD_IMG_W + 16)
#define RD_COL_W     (BOARD_LCD_H_RES - RD_COL_X - RD_X)
#define RD_BOTTOM    (BOARD_LCD_V_RES - 4)
#define RD_FETCH_MS  (5 * 60 * 1000)
#define RD_KEEP_MS   (60 * 60 * 1000) /* older than this isn't shown */
#define RD_IMAGE_MS  (60 * 1000)
#define RD_RETRY_MS  30000
#define RD_OLD_S     (30 * 60)        /* a picture older than this is marked */
#define RD_RED       0xE74C3C
#define RD_ORANGE    0xE67E22
#define RD_YELLOW    0xD4AC0D

static lv_obj_t *s_root, *s_canvas, *s_title, *s_updated, *s_img;
/* Each camera of a location is a screen: its "slot" (slot_of). */
#define SLOTS (APP_CONFIG_MAX_LOCATIONS * APP_CONFIG_ROAD_CAMS)
static int s_slot = -1;

/* What each screen says, in PSRAM: for the HELD_MAX last on show or fetched
 * for (6 KB each; there may be many cameras), NULL for the others. */
#define HELD_MAX 8
static road_t *s_road[SLOTS];
static road_t *s_spare[HELD_MAX]; /* not in use yet */
static uint32_t s_used[SLOTS];    /* when last asked for: a count, 0 = never */
static fetch_stamp_t s_at[SLOTS];
static road_t *s_scratch;
static bool s_failed; /* the last poll failed while older data is shown */

/* The picture on show: RGB565, RD_IMG_W x RD_IMG_H, of camera s_px_cam for
 * screen s_px_slot; NULL while there is none. */
static uint16_t *s_px;
static lv_image_dsc_t s_dsc;
static char s_px_cam[ROAD_ID_MAX];
static int s_px_slot = -1;
static fetch_stamp_t s_px_at;
static bool s_px_failed;

static int slot_of(int loc, int cam)
{
    return loc * APP_CONFIG_ROAD_CAMS + cam;
}

static lv_color_t text_colour(void)
{
    return theme_color(0xDDE6EE, 0x1B2631);
}

static lv_color_t dim_colour(void)
{
    return theme_color(0x8AA0B4, 0x5D6D7E);
}

static lv_color_t box_colour(void)
{
    return theme_color(0x22313F, 0xE5E8EB);
}

static const road_t *shown(void)
{
    return (s_slot >= 0 && s_road[s_slot] != NULL && stamp_fresh(&s_at[s_slot], RD_KEEP_MS)) ? s_road[s_slot] : NULL;
}

/* "1,8" - one decimal with a comma, or "" for NAN. */
static void dec1(char *dst, size_t len, float v)
{
    if (isnan(v)) {
        dst[0] = '\0';
        return;
    }
    const int t = (int)lroundf(v * 10.0f);
    snprintf(dst, len, "%s%d,%d", t < 0 ? "-" : "", abs(t) / 10, abs(t) % 10);
}

/* "13:09", or "lør 13:09" on another day. */
static void hhmm(char *dst, size_t len, int64_t t)
{
    const time_t tt = (time_t)t, now = time(NULL);
    struct tm a;
    localtime_r(&tt, &a);
    if (nb_day_number(tt) == nb_day_number(now)) {
        snprintf(dst, len, "%02d:%02d", a.tm_hour, a.tm_min);
    } else {
        snprintf(dst, len, "%s %02d:%02d", NB_WEEKDAY_SHORT[a.tm_wday], a.tm_hour, a.tm_min);
    }
}

/* Under the picture: the camera, then the road weather. */
static void draw_under_picture(lv_layer_t *layer, const road_t *r, int lh)
{
    const lv_color_t c_txt = text_colour(), c_dim = dim_colour();
    int y = RD_TOP + RD_IMG_H + 4;
    char line[200], a[16], b[16];
    if (r->has_cam) {
        int n = snprintf(line, sizeof(line), "%s", r->cam_name);
        if (r->cam_dir[0]) {
            /* As Vegvesen gives it, "Mot Oslo": after the name, "mot Oslo". */
            const char c0 = r->cam_dir[0];
            n += snprintf(line + n, sizeof(line) - n, " %c%s", c0 >= 'A' && c0 <= 'Z' ? c0 - 'A' + 'a' : c0,
                          r->cam_dir + 1);
        }
        if (r->cam_road[0] && n < (int)sizeof(line)) {
            snprintf(line + n, sizeof(line) - n, ", %s", r->cam_road);
        }
        const time_t now = time(NULL);
        const bool old = r->taken > 0 && now - r->taken > RD_OLD_S;
        int tw = 0;
        if (r->taken > 0) {
            char t[24], when[40];
            hhmm(t, sizeof(t), r->taken);
            snprintf(when, sizeof(when), "%s %s", old ? "bilde fra" : "kl.", t);
            tw = draw_text_w(when) + 4;
            draw_text(layer, when, RD_X + RD_IMG_W - tw, y, tw, LV_TEXT_ALIGN_RIGHT,
                      old ? lv_color_hex(STALE_COLOUR) : c_dim);
        }
        draw_text_fit(layer, line, RD_X, y, RD_IMG_W - tw - 8, c_txt);
        y += lh;
    }
    if (!r->has_wx || y + lh > RD_BOTTOM) {
        return;
    }
    /* Temperatures and wind on one line, the road and the site on the next. */
    int n = 0;
    line[0] = '\0';
    if (!isnan(r->air)) {
        dec1(a, sizeof(a), r->air);
        n += snprintf(line + n, sizeof(line) - n, "Luft %s\xC2\xB0   ", a);
    }
    if (!isnan(r->surface)) {
        dec1(a, sizeof(a), r->surface);
        n += snprintf(line + n, sizeof(line) - n, "Vegbane %s\xC2\xB0   ", a);
    }
    if (!isnan(r->wind) && n < (int)sizeof(line)) {
        dec1(a, sizeof(a), r->wind);
        if (!isnan(r->gust) && r->gust > r->wind) {
            dec1(b, sizeof(b), r->gust);
            n += snprintf(line + n, sizeof(line) - n, "Vind %s (%s) m/s", a, b);
        } else {
            n += snprintf(line + n, sizeof(line) - n, "Vind %s m/s", a);
        }
    }
    if (line[0]) {
        draw_text_fit(layer, line, RD_X, y, RD_IMG_W, c_txt);
        y += lh;
    }
    if (y + lh > RD_BOTTOM) {
        return;
    }
    n = 0;
    line[0] = '\0';
    if (r->condition[0]) {
        n += snprintf(line + n, sizeof(line) - n, "%s, ", r->condition);
    }
    if (!isnan(r->friction) && n < (int)sizeof(line)) {
        dec1(a, sizeof(a), r->friction);
        n += snprintf(line + n, sizeof(line) - n, "friksjon %s, ", a);
    }
    if (r->visibility >= 0 && r->visibility < 2000 && n < (int)sizeof(line)) {
        n += snprintf(line + n, sizeof(line) - n, "sikt %d m, ", r->visibility);
    }
    if (n < (int)sizeof(line)) {
        if (r->wx_time > 0) {
            hhmm(a, sizeof(a), r->wx_time);
        }
        if (r->wx_name[0] && r->wx_time > 0) {
            snprintf(line + n, sizeof(line) - n, "m\xC3\xA5lt %s kl. %s", r->wx_name, a);
        } else if (r->wx_name[0]) {
            snprintf(line + n, sizeof(line) - n, "m\xC3\xA5lt %s", r->wx_name);
        } else if (r->wx_time > 0) {
            snprintf(line + n, sizeof(line) - n, "m\xC3\xA5lt kl. %s", a);
        } else if (n >= 2) {
            line[n - 2] = '\0'; /* the last ", " */
        }
    }
    /* "Målt ..." too: only its first byte, ASCII, changes. */
    if (line[0] >= 'a' && line[0] <= 'z') {
        line[0] -= 'a' - 'A';
    }
    draw_text_fit(layer, line, RD_X, y, RD_IMG_W, c_dim);
}

static lv_color_t msg_colour(const road_msg_t *m)
{
    if (m->closed || m->severity >= 4) {
        return lv_color_hex(RD_RED);
    }
    return lv_color_hex(m->severity >= 3 ? RD_ORANGE : RD_YELLOW);
}

/* "4,8 km", or "her" for one at the location. */
static void km_text(char *dst, size_t len, float km)
{
    if (km < 0.5f) {
        snprintf(dst, len, "her");
    } else if (km < 10.0f) {
        char a[12];
        dec1(a, sizeof(a), km);
        snprintf(dst, len, "%.11s km", a);
    } else {
        snprintf(dst, len, "%d km", (int)lroundf(km));
    }
}

/* Whether route b is route a the other way: its " - "-parted names in
 * reverse order ("A - B - C" and "C - B - A"). */
static bool route_reversed(const char *a, const char *b)
{
    const char *pa[6], *pb[6];
    size_t la[6], lb[6];
    int na = 0, nb = 0;
    for (const char *s = a; na < 6;) {
        const char *d = strstr(s, " - ");
        pa[na] = s;
        la[na++] = d ? (size_t)(d - s) : strlen(s);
        if (d == NULL) {
            break;
        }
        s = d + 3;
    }
    for (const char *s = b; nb < 6;) {
        const char *d = strstr(s, " - ");
        pb[nb] = s;
        lb[nb++] = d ? (size_t)(d - s) : strlen(s);
        if (d == NULL) {
            break;
        }
        s = d + 3;
    }
    if (na < 2 || na != nb) {
        return false;
    }
    for (int k = 0; k < na; k++) {
        if (la[k] != lb[na - 1 - k] || strncmp(pa[k], pb[na - 1 - k], la[k]) != 0) {
            return false;
        }
    }
    return true;
}

/* Right, at the top: the travel times on the routes nearest, if any, a
 * route and its way back together; a delay orange, red when Vegvesen
 * calls it congested. Where the messages start below. */
static int draw_travel(lv_layer_t *layer, const road_t *r, int lh)
{
    int y = RD_TOP;
    if (r->travel_count == 0) {
        return y;
    }
    const lv_color_t c_txt = text_colour(), c_dim = dim_colour();
    draw_text_fit(layer, "Reisetid n\xC3\xA5", RD_COL_X, y, RD_COL_W, c_dim);
    y += lh;
    for (int i = 0; i < r->travel_count && y + 2 * lh <= RD_BOTTOM; i++) {
        /* A route and its way back (veg.py lists them together): the name
         * once, "Grefsen – Karihaugen", then "→ 8 min   ← 19 min (+12)". */
        const road_travel_t *t = &r->travel[i], *back = NULL;
        char name[ROAD_NAME_MAX + 16];
        if (i + 1 < r->travel_count && route_reversed(t->name, r->travel[i + 1].name)) {
            back = &r->travel[++i];
        }
        /* "A - B - C" as "A – B – C". */
        size_t n = 0;
        for (const char *p = t->name; *p && n + 1 < sizeof(name);) {
            if (strncmp(p, " - ", 3) == 0) {
                if (n + 5 >= sizeof(name)) {
                    break; /* no room for " – " and the end */
                }
                memcpy(name + n, " \xE2\x80\x93 ", 5);
                n += 5;
                p += 3;
            } else {
                name[n++] = *p++;
            }
        }
        name[n] = '\0';
        draw_text_fit(layer, name, RD_COL_X, y, RD_COL_W, c_txt);
        y += lh;
        int x = RD_COL_X;
        const road_travel_t *ways[2] = { t, back };
        for (int k = 0; k < 2 && ways[k] != NULL; k++) {
            const road_travel_t *v = ways[k];
            const int late = v->min - v->normal_min;
            const bool delayed = late >= 3 && v->min * 10 >= v->normal_min * 13;
            char when[48];
            if ((delayed || v->slow) && late > 0) {
                snprintf(when, sizeof(when), "%s %d min (+%d)", k == 0 ? "\xE2\x86\x92" : "\xE2\x86\x90", v->min,
                         late > 0 ? late : 0);
            } else {
                snprintf(when, sizeof(when), "%s %d min", k == 0 ? "\xE2\x86\x92" : "\xE2\x86\x90", v->min);
            }
            const int tw = draw_text_w(when) + 4;
            draw_text(layer, when, x, y, tw, LV_TEXT_ALIGN_LEFT,
                      v->slow ? lv_color_hex(RD_RED) : delayed ? lv_color_hex(RD_ORANGE) : c_dim);
            x += tw + 24;
        }
        y += lh + 4;
    }
    return y + 10;
}

/* Right: the traffic messages, as many as there is room for. */
static void draw_messages(lv_layer_t *layer, const road_t *r, int lh)
{
    const lv_color_t c_txt = text_colour(), c_dim = dim_colour();
    const int x = RD_COL_X + 10, w = RD_COL_W - 10;
    const int km = g_cfg->road_km[s_slot / APP_CONFIG_ROAD_CAMS];
    char line[ROAD_PLACE_MAX + 24];
    int y = draw_travel(layer, r, lh);
    if (r->total == 0) {
        snprintf(line, sizeof(line), "Ingen trafikkmeldinger innen %d km.", km);
        draw_text_wrap(layer, line, RD_COL_X, y, RD_COL_W, 3, c_dim);
        return;
    }
    snprintf(line, sizeof(line), "%d %s innen %d km", r->total, r->total == 1 ? "melding" : "meldinger", km);
    draw_text_fit(layer, line, RD_COL_X, y, RD_COL_W, c_dim);
    y += lh + 6;
    int drawn = 0;
    for (int i = 0; i < r->count; i++) {
        const road_msg_t *m = &r->msgs[i];
        /* The heading and the place at least, and room left for "og N til". */
        const bool last = i == r->count - 1 && r->count == r->total;
        const int reserve = last ? 0 : lh;
        if (y + 2 * lh + reserve > RD_BOTTOM) {
            break;
        }
        const int text_lines = m->text[0] ? draw_text_lines(m->text, w, 2) : 0;
        int lines = 2 + text_lines;
        while (lines > 2 && y + lines * lh + reserve > RD_BOTTOM) {
            lines--;
        }
        draw_rect(layer, RD_COL_X, y + 2, RD_COL_X + 4, y + lines * lh - 2, 2, msg_colour(m));
        char dist[24];
        km_text(dist, sizeof(dist), m->km);
        const int dw = draw_text_w(dist) + 4;
        draw_text(layer, dist, x + w - dw, y, dw, LV_TEXT_ALIGN_RIGHT, c_dim);
        if (m->road[0] && strncmp(m->place, m->road, strlen(m->road)) != 0) {
            snprintf(line, sizeof(line), "%s, %s", m->kind, m->road);
        } else {
            snprintf(line, sizeof(line), "%s", m->kind);
        }
        draw_text_fit(layer, line, x, y, w - dw - 6, m->closed ? lv_color_hex(RD_RED) : c_txt);
        draw_text_fit(layer, m->place[0] ? m->place : m->road, x, y + lh, w, c_dim);
        if (lines > 2) {
            draw_text_wrap(layer, m->text, x, y + 2 * lh, w, lines - 2, c_txt);
        }
        y += lines * lh + 8;
        drawn++;
    }
    if (drawn < r->total && y + lh <= RD_BOTTOM) {
        snprintf(line, sizeof(line), "og %d til", r->total - drawn);
        draw_text_fit(layer, line, RD_COL_X, y, RD_COL_W, c_dim);
    }
}

static void road_draw_cb(lv_event_t *e)
{
    const road_t *r = shown();
    if (r == NULL) {
        return;
    }
    lv_layer_t *layer = lv_event_get_layer(e);
    const int lh = lv_font_get_line_height(g_font_body);
    /* Where the picture goes, until it is in. */
    if (s_px == NULL || s_px_slot != s_slot) {
        draw_rect(layer, RD_X, RD_TOP, RD_X + RD_IMG_W - 1, RD_TOP + RD_IMG_H - 1, 6, box_colour());
        const char *note = !r->has_cam ? "Ingen vegkamera funnet"
                           : s_px_failed ? "Fikk ikke bildet fra kameraet" : "Henter bilde...";
        draw_text(layer, note, RD_X, RD_TOP + RD_IMG_H / 2 - lh / 2, RD_IMG_W, LV_TEXT_ALIGN_CENTER, dim_colour());
    }
    draw_under_picture(layer, r, lh);
    draw_messages(layer, r, lh);
}

/* The picture object shows s_px if it is this screen's (adapter lock
 * held). */
static void picture_show(void)
{
    if (s_px != NULL && s_px_slot == s_slot) {
        lv_image_set_src(s_img, &s_dsc);
        lv_obj_clear_flag(s_img, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_img, LV_OBJ_FLAG_HIDDEN);
        lv_image_set_src(s_img, NULL);
    }
}

/* Labels for what is held for s_slot (adapter lock held). */
static void road_show(void)
{
    const road_t *r = shown();
    updated_label_set(s_updated, r != NULL ? s_at[s_slot].when : 0, s_failed, NULL);
    char base[APP_CONFIG_OTA_URL_MAX + 8];
    app_config_road_url(g_cfg->ota_url, base, sizeof(base));
    if (base[0] == '\0') {
        lv_label_set_text(g_status_label, "Trafikk hentes gjennom oppdateringssiden:\n"
                                          "sett adressen under Vedlikehold p\xC3\xA5 oppsettsiden.");
    } else if (r == NULL) {
        lv_label_set_text(g_status_label, "Henter trafikk...");
    } else {
        lv_label_set_text(g_status_label, "");
    }
    picture_show();
    lv_obj_invalidate(s_canvas);
}

lv_obj_t *road_build(lv_obj_t *screen)
{
    s_root = screen_root_create(screen);
    s_scratch = heap_caps_malloc(sizeof(*s_scratch), MALLOC_CAP_SPIRAM);
    assert(s_scratch != NULL);
    int screens = 0;
    for (int i = 0; i < g_cfg->location_count; i++) {
        if (g_cfg->show[i] & APP_SHOW_ROAD) {
            screens += app_config_road_cams(g_cfg, i);
        }
    }

    for (int k = 0; k < screens && k < HELD_MAX; k++) {
        s_spare[k] = heap_caps_calloc(1, sizeof(road_t), MALLOC_CAP_SPIRAM);
        if (s_spare[k] == NULL) {
            ESP_LOGE(TAG, "No memory for traffic screen %d", k + 1);
        }
    }

    s_canvas = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_canvas);
    lv_obj_set_pos(s_canvas, 0, 0);
    lv_obj_set_size(s_canvas, LV_PCT(100), LV_PCT(100));
    lv_obj_clear_flag(s_canvas, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_canvas, road_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    s_img = lv_image_create(s_root);
    lv_obj_set_pos(s_img, RD_X, RD_TOP);
    lv_obj_set_size(s_img, RD_IMG_W, RD_IMG_H);
    lv_obj_clear_flag(s_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_img, LV_OBJ_FLAG_HIDDEN);

    s_title = lv_label_create(s_root);
    lv_obj_set_style_text_font(s_title, g_font_large, 0);
    lv_obj_set_pos(s_title, RD_X, 4);
    lv_obj_set_width(s_title, 500);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_MODE_DOTS);

    s_updated = lv_label_create(s_root);
    lv_obj_align(s_updated, LV_ALIGN_TOP_RIGHT, -RD_X, 4);
    lv_label_set_text(s_updated, "");
    return s_root;
}

void road_enter(int loc, int cam)
{
    s_slot = slot_of(loc, cam);
    s_failed = false;
    if (s_px_slot != s_slot) {
        s_px_failed = false; /* another screen's picture */
    }
    lv_label_set_text_fmt(s_title, "Trafikk ved %s", g_cfg->locations[loc].name);
    road_show();
}

void road_release(void)
{
    if (s_px == NULL || esp_lv_adapter_lock(-1) != ESP_OK) {
        return;
    }
    lv_image_set_src(s_img, NULL);
    lv_obj_add_flag(s_img, LV_OBJ_FLAG_HIDDEN);
    lv_image_cache_drop(&s_dsc);
    heap_caps_free(s_px);
    s_px = NULL;
    s_px_slot = -1;
    s_px_cam[0] = '\0';
    s_px_at.valid = false;
    esp_lv_adapter_unlock();
}

/* A JPEG of exactly RD_IMG_W x RD_IMG_H into px. */
static bool decode(const uint8_t *jpg, size_t len, uint16_t *px)
{
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t dec = NULL;
    if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK) {
        return false;
    }
    jpeg_dec_io_t io = { .inbuf = (uint8_t *)jpg, .inbuf_len = (int)len };
    jpeg_dec_header_info_t info = { 0 };
    int out_len = 0;
    bool ok = jpeg_dec_parse_header(dec, &io, &info) == JPEG_ERR_OK && info.width == RD_IMG_W &&
              info.height == RD_IMG_H && jpeg_dec_get_outbuf_len(dec, &out_len) == JPEG_ERR_OK &&
              out_len == RD_IMG_W * RD_IMG_H * 2;
    if (ok) {
        io.outbuf = (uint8_t *)px;
        ok = jpeg_dec_process(dec, &io) == JPEG_ERR_OK;
    } else {
        ESP_LOGW(TAG, "Picture not %dx%d (%dx%d, %d bytes out)", RD_IMG_W, RD_IMG_H, info.width, info.height, out_len);
    }
    jpeg_dec_close(dec);
    return ok;
}

/* What the screen shows for (lat, lon), from the veg/ service at `base`,
 * asked signed with the display's key (server/veg/veg.py). */
static esp_err_t fetch_sted(const char *base, double lat, double lon, int km, const char *cam, const char *routes,
                            road_t *out)
{
    char path[320];
    if (!road_sted_path(lat, lon, km, cam, routes, path, sizeof(path))) {
        return ESP_ERR_INVALID_SIZE;
    }
    http_buf_t b = { .max = ROAD_JSON_MAX };
    esp_err_t err = display_key_get(SIGNED_FOR_VEG, base, path, ROAD_TIMEOUT_MS, &b, TAG);
    if (err == ESP_OK && (b.buf == NULL || !road_parse(b.buf, out))) {
        ESP_LOGE(TAG, "Couldn't read the traffic reply");
        err = ESP_ERR_INVALID_RESPONSE;
    }
    http_buf_free(&b);
    return err;
}

/* Camera `cam`'s picture for screen `slot`. Decoded straight into the
 * pixels on show, under the lock (a few tens of ms): PSRAM is too short
 * for a second picture to decode into while the first stays. */
static bool fetch_picture(const char *base, int slot, const char *cam)
{
    char path[96];
    if (!road_image_path(cam, RD_IMG_W, RD_IMG_H, path, sizeof(path))) {
        return false;
    }
    http_buf_t b = { .max = ROAD_IMAGE_MAX };
    if (display_key_get(SIGNED_FOR_VEG, base, path, ROAD_TIMEOUT_MS, &b, TAG) != ESP_OK || b.len == 0) {
        http_buf_free(&b);
        return false;
    }
    uint8_t *jpg = (uint8_t *)b.buf;
    const size_t len = b.len;
    uint16_t *px = s_px; /* only this task changes s_px */
    if (px == NULL) {
        px = heap_caps_aligned_alloc(16, (size_t)RD_IMG_W * RD_IMG_H * 2, MALLOC_CAP_SPIRAM);
        if (px == NULL) {
            ESP_LOGE(TAG, "No memory for the picture");
            free(jpg);
            return false;
        }
    }
    if (esp_lv_adapter_lock(-1) != ESP_OK) {
        if (px != s_px) {
            heap_caps_free(px);
        }
        free(jpg);
        return false;
    }
    lv_image_set_src(s_img, NULL);
    lv_image_cache_drop(&s_dsc);
    const bool ok = decode(jpg, len, px);
    s_px = px;
    s_dsc = (lv_image_dsc_t){
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = RD_IMG_W, .h = RD_IMG_H,
                    .stride = RD_IMG_W * 2 },
        .data = (const uint8_t *)px,
        .data_size = RD_IMG_W * RD_IMG_H * 2,
    };
    /* A failed decode may have left half a picture: none shown then. */
    s_px_slot = ok ? slot : -1;
    snprintf(s_px_cam, sizeof(s_px_cam), "%s", ok ? cam : "");
    if (ok) {
        stamp_now(&s_px_at);
    }
    if (slot == s_slot) {
        picture_show();
        lv_obj_invalidate(s_canvas);
    }
    esp_lv_adapter_unlock();
    free(jpg);
    return ok;
}

/* Room for what screen `slot` says: its own, a spare one, or that of the
 * screen longest unused (not the one on show). False if there is none. */
static bool hold(int slot)
{
    static uint32_t count;
    if (esp_lv_adapter_lock(-1) != ESP_OK) {
        return false;
    }
    s_used[slot] = ++count;
    for (int k = 0; k < HELD_MAX && s_road[slot] == NULL; k++) {
        s_road[slot] = s_spare[k];
        s_spare[k] = NULL;
    }
    if (s_road[slot] == NULL) {
        int old = -1;
        for (int i = 0; i < SLOTS; i++) {
            if (s_road[i] != NULL && i != s_slot && (old < 0 || s_used[i] < s_used[old])) {
                old = i;
            }
        }
        if (old >= 0) {
            s_road[slot] = s_road[old];
            s_road[old] = NULL;
            s_at[old].valid = false;
        }
    }
    const bool ok = s_road[slot] != NULL;
    esp_lv_adapter_unlock();
    return ok;
}

/* What screen `slot` says, if due; false if that failed. */
static bool refresh_sted(const char *base, int slot)
{
    const int loc = slot / APP_CONFIG_ROAD_CAMS;
    if (stamp_fresh(&s_at[slot], RD_FETCH_MS)) {
        return true;
    }
    const double lat = atof(g_cfg->locations[loc].lat), lon = atof(g_cfg->locations[loc].lon);
    char cam[APP_CONFIG_ROAD_CAM_MAX];
    app_config_road_cam_id(g_cfg, loc, slot % APP_CONFIG_ROAD_CAMS, cam);
    const esp_err_t err = fetch_sted(base, lat, lon, g_cfg->road_km[loc], cam, g_cfg->road_routes[loc], s_scratch);
    if (err != ESP_OK) {
        diag_fail(DIAG_ROAD, err);
        return false;
    }
    diag_ok(DIAG_ROAD);
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        *s_road[slot] = *s_scratch;
        stamp_now(&s_at[slot]);
        esp_lv_adapter_unlock();
    }
    ESP_LOGI(TAG, "Traffic[%d]: camera %d %s, %d of %d messages", loc, slot % APP_CONFIG_ROAD_CAMS + 1,
             s_scratch->has_cam ? "found" : "none", s_scratch->count, s_scratch->total);
    return true;
}

/* The camera whose picture screen `slot` needs now, into cam (ROAD_ID_MAX): every
 * minute while on show, the camera's own pace. False if none. */
static bool picture_due(int slot, char *cam)
{
    const road_t *r = stamp_fresh(&s_at[slot], RD_KEEP_MS) ? s_road[slot] : NULL;
    if (r == NULL || !r->has_cam ||
        (s_px != NULL && s_px_slot == slot && strcmp(s_px_cam, r->cam_id) == 0 && stamp_fresh(&s_px_at, RD_IMAGE_MS))) {
        return false;
    }
    snprintf(cam, ROAD_ID_MAX, "%s", r->cam_id);
    return true;
}

void road_prefetch(int loc, int cam_no, bool picture)
{
    const int slot = slot_of(loc, cam_no);
    char base[APP_CONFIG_OTA_URL_MAX + 8], cam[ROAD_ID_MAX];
    app_config_road_url(g_cfg->ota_url, base, sizeof(base));
    if (base[0] != '\0' && hold(slot) && refresh_sted(base, slot) && picture && picture_due(slot, cam)) {
        fetch_picture(base, slot, cam);
    }
}

uint32_t road_poll(int loc, int cam_no, int for_view)
{
    const int slot = slot_of(loc, cam_no);
    if (!hold(slot)) {
        diag_fail(DIAG_ROAD, ESP_ERR_NO_MEM);
        if (lock_for_view(for_view)) {
            lv_label_set_text(g_status_label, "Ikke nok minne til trafikkskjermen.");
            esp_lv_adapter_unlock();
        }
        return RD_FETCH_MS;
    }
    char base[APP_CONFIG_OTA_URL_MAX + 8];
    app_config_road_url(g_cfg->ota_url, base, sizeof(base));
    if (base[0] == '\0') {
        if (lock_for_view(for_view)) {
            road_show();
            esp_lv_adapter_unlock();
        }
        return RD_FETCH_MS;
    }
    const bool failed = !refresh_sted(base, slot);
    char cam[ROAD_ID_MAX];
    if (g_view_index == for_view && picture_due(slot, cam)) {
        /* What the text says first: the camera may be slow. */
        if (!failed && lock_for_view(for_view)) {
            s_failed = false;
            road_show();
            esp_lv_adapter_unlock();
        }
        const bool got = fetch_picture(base, slot, cam);
        if (!got) {
            ESP_LOGW(TAG, "No picture from the camera");
        }
        s_px_failed = !got;
    }
    bool ok = false;
    if (lock_for_view(for_view)) {
        s_failed = failed && shown() != NULL;
        road_show();
        ok = shown() != NULL;
        if (!ok && failed) {
            lv_label_set_text(g_status_label, "Kunne ikke hente trafikk. Pr\xC3\xB8ver igjen...");
        }
        esp_lv_adapter_unlock();
    }
    return ok ? RD_IMAGE_MS : RD_RETRY_MS;
}
