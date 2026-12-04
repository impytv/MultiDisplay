/* The aurora screen ("Nordlys"): for one location, whether the next three
 * days give a chance of seeing the northern lights, from Yr's aurora
 * forecast (components/aurora_client.c) - per hour the aurora value, how
 * much of the sky is clouded, NOAA's Kp and whether it is dark.
 *
 * At the top, the next good window ("Gode sjanser i kveld kl. 21-01") or
 * why there is none (too light, cloud, little activity), and what it is
 * like now. Below, the next 48 hours: a green bar per hour as high as the
 * aurora value, bright where the hour is worth going out for
 * (aurora_good: dark, more than the lowest activity, the sky at most half
 * clouded), the dark hours shaded, a strip of cloud cover above and Kp
 * every three hours below.
 *
 * The forecast is fetched here, an hour apart (Yr follows NOAA's Kp
 * forecast a few times a day), so the screen works without the weather
 * screen too. */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "app.h"
#include "aurora_client.h"
#include "aurora_screen.h"
#include "diag.h"
#include "draw.h"
#include "nb_text.h"
#include "theme.h"
#include "waveshare_rgb_lcd_port.h"
#include "weather.h"

static const char *TAG = "nordlys";

#define AU_X         12
#define AU_TOP       56
#define AU_CHART_X0  80
#define AU_CHART_X1  (BOARD_LCD_H_RES - 14)
#define AU_HOURS     48
#define AU_FETCH_MS  (60 * 60 * 1000)
#define AU_KEEP_MS   (12 * 3600 * 1000) /* older than this isn't shown */
#define AU_POLL_MS   (5 * 60 * 1000)
#define AU_RETRY_MS  (10 * 60 * 1000)
#define AU_GREEN     0x2ECC71
#define AU_GREEN_DIM 0x1E7A47

static lv_obj_t *s_root, *s_canvas, *s_title, *s_updated, *s_head, *s_now;
static int s_loc = -1;
static aurora_t *s_au[APP_CONFIG_MAX_LOCATIONS];
static EXT_RAM_BSS_ATTR http_cache_t s_http[APP_CONFIG_MAX_LOCATIONS];
static fetch_stamp_t s_at[APP_CONFIG_MAX_LOCATIONS];
static int64_t s_tried_at[APP_CONFIG_MAX_LOCATIONS]; /* esp_timer us of the last try, 0 = none */
static aurora_t *s_scratch;
static bool s_failed;

static lv_color_t text_colour(void)
{
    return theme_color(0xDDE6EE, 0x1B2631);
}

static lv_color_t dim_colour(void)
{
    return theme_color(0x8AA0B4, 0x5D6D7E);
}

static const aurora_t *shown(void)
{
    return (s_loc >= 0 && s_au[s_loc] != NULL && s_au[s_loc]->valid && stamp_fresh(&s_at[s_loc], AU_KEEP_MS))
               ? s_au[s_loc]
               : NULL;
}

/* The hour of `a` that `t` falls in, -1 if none. */
static int hour_at(const aurora_t *a, time_t t)
{
    for (int i = 0; i < a->count; i++) {
        if (t >= a->hours[i].start && t < a->hours[i].end) {
            return i;
        }
    }
    return -1;
}

static void au_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    const aurora_t *a = shown();
    const time_t now = time(NULL);
    if (a == NULL || a->count == 0 || now <= PLAUSIBLE_EPOCH_S) {
        return;
    }
    const lv_color_t c_txt = text_colour(), c_dim = dim_colour();
    const lv_color_t c_bg = theme_color(0x141A20, 0xF7F7F7);
    const lv_color_t c_night = theme_color(0x1E2A36, 0xDCE3EA);
    const lv_color_t c_cloud = theme_color(0xB0BEC5, 0x78909C);
    const int lh = lv_font_get_line_height(g_font_body);
    const int top = AU_TOP + 2 * lh + 40;           /* the cloud strip */
    const int strip_h = 16;
    const int y0 = top + strip_h + 8, y1 = BOARD_LCD_V_RES - 2 * lh - 12; /* the bars */
    const int w = AU_CHART_X1 - AU_CHART_X0;
    /* From the hour now, else the first one not over (a gap in the
     * hours); none left, nothing. */
    int first = hour_at(a, now);
    for (int i = 0; first < 0 && i < a->count; i++) {
        if (a->hours[i].end > now) {
            first = i;
        }
    }
    if (first < 0) {
        return;
    }

    draw_text(layer, "Skyer", AU_X, top - 2, AU_CHART_X0 - AU_X - 4, LV_TEXT_ALIGN_LEFT, c_dim);
    draw_text(layer, "Kp", AU_X, y1 + 4, AU_CHART_X0 - AU_X - 4, LV_TEXT_ALIGN_LEFT, c_dim);
    for (int k = 0; k < AU_HOURS && first + k < a->count; k++) {
        const aurora_hour_t *h = &a->hours[first + k];
        const int x1 = AU_CHART_X0 + k * w / AU_HOURS, x2 = AU_CHART_X0 + (k + 1) * w / AU_HOURS - 1;
        if (h->dark) {
            draw_rect(layer, x1, y0, x2, y1, 0, c_night);
        }
        /* Cloud: from the background to grey by how much of the sky. */
        draw_rect(layer, x1, top, x2, top + strip_h, 0, lv_color_mix(c_cloud, c_bg, (uint8_t)(h->cloud * 255 / 100)));
        const float v = h->value < 0 ? 0 : h->value > 1 ? 1 : h->value;
        const int bh = (int)lroundf(v * (y1 - y0));
        if (bh > 0) {
            draw_rect(layer, x1 + 1, y1 - bh, x2 - 1, y1, 2,
                      lv_color_hex(aurora_good(h) ? AU_GREEN : AU_GREEN_DIM));
        }
        struct tm lt;
        const time_t ts = (time_t)h->start;
        localtime_r(&ts, &lt);
        char buf[16];
        if (lt.tm_hour % 3 == 0) {
            snprintf(buf, sizeof(buf), "%u", h->kp);
            draw_text(layer, buf, x1 - 10, y1 + 4, x2 - x1 + 20, LV_TEXT_ALIGN_CENTER,
                      h->kp >= 5 ? lv_color_hex(AU_GREEN) : c_dim);
        }
        if (lt.tm_hour % 6 == 0) {
            draw_line(layer, x1, y0, x1, y1, 1, lt.tm_hour == 0 ? c_dim : lv_color_mix(c_dim, c_bg, 80));
            if (lt.tm_hour == 0) {
                snprintf(buf, sizeof(buf), "%s", NB_WEEKDAY_SHORT[lt.tm_wday]);
            } else {
                snprintf(buf, sizeof(buf), "%02d", lt.tm_hour);
            }
            draw_text(layer, buf, x1 - 30, y1 + 4 + lh, 60, LV_TEXT_ALIGN_CENTER, lt.tm_hour == 0 ? c_txt : c_dim);
        }
    }
    draw_line(layer, AU_CHART_X0, y1, AU_CHART_X1, y1, 1, c_dim);
}

static void au_show(void)
{
    const aurora_t *a = shown();
    const time_t now = time(NULL);
    updated_label_set(s_updated, a != NULL ? s_at[s_loc].when : 0, s_failed, NULL);
    if (a == NULL || now <= PLAUSIBLE_EPOCH_S) {
        lv_label_set_text(s_head, "");
        lv_label_set_text(s_now, "");
        lv_label_set_text(g_status_label, "Henter nordlysvarsel...");
        lv_obj_invalidate(s_canvas);
        return;
    }
    lv_label_set_text(g_status_label, "");
    char head[96];
    bool good_now;
    aurora_headline(a, now, head, sizeof(head), &good_now);
    lv_label_set_text(s_head, head);
    const bool good = strncmp(head, "Gode", 4) == 0;
    lv_obj_set_style_text_color(s_head, good ? lv_color_hex(AU_GREEN) : text_colour(), 0);
    const int i = hour_at(a, now);
    if (i >= 0) {
        const aurora_hour_t *h = &a->hours[i];
        lv_label_set_text_fmt(s_now, "N\xC3\xA5: Kp %u \xC2\xB7 %u %% skydekke \xC2\xB7 %s", h->kp, h->cloud,
                              h->dark ? "m\xC3\xB8rkt" : "lyst");
    } else {
        lv_label_set_text(s_now, "");
    }
    lv_obj_invalidate(s_canvas);
}

lv_obj_t *aurora_screen_build(lv_obj_t *screen)
{
    s_root = screen_root_create(screen);
    s_scratch = heap_caps_malloc(sizeof(*s_scratch), MALLOC_CAP_SPIRAM);
    assert(s_scratch != NULL);
    for (int i = 0; i < g_cfg->location_count; i++) {
        if (g_cfg->show[i] & APP_SHOW_AURORA) {
            s_au[i] = heap_caps_calloc(1, sizeof(aurora_t), MALLOC_CAP_SPIRAM);
            if (s_au[i] == NULL) {
                ESP_LOGE(TAG, "No memory for location %d's aurora", i);
            }
        }
    }
    s_canvas = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_canvas);
    lv_obj_set_pos(s_canvas, 0, 0);
    lv_obj_set_size(s_canvas, LV_PCT(100), LV_PCT(100));
    lv_obj_clear_flag(s_canvas, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_canvas, au_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    s_title = lv_label_create(s_root);
    lv_obj_set_style_text_font(s_title, g_font_large, 0);
    lv_obj_set_pos(s_title, AU_X, 4);
    lv_obj_set_width(s_title, 500);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_MODE_DOTS);

    s_updated = lv_label_create(s_root);
    lv_obj_align(s_updated, LV_ALIGN_TOP_RIGHT, -AU_X, 4);
    lv_label_set_text(s_updated, "");

    s_head = lv_label_create(s_root);
    lv_obj_set_style_text_font(s_head, g_font_large, 0);
    lv_obj_set_pos(s_head, AU_X, AU_TOP);
    lv_obj_set_width(s_head, BOARD_LCD_H_RES - 2 * AU_X);
    lv_label_set_long_mode(s_head, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_head, "");

    s_now = lv_label_create(s_root);
    lv_obj_set_style_text_color(s_now, dim_colour(), 0);
    lv_obj_set_pos(s_now, AU_X, AU_TOP + lv_font_get_line_height(g_font_large) + 6);
    lv_label_set_text(s_now, "");
    return s_root;
}

void aurora_screen_enter(int loc)
{
    s_loc = loc;
    s_failed = false;
    lv_label_set_text_fmt(s_title, "Nordlys ved %s", g_cfg->locations[loc].name);
    au_show();
}

uint32_t aurora_screen_poll(int loc, int for_view)
{
    if (s_au[loc] == NULL) {
        diag_fail(DIAG_AURORA, ESP_ERR_NO_MEM);
        if (lock_for_view(for_view)) {
            lv_label_set_text(g_status_label, "Ikke nok minne til nordlysskjermen.");
            esp_lv_adapter_unlock();
        }
        return AU_POLL_MS;
    }
    bool failed = false;
    /* Fetched by the weather screen within the hour: that one, not again. */
    time_t got_at;
    if (!stamp_fresh(&s_at[loc], AU_FETCH_MS) && weather_aurora(loc, s_scratch, &got_at)) {
        if (esp_lv_adapter_lock(-1) == ESP_OK) {
            *s_au[loc] = *s_scratch;
            stamp_now(&s_at[loc]);
            /* As old as the weather screen's fetch, not the copy: its time
             * shown, and fetched again an hour after it. */
            const time_t now = time(NULL);
            if (got_at > PLAUSIBLE_EPOCH_S && now >= got_at) {
                const uint32_t age_ms = (uint32_t)(now - got_at) * 1000u;
                s_at[loc].tick -= age_ms;
                s_at[loc].when = got_at;
            }
            esp_lv_adapter_unlock();
        }
    }
    const int64_t now_us = esp_timer_get_time();
    const bool retry_due = s_tried_at[loc] == 0 || now_us - s_tried_at[loc] >= (int64_t)AU_RETRY_MS * 1000;
    if (!stamp_fresh(&s_at[loc], AU_FETCH_MS) && retry_due) {
        s_tried_at[loc] = now_us;
        const double lat = atof(g_cfg->locations[loc].lat), lon = atof(g_cfg->locations[loc].lon);
        const esp_err_t err = aurora_client_fetch(lat, lon, s_scratch, &s_http[loc]);
        if (err == ESP_OK || err == HTTP_NOT_MODIFIED) {
            diag_ok(DIAG_AURORA);
            if (esp_lv_adapter_lock(-1) == ESP_OK) {
                if (err == ESP_OK) {
                    *s_au[loc] = *s_scratch;
                }
                stamp_now(&s_at[loc]);
                esp_lv_adapter_unlock();
            }
            ESP_LOGI(TAG, "Aurora[%d] %s: %s, %d hours", loc, g_cfg->locations[loc].name,
                     err == ESP_OK ? "new" : "unchanged", s_au[loc]->count);
        } else {
            diag_fail(DIAG_AURORA, err);
            failed = true;
        }
    }
    bool ok = false;
    if (lock_for_view(for_view)) {
        s_failed = failed && shown() != NULL;
        au_show();
        ok = shown() != NULL;
        if (!ok && failed) {
            lv_label_set_text(g_status_label, "Kunne ikke hente nordlysvarselet. Pr\xC3\xB8ver igjen...");
        }
        esp_lv_adapter_unlock();
    }
    return ok ? AU_POLL_MS : AU_RETRY_MS / 10;
}
