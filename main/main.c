/* Start-up, the cycle of screens (taps and the automatic rotation), and the
 * weather task that does all the fetching for whichever screen is shown.
 * The screens themselves are in weather.c (a location's forecast and the
 * overview), week.c, radar.c (aircraft, ships and rain), departures.c,
 * air.c, tide.c and calendar.c. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_mmap_assets.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mmap_generate_fonts.h"
#include "nvs_flash.h"
#include "adsb_client.h"
#include "ais_client.h"
#include "app.h"
#include "alarm.h"
#include "aurora_screen.h"
#include "departures.h"
#include "display_key.h"
#include "air.h"
#include "calendar.h"
#include "month.h"
#include "clockscreen.h"
#include "spotify.h"
#include "sonos.h"
#include "sonos_events.h"
#include "spotify_client.h"
#include "chip_temp.h"
#include "iss.h"
#include "pic_util.h"
#include "pictures.h"
#include "sd_card.h"
#include "satellite.h"
#include "tide.h"
#include "road.h"
#include "week.h"
#include "entur_client.h"
#include "radar.h"
#include "rain_client.h"
#include "report.h"
#include "share.h"
#include "screenshot.h"
#include "watchdog.h"
#include "updater.h"
#include "diag.h"
#include "events.h"
#include "clock.h"
#include "waveshare_rgb_lcd_port.h"
#include "weather.h"
#include "form_util.h"
#include "http_util.h"
#include "web_auth.h"
#include "wifi_provision.h"
#include "yr_client.h"
#include "restart.h"
#include "theme.h"
#include "cJSON.h"
#include "nb_text.h"

static const char *TAG = "main";

#define YR_TASK_STACK_SIZE 9216 /* 3.5 KB left at worst in 1.46; 1.47 signs veg/ asks here (~3.5 KB) */

/* Restart once a day, at this local hour, purely as memory-pressure
 * housekeeping (a fresh boot resets any accumulated heap fragmentation).
 * Needs the wall clock to actually be synced (see the SNTP setup below) -
 * without it "now" would read as the 1970 epoch, so scheduling is skipped
 * until a sync has happened. The current screen survives the restart (see
 * app_config_save_last_view). */
#define NIGHTLY_REBOOT_HOUR 2

/* Night dimming: the backlight itself can't be dimmed (see s_tap_layer), so
 * a translucent black layer over the whole screen stands in for it during
 * the local hours set on the setup page (g_cfg->dim_*). LV_OPA_70 cuts the
 * effective brightness a lot while keeping high-contrast text/lines legible
 * in a dark room. */
#define NIGHT_DIM_OPA         LV_OPA_70

/* With the screen switched off at night instead (g_cfg->night_off), a touch
 * (or a screen change from the web) lights it for g_cfg->night_wake_min. */

/* While it is off, the screen on show is polled at most this often (the
 * aircraft screen would otherwise ask every 5 s all night); lighting it
 * polls at once. */
#define DARK_POLL_MS          (5 * 60 * 1000)
/* Below this much free PSRAM, kept images that can be fetched again are
 * given back (see the weather task's loop): a forecast needs ~260 KB to
 * parse, and the memory watchdog restarts below 300 KB. */
#define TRIM_PSRAM (512 * 1024)

/* Warn on screen if the clock still isn't set this long after boot. */
#define CLOCK_WARN_US         (10 * 60 * 1000000LL)

/* How long the weather task lets a screen just switched to draw before it
 * starts fetching for it: drawing a full screen and a TLS fetch at once took
 * internal DRAM down to a few KB, where WiFi's own buffers start failing. */
#define VIEW_SETTLE_MS      500

/* A screen chosen by tap is remembered for the next boot once it has been
 * on show this long - not on every tap, each of which would write flash. */
#define LAST_VIEW_SAVE_MS   10000

app_config_t *g_cfg;
const lv_font_t *g_font_body;
const lv_font_t *g_font_large;
lv_obj_t *g_status_label;

/* The screens a tap cycles through, in order (see build_stops): the overview
 * table, the calendar and the satellite image of Europe if shown, then for
 * each location whichever of its weather, week, aircraft, ships, rain,
 * departures, air, tide, satellite and traffic screens are enabled, in that order. */
typedef struct {
    uint8_t kind; /* stop_kind_t */
    uint8_t loc;  /* location index; unused for the overview */
    uint8_t cam;  /* a traffic screen's camera, from 0 */
} view_stop_t;
/* The screens one for the display (overview, calendar, month, clock,
 * Spotify, Sonos, Europe, ISS, pictures), and the most a location can have
 * (build_stops' order[]), with a traffic screen for each camera. */
#define STOPS_GLOBAL  10
#define STOPS_PER_LOC 11
static view_stop_t s_stops[STOPS_GLOBAL + (STOPS_PER_LOC + APP_CONFIG_ROAD_CAMS - 1) * APP_CONFIG_MAX_LOCATIONS];
static int s_stop_count;
static bool s_any_radar;      /* some location shows aircraft, ships or rain (they share the radar screen) */
static bool s_any_departures; /* some location shows a departure board */
static bool s_any_air;        /* some location shows the air screen */
static bool s_any_week;       /* some location shows the week screen */
static bool s_any_tide;       /* some location shows the tide screen */
static bool s_any_sat;        /* some location shows a satellite close-up */
static bool s_any_road;       /* some location shows the traffic screen */
static bool s_any_aurora;     /* some location shows the aurora screen */

/* Index into s_stops of the screen on show. Switched by a tap or the
 * automatic rotation (view_enter); the weather task watches it and fetches.
 * s_view_auto says the rotation made the last switch. */
volatile int g_view_index;
static volatile bool s_view_auto;

/* Automatic rotation (see auto_rotate_timer_cb): when the screen was last
 * touched, and whether the rotation has moved it since. */
static uint32_t s_last_touch_ms;
static bool s_auto_running;
static uint32_t s_auto_switch_ms;
static TaskHandle_t s_yr_task;
static int s_saved_view; /* the screen the last boot was left on */

/* One full-screen container per kind of screen; only one is visible. */
static lv_obj_t *s_detail_root;   /* a location's weather */
static lv_obj_t *s_overview_root; /* all locations' weather */
static lv_obj_t *s_radar_root;    /* aircraft, ships or rain; only if some location has one */
static lv_obj_t *s_dep_root;      /* departures; only if some location has them */
static lv_obj_t *s_air_root;      /* air quality and pollen; likewise */
static lv_obj_t *s_week_root;     /* the week ahead; likewise */
static lv_obj_t *s_tide_root;     /* tides; likewise */
static lv_obj_t *s_road_root;     /* traffic; likewise */
static lv_obj_t *s_cal_root;      /* the calendar; only if shown */
static lv_obj_t *s_month_root;    /* the month calendar; only if shown */
static lv_obj_t *s_clock_root;    /* the clock screen; only if shown */
static lv_obj_t *s_spotify_root;  /* the Spotify screen; only if shown */
static lv_obj_t *s_sonos_root;    /* the Sonos screen; only if shown */
static lv_obj_t *s_sat_root;      /* the satellite image; only if Europe or a close-up is shown */
static lv_obj_t *s_iss_root;      /* the ISS screen; only if shown */
static lv_obj_t *s_pic_root;      /* the picture screen; likewise */
static lv_obj_t *s_alarm_root;    /* the alarm screen; likewise */
static lv_obj_t *s_aurora_root;   /* the aurora screen; only if some location has one */
static lv_obj_t *s_tap_layer;     /* full-screen tap catcher; also the night-dim overlay */
static volatile bool s_night_dim; /* inside the night window (see nightly_housekeeping) */
static volatile bool s_backlight_on = true; /* written in the LVGL task, read by the weather task too */
static bool s_off_by_hand;        /* switched off from the screen menu: stays off till a touch */
static lv_obj_t *s_offline_label; /* "Ingen WiFi" / "Ingen internett" in a corner */
static void night_timer_cb(lv_timer_t *t);
static void nightly_housekeeping(void);
static bool s_firmware_kept; /* see keep_firmware */

/* Crashes in quick succession, counted over the restarts (RTC memory): the
 * screen last chosen comes back after each, so one that crashes the display
 * would do so for ever. After CRASH_LOOP of them, each within CRASH_QUICK_S
 * of its start, it starts on the first screen, with the rotation off till
 * a touch, and says so. */
#define CRASH_LOOP    3
#define CRASH_QUICK_S (10 * 60)
#define CRASH_MAGIC   0x4B524153u
RTC_NOINIT_ATTR static uint32_t s_crash_magic, s_crash_count;
static volatile bool s_safe_start;

/* At start: whether this is such a loop. */
static bool crash_loop(void)
{
    const esp_reset_reason_t why = esp_reset_reason();
    const bool crashed = why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT ||
                         why == ESP_RST_WDT || wd_caused_boot();
    if (s_crash_magic != CRASH_MAGIC || !crashed) {
        s_crash_magic = CRASH_MAGIC;
        s_crash_count = 0;
    }
    s_crash_count += crashed ? 1 : 0;
    return s_crash_count >= CRASH_LOOP;
}

/* Light the screen (or not), and on lighting have the weather task poll at
 * once rather than at the end of its slow wait (DARK_POLL_MS). LVGL
 * context. */
static void nav_close(void);
static void backlight(bool on)
{
    if (!on) {
        nav_close(); /* the screen menu doesn't wait in the dark */
    }
    if (on) {
        s_off_by_hand = false;
    }
    if (on != s_backlight_on && waveshare_rgb_lcd_backlight_set(on) == ESP_OK) {
        s_backlight_on = on;
        if (on && s_yr_task != NULL) {
            xTaskNotifyGive(s_yr_task);
        }
    }
}

bool lock_for_view(int for_view)
{
    if (esp_lv_adapter_lock(-1) != ESP_OK) {
        return false;
    }
    if (g_view_index != for_view) {
        esp_lv_adapter_unlock();
        return false;
    }
    return true;
}

lv_obj_t *screen_root_create(lv_obj_t *screen)
{
    lv_obj_t *root = lv_obj_create(screen);
    lv_obj_remove_style_all(root);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(root, LV_OBJ_FLAG_HIDDEN);
    theme_decorate(root);
    return root;
}

const lv_font_t *load_font(uint8_t px, bool bold)
{
    esp_lv_adapter_ft_font_handle_t handle = NULL;
    const esp_lv_adapter_ft_font_config_t cfg = ESP_LV_ADAPTER_FT_FONT_FILE_CONFIG(
        bold ? "F:MontserratBold.ttf" : "F:MontserratMedium.ttf", px, ESP_LV_ADAPTER_FT_FONT_STYLE_NORMAL);
    ESP_ERROR_CHECK(esp_lv_adapter_ft_font_init(&cfg, &handle));
    const lv_font_t *font = esp_lv_adapter_ft_font_get(handle);
    assert(font != NULL);
    return font;
}

#define BIG_CLOCK_PX 48

void big_clock_create(big_clock_t *c, lv_obj_t *root, int margin)
{
    /* A font of its own, big enough to read across a room; loaded once for
     * every screen that has the clock. */
    static const lv_font_t *font;
    if (font == NULL) {
        font = load_font(BIG_CLOCK_PX, true);
    }
    /* Each digit gets a cell as wide as the widest digit, each colon one as
     * wide as a colon; the characters are centred in their cells. */
    int digit_w = 0;
    for (uint32_t ch = '0'; ch <= '9'; ch++) {
        int w = lv_font_get_glyph_width(font, ch, 0);
        digit_w = w > digit_w ? w : digit_w;
    }
    const int colon_w = lv_font_get_glyph_width(font, ':', 0) + 4;
    c->obj = lv_obj_create(root);
    lv_obj_remove_style_all(c->obj);
    lv_obj_clear_flag(c->obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_font(c->obj, font, 0);
    lv_obj_set_style_text_align(c->obj, LV_TEXT_ALIGN_CENTER, 0);
    int x = 0;
    for (int i = 0; i < BIG_CLOCK_CHARS; i++) {
        const int w = (i == 2 || i == 5) ? colon_w : digit_w;
        c->ch[i] = lv_label_create(c->obj);
        lv_obj_set_pos(c->ch[i], x, 0);
        lv_obj_set_width(c->ch[i], w);
        lv_label_set_text(c->ch[i], (i == 2 || i == 5) ? ":" : "-");
        x += w;
    }
    lv_obj_set_size(c->obj, x, lv_font_get_line_height(font));
    lv_obj_align(c->obj, LV_ALIGN_TOP_RIGHT, -margin, 0);
}

void big_clock_set(big_clock_t *c, time_t now)
{
    char txt[BIG_CLOCK_CHARS + 1] = "--:--:--";
    if (now > PLAUSIBLE_EPOCH_S) {
        struct tm lt;
        localtime_r(&now, &lt);
        snprintf(txt, sizeof(txt), "%02u:%02u:%02u", (unsigned)lt.tm_hour % 100u, (unsigned)lt.tm_min % 100u,
                 (unsigned)lt.tm_sec % 100u);
    }
    for (int i = 0; i < BIG_CLOCK_CHARS; i++) {
        if (lv_label_get_text(c->ch[i])[0] != txt[i]) {
            char ch[2] = { txt[i], '\0' };
            lv_label_set_text(c->ch[i], ch);
        }
    }
}

static void init_fonts(void)
{
    /* Mount the "fonts" SPIFFS partition (built by spiffs_create_partition_assets
     * in main/CMakeLists.txt) as the "F:" drive: LVGL's FreeType binding opens
     * the .ttf by path, and the MET weather icons are loaded the same way
     * (F:<symbol_code>.png, decoded by esp_lv_decoder).
     *
     * Read through esp_partition_read, not memory-mapped: with the app
     * running from PSRAM (SPIRAM_XIP_FROM_PSRAM) the other core keeps going
     * during a flash write - an NVS save, a firmware update - and a glyph
     * read from mapped flash then got garbage, FreeType failed, and LVGL
     * asserted. Partition reads wait for the write instead. */
    const mmap_assets_config_t mmap_cfg = {
        .partition_label = "fonts",
        .max_files = MMAP_FONTS_FILES,
        .checksum = MMAP_FONTS_CHECKSUM,
        .flags = { .mmap_enable = 0 },
    };
    mmap_assets_handle_t mmap_handle = NULL;
    ESP_ERROR_CHECK(mmap_assets_new(&mmap_cfg, &mmap_handle));

    size_t file_count = mmap_assets_get_stored_files(mmap_handle);
    assert(file_count > 0);

    const fs_cfg_t fs_cfg = {
        .fs_letter = 'F',
        .fs_nums = (int)file_count,
        .fs_assets = mmap_handle,
    };
    esp_lv_fs_handle_t fs_handle = NULL;
    ESP_ERROR_CHECK(esp_lv_adapter_fs_mount(&fs_cfg, &fs_handle));

    /* Sizes and weights from the setup page (g_cfg->title_* / text_*). Bold
     * is a font file of its own: LVGL's FreeType binding renders bitmaps, and
     * only its outline mode honours the BOLD style flag. */
    g_font_body = load_font(g_cfg->text_px, g_cfg->text_bold);
    g_font_large = load_font(g_cfg->title_px, g_cfg->title_bold);
}

/* Lay out the cycle of screens from the configuration. */
static void build_stops(void)
{
    s_stop_count = 0;
    if (g_cfg->ov_show) {
        s_stops[s_stop_count++] = (view_stop_t){ .kind = STOP_OVERVIEW };
    }
    if (g_cfg->cal_show) {
        s_stops[s_stop_count++] = (view_stop_t){ .kind = STOP_CALENDAR };
    }
    if (g_cfg->mon_show) {
        s_stops[s_stop_count++] = (view_stop_t){ .kind = STOP_MONTH };
    }
    if (g_cfg->clk_show) {
        s_stops[s_stop_count++] = (view_stop_t){ .kind = STOP_CLOCK };
    }
    if (g_cfg->sp_show) {
        s_stops[s_stop_count++] = (view_stop_t){ .kind = STOP_SPOTIFY };
    }
    if (g_cfg->so_show) {
        s_stops[s_stop_count++] = (view_stop_t){ .kind = STOP_SONOS };
    }
    if (g_cfg->sat_show) {
        s_stops[s_stop_count++] = (view_stop_t){ .kind = STOP_SAT_EUROPE };
    }
    if (g_cfg->iss_show) {
        s_stops[s_stop_count++] = (view_stop_t){ .kind = STOP_ISS };
    }
    if (g_cfg->pic_show) {
        s_stops[s_stop_count++] = (view_stop_t){ .kind = STOP_PICTURES };
    }
    if (g_cfg->al_show) {
        s_stops[s_stop_count++] = (view_stop_t){ .kind = STOP_ALARM };
    }
    static const struct {
        uint16_t show;
        uint8_t kind;
    } order[] = {
        { APP_SHOW_WEATHER, STOP_WEATHER }, { APP_SHOW_WEEK, STOP_WEEK }, { APP_SHOW_RADAR, STOP_RADAR }, { APP_SHOW_SHIPS, STOP_SHIPS },
        { APP_SHOW_RAIN, STOP_RAIN }, { APP_SHOW_DEPARTURES, STOP_DEPARTURES }, { APP_SHOW_AIR, STOP_AIR },
        { APP_SHOW_TIDE, STOP_TIDE }, { APP_SHOW_SAT, STOP_SAT }, { APP_SHOW_ROAD, STOP_ROAD },
        { APP_SHOW_AURORA, STOP_AURORA },
    };
    _Static_assert(sizeof(order) / sizeof(order[0]) == STOPS_PER_LOC, "s_stops sized for every screen");
    for (int i = 0; i < g_cfg->location_count; i++) {
        for (size_t k = 0; k < sizeof(order) / sizeof(order[0]); k++) {
            const int screens = !(g_cfg->show[i] & order[k].show) ? 0
                              : order[k].kind == STOP_ROAD ? app_config_road_cams(g_cfg, i) : 1;
            for (int c = 0; c < screens; c++) {
                s_stops[s_stop_count++] = (view_stop_t){ order[k].kind, (uint8_t)i, (uint8_t)c };
            }
        }
        if (g_cfg->show[i] & (APP_SHOW_RADAR | APP_SHOW_SHIPS | APP_SHOW_RAIN)) {
            s_any_radar = true;
        }
        if (g_cfg->show[i] & APP_SHOW_DEPARTURES) {
            s_any_departures = true;
        }
        if (g_cfg->show[i] & APP_SHOW_AIR) {
            s_any_air = true;
        }
        if (g_cfg->show[i] & APP_SHOW_WEEK) {
            s_any_week = true;
        }
        if (g_cfg->show[i] & APP_SHOW_TIDE) {
            s_any_tide = true;
        }
        if (g_cfg->show[i] & APP_SHOW_SAT) {
            s_any_sat = true;
        }
        if (g_cfg->show[i] & APP_SHOW_ROAD) {
            s_any_road = true;
        }
        if (g_cfg->show[i] & APP_SHOW_AURORA) {
            s_any_aurora = true;
        }
    }
    assert(s_stop_count <= (int)(sizeof(s_stops) / sizeof(s_stops[0])));
    /* Every location shows at least one screen; just in case, never none. */
    if (s_stop_count == 0) {
        s_stops[s_stop_count++] = (view_stop_t){ .kind = STOP_OVERVIEW };
    }
}

/* Show the container for screens of `kind`, hiding the others. The status
 * label and tap layer sit above all of them and are left alone. */
static void show_view(stop_kind_t kind)
{
    lv_obj_t *const roots[] = { s_overview_root, s_detail_root, s_radar_root, s_dep_root, s_air_root, s_week_root,
                                s_tide_root, s_cal_root, s_month_root, s_clock_root, s_spotify_root, s_sonos_root, s_sat_root,
                                s_iss_root, s_pic_root, s_road_root, s_alarm_root, s_aurora_root };
    lv_obj_t *shown = (kind == STOP_OVERVIEW) ? s_overview_root
                    : (kind == STOP_WEATHER) ? s_detail_root
                    : (kind == STOP_DEPARTURES) ? s_dep_root
                    : (kind == STOP_AIR) ? s_air_root
                    : (kind == STOP_WEEK) ? s_week_root
                    : (kind == STOP_TIDE) ? s_tide_root
                    : (kind == STOP_ROAD) ? s_road_root
                    : (kind == STOP_CALENDAR) ? s_cal_root
                    : (kind == STOP_MONTH) ? s_month_root
                    : (kind == STOP_CLOCK) ? s_clock_root
                    : (kind == STOP_SPOTIFY) ? s_spotify_root
                    : (kind == STOP_SONOS) ? s_sonos_root
                    : (kind == STOP_ISS) ? s_iss_root
                    : (kind == STOP_PICTURES) ? s_pic_root
                    : (kind == STOP_ALARM) ? s_alarm_root
                    : (kind == STOP_AURORA) ? s_aurora_root
                    : (kind == STOP_SAT_EUROPE || kind == STOP_SAT) ? s_sat_root : s_radar_root;
    for (size_t k = 0; k < sizeof(roots) / sizeof(roots[0]); k++) {
        if (roots[k] == NULL) {
            continue;
        }
        if (roots[k] == shown) {
            lv_obj_clear_flag(roots[k], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(roots[k], LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* The status text sits above whichever screen is shown. On the radar it
     * takes the radar's text colour, and is moved over the table half so it
     * doesn't sit on the plot. */
    if (kind == STOP_RADAR || kind == STOP_SHIPS || kind == STOP_RAIN) {
        lv_obj_set_style_text_color(g_status_label, lv_color_hex(radar_status_colour()), 0);
        lv_obj_align(g_status_label, LV_ALIGN_CENTER, 212, 0); /* over the table half */
    } else if ((kind == STOP_SPOTIFY && g_cfg->sp_dark) || (kind == STOP_SONOS && g_cfg->so_dark) ||
               kind == STOP_PICTURES) {
        lv_obj_set_style_text_color(g_status_label, lv_palette_lighten(LV_PALETTE_GREY, 5), 0);
        lv_obj_align(g_status_label, LV_ALIGN_CENTER, 0, 0);
    } else {
        lv_obj_remove_local_style_prop(g_status_label, LV_STYLE_TEXT_COLOR, 0);
        lv_obj_align(g_status_label, LV_ALIGN_CENTER, 0, 0);
    }
}

/* Switch to screen `idx` of s_stops (adapter lock held), showing whatever
 * is cached for it straight away, or a "Henter..." note until the weather
 * task's fetch lands. Called from a tap, the rotation, and the start. */
static void view_enter(int idx)
{
    const view_stop_t *stop = &s_stops[idx];
    show_view((stop_kind_t)stop->kind);
    switch ((stop_kind_t)stop->kind) {
    case STOP_OVERVIEW:
        overview_enter();
        break;
    case STOP_WEATHER:
        weather_enter(stop->loc);
        break;
    case STOP_RADAR:
    case STOP_SHIPS:
    case STOP_RAIN:
        radar_enter(stop->kind, stop->loc);
        break;
    case STOP_DEPARTURES:
        departures_enter(stop->loc);
        break;
    case STOP_AIR:
        air_enter(stop->loc);
        break;
    case STOP_WEEK:
        week_enter(stop->loc);
        break;
    case STOP_TIDE:
        tide_enter(stop->loc);
        break;
    case STOP_ROAD:
        road_enter(stop->loc, stop->cam);
        break;
    case STOP_AURORA:
        aurora_screen_enter(stop->loc);
        break;
    case STOP_CALENDAR:
        calendar_enter();
        break;
    case STOP_MONTH:
        month_enter();
        break;
    case STOP_CLOCK:
        clockscreen_enter();
        break;
    case STOP_SPOTIFY:
        spotify_enter();
        break;
    case STOP_SONOS:
        sonos_enter();
        break;
    case STOP_SAT_EUROPE:
        satellite_enter(-1);
        break;
    case STOP_SAT:
        satellite_enter(stop->loc);
        break;
    case STOP_ISS:
        iss_enter();
        break;
    case STOP_PICTURES:
        pictures_enter();
        break;
    case STOP_ALARM:
        alarm_enter();
        break;
    }
}

void app_wake_poll(void)
{
    if (s_yr_task != NULL) {
        xTaskNotifyGive(s_yr_task);
    }
}

/* Switch to stop `next` and wake the weather task to fetch for it. LVGL
 * context (adapter lock held). */
static void view_switch(int next, bool automatic)
{
    s_view_auto = automatic;
    g_view_index = next;
    view_enter(next);
    ESP_LOGI(TAG, "%s: view %d/%d", automatic ? "Auto" : "Tap", next, s_stop_count);
    if (s_yr_task != NULL) {
        xTaskNotifyGive(s_yr_task);
    }
}

/* Tap the right half of the screen (at x, of a screen w wide): next stop
 * (overview -> location 1 -> location 2 -> ... -> overview); the left half:
 * previous stop. LVGL context. */
static void screen_tap(int x, int w)
{
    /* Ignore a second press within 500 ms - covers finger bounce and keeps a
     * quick double-tap from skipping two stops by accident. */
    static uint32_t last_tap_ms;
    uint32_t now_ms = lv_tick_get();
    if (now_ms - last_tap_ms < 500) {
        return;
    }
    last_tap_ms = now_ms;
    bool left = x < w / 2;
    view_switch((g_view_index + (left ? s_stop_count - 1 : 1)) % s_stop_count, false);
}

/* The screen menu (g_cfg->swipe_nav): a swipe up from the bottom edge shows
 * a button for every screen, grouped by location as on the navigation page.
 * A button switches to its screen; a tap beside them, a swipe down or
 * NAV_CLOSE_MS untouched closes it. "Slå av skjermen" switches the screen
 * off until the next touch (which only lights it), as at night; nothing is
 * fetched meanwhile. Built when opened, deleted when closed. */
#define NAV_EDGE_PX  40 /* a swipe starts this close to the bottom */
#define NAV_SWIPE_PX 80 /* and goes this far up (or, to close, down) */
#define NAV_CLOSE_MS 30000
#define NAV_NAME_W   170
#define NAV_QR_W     120 /* the QR code's white square; 4 px a module, 25 a side with an address's link */
static lv_obj_t *s_nav;
static lv_timer_t *s_nav_timer;
static lv_point_t s_nav_press;   /* where the last press on the menu began */
static bool s_edge_press;        /* a press from the bottom edge: a tap or a swipe, not yet known */
static lv_point_t s_edge_start;

/* A traffic screen's number among its location's, from 1; 0 if there is but
 * one, or for another kind of screen. */
static int stop_number(const view_stop_t *st)
{
    return st->kind == STOP_ROAD && app_config_road_cams(g_cfg, st->loc) > 1 ? st->cam + 1 : 0;
}

static const char *const STOP_TITLES[] = {
    [STOP_OVERVIEW] = "Oversikt", [STOP_WEATHER] = "V\xC3\xA6r", [STOP_RADAR] = "Fly", [STOP_SHIPS] = "Skip",
    [STOP_RAIN] = "Nedb\xC3\xB8r", [STOP_DEPARTURES] = "Avganger", [STOP_AIR] = "Luft", [STOP_WEEK] = "Uke",
    [STOP_TIDE] = "Tidevann", [STOP_CALENDAR] = "Kalender", [STOP_SAT_EUROPE] = "Europa",
    [STOP_SAT] = "Satellitt", [STOP_MONTH] = "M\xC3\xA5ned", [STOP_CLOCK] = "Klokke",
    [STOP_SPOTIFY] = "Spotify", [STOP_SONOS] = "Sonos", [STOP_ISS] = "ISS",
    [STOP_PICTURES] = "Bilder", [STOP_ROAD] = "Trafikk", [STOP_ALARM] = "Alarmer",
    [STOP_AURORA] = "Nordlys",
};

static void nav_close(void)
{
    if (s_nav == NULL) {
        return;
    }
    lv_obj_delete_async(s_nav); /* may be inside one of its own events */
    s_nav = NULL;
    lv_timer_delete(s_nav_timer);
    s_nav_timer = NULL;
}

static void nav_timer_cb(lv_timer_t *t)
{
    (void)t;
    nav_close();
}

/* Presses on the menu and on its buttons. */
static void nav_event_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_RELEASED) {
        return;
    }
    lv_point_t p = { 0, 0 };
    lv_indev_t *indev = lv_indev_active();
    if (indev != NULL) {
        lv_indev_get_point(indev, &p);
    }
    s_last_touch_ms = lv_tick_get();
    if (code == LV_EVENT_PRESSED) {
        s_nav_press = p;
        lv_timer_reset(s_nav_timer);
        return;
    }
    if (indev != NULL && lv_indev_get_scroll_obj(indev) != NULL) {
        return; /* scrolled through a long menu */
    }
    const int stop = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e)) - 1;
    nav_close();
    if (stop >= 0 && p.y - s_nav_press.y < NAV_SWIPE_PX && stop != g_view_index) {
        view_switch(stop, false);
    }
}

/* "Slå av skjermen": on letting go, so the touch that lights it again is
 * the next one. */
static void nav_off_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    nav_close();
    s_off_by_hand = true;
    backlight(false);
}

/* The QR code with the link to the display's page, in the lower right
 * corner: it stays there when the menu scrolls. False if there is none. */
static bool nav_qr(void)
{
    if (!g_cfg->nav_qr || !wifi_provision_is_up()) {
        return false;
    }
    char url[32];
    snprintf(url, sizeof(url), "http://%s", wifi_provision_get_ip());
    lv_obj_t *box = lv_obj_create(s_nav);
    lv_obj_remove_style_all(box);
    lv_obj_add_flag(box, LV_OBJ_FLAG_FLOATING);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(box, NAV_QR_W, NAV_QR_W);
    lv_obj_align(box, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(box, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_t *qr = lv_qrcode_create(box);
    lv_qrcode_set_size(qr, 4 * 25);
    lv_obj_center(qr);
    if (lv_qrcode_update(qr, url, strlen(url)) != LV_RESULT_OK) {
        lv_obj_delete(box);
        return false;
    }
    return true;
}

static void nav_open(lv_obj_t *screen)
{
    const bool dark = theme_dark();
    s_nav = lv_obj_create(screen); /* the last child, so above everything */
    lv_obj_remove_style_all(s_nav);
    lv_obj_set_size(s_nav, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_nav, lv_obj_get_style_bg_color(screen, 0), 0);
    lv_obj_set_style_bg_opa(s_nav, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_nav, 16, 0);
    lv_obj_set_style_pad_row(s_nav, 12, 0);
    lv_obj_set_flex_flow(s_nav, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_nav, LV_DIR_VER);
    lv_obj_add_flag(s_nav, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_nav, nav_event_cb, LV_EVENT_ALL, NULL);

    lv_obj_t *top = lv_obj_create(s_nav);
    lv_obj_remove_style_all(top);
    lv_obj_clear_flag(top, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(top, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *title = lv_label_create(top);
    lv_obj_set_style_text_font(title, g_font_large, 0);
    lv_label_set_text(title, "Velg skjerm");
    if (g_cfg->nav_ip && wifi_provision_is_up()) {
        lv_label_set_text_fmt(lv_label_create(top), "IP: %s", wifi_provision_get_ip());
    }

    const lv_color_t dim = theme_color(0xB0B0B0, 0x606060);
    lv_obj_t *off = lv_button_create(top);
    lv_obj_add_event_cb(off, nav_event_cb, LV_EVENT_PRESSED, NULL); /* holds the menu open, like the others */
    lv_obj_add_event_cb(off, nav_off_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_style_pad_hor(off, 20, 0);
    lv_obj_set_style_pad_ver(off, 10, 0);
    lv_obj_set_style_shadow_width(off, 0, 0);
    lv_obj_set_style_bg_color(off, theme_color(0x3A3A3A, 0xE2E2E2), 0);
    lv_obj_set_style_text_color(off, dark ? lv_color_white() : lv_color_hex(0x202020), 0);
    lv_obj_t *ol = lv_label_create(off);
    lv_label_set_text(ol, "Sl\xC3\xA5 av skjermen");

    /* The rows end short of the QR code. */
    const int row_w = lv_obj_get_width(screen) - 2 * 16 - (nav_qr() ? NAV_QR_W + 12 : 0);
    lv_obj_t *btns = NULL;
    int group = -2;
    for (int i = 0; i < s_stop_count; i++) {
        const view_stop_t *st = &s_stops[i];
        const int g = stop_is_global(st->kind) ? -1 : st->loc;
        if (g != group) {
            group = g;
            lv_obj_t *row = lv_obj_create(s_nav);
            lv_obj_remove_style_all(row);
            lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_size(row, row_w, LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
            lv_obj_t *name = lv_label_create(row);
            lv_obj_set_width(name, NAV_NAME_W);
            lv_obj_set_style_pad_top(name, 10, 0);
            lv_obj_set_style_text_color(name, dim, 0);
            lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
            lv_label_set_text(name, g < 0 ? "Felles" : g_cfg->locations[g].name);
            btns = lv_obj_create(row);
            lv_obj_remove_style_all(btns);
            lv_obj_clear_flag(btns, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_height(btns, LV_SIZE_CONTENT);
            lv_obj_set_flex_grow(btns, 1);
            lv_obj_set_flex_flow(btns, LV_FLEX_FLOW_ROW_WRAP);
            lv_obj_set_style_pad_column(btns, 10, 0);
            lv_obj_set_style_pad_row(btns, 10, 0);
        }
        lv_obj_t *b = lv_button_create(btns);
        lv_obj_add_event_cb(b, nav_event_cb, LV_EVENT_ALL, NULL);
        lv_obj_set_user_data(b, (void *)(intptr_t)(i + 1));
        lv_obj_set_style_pad_hor(b, 20, 0);
        lv_obj_set_style_pad_ver(b, 10, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        if (i != g_view_index) { /* the one on show keeps the theme's blue */
            lv_obj_set_style_bg_color(b, theme_color(0x3A3A3A, 0xE2E2E2), 0);
            lv_obj_set_style_text_color(b, dark ? lv_color_white() : lv_color_hex(0x202020), 0);
        }
        lv_obj_t *l = lv_label_create(b);
        const int number = stop_number(st);
        if (number > 0) {
            lv_label_set_text_fmt(l, "%s %d", STOP_TITLES[st->kind], number);
        } else {
            lv_label_set_text(l, STOP_TITLES[st->kind]);
        }
    }
    s_nav_timer = lv_timer_create(nav_timer_cb, NAV_CLOSE_MS, NULL);
}

/* A tap on a screen's own buttons (the month's, the music screens'):
 * true if it took it. */
static bool screen_own_tap(int x, int y)
{
    switch (s_stops[g_view_index].kind) {
    case STOP_MONTH:
        return month_tap(x, y);
    case STOP_SPOTIFY:
        return spotify_tap(x, y);
    case STOP_SONOS:
        return sonos_tap(x, y);
    case STOP_ALARM:
        return alarm_tap(x, y);
    default:
        return false;
    }
}

/* Touches anywhere on screen (the tap layer): a tap switches screens on
 * touch-down, so none is lost to finger movement; one from the bottom edge
 * waits to see whether it's a swipe up to the menu. Runs in the LVGL
 * context, which already holds the adapter lock. */
static void screen_touch_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *layer = lv_event_get_target_obj(e);
    lv_point_t p = { 0, 0 };
    lv_indev_t *indev = lv_indev_active();
    if (indev != NULL) {
        lv_indev_get_point(indev, &p);
    }
    if (code == LV_EVENT_PRESSING) {
        if (s_edge_press && s_edge_start.y - p.y >= NAV_SWIPE_PX) {
            s_edge_press = false;
            nav_open(lv_obj_get_screen(layer));
        }
        return;
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (s_edge_press) {
            s_edge_press = false;
            if (code == LV_EVENT_RELEASED && !screen_own_tap(s_edge_start.x, s_edge_start.y) && s_stop_count > 1) {
                screen_tap(s_edge_start.x, lv_obj_get_width(layer));
            }
        }
        return;
    }

    /* LV_EVENT_PRESSED. Any touch holds off the automatic rotation for
     * another idle period. */
    s_last_touch_ms = lv_tick_get();
    s_auto_running = false;
    s_safe_start = false;

    /* Switched off for the night: a touch only lights it (see night_timer_cb). */
    if (!s_backlight_on) {
        backlight(true);
        return;
    }

    /* Before the screen's own buttons: on the music screens the volume row
     * and the controls' column reach the bottom edge, and took the swipe.
     * A press there that isn't a swipe goes to them on release. */
    if (g_cfg->swipe_nav && s_stop_count > 0 && p.y >= lv_obj_get_height(layer) - NAV_EDGE_PX) {
        s_edge_press = true;
        s_edge_start = p;
        return;
    }
    if (screen_own_tap(p.x, p.y) || s_stop_count <= 1) {
        return; /* its own buttons, or nothing to cycle through */
    }
    screen_tap(p.x, lv_obj_get_width(layer));
}

/* Whether stop `i` is one the automatic rotation visits. */
static bool stop_in_rotation(int i)
{
    static const uint16_t bit[] = {
        [STOP_WEATHER] = APP_SHOW_WEATHER, [STOP_RADAR] = APP_SHOW_RADAR, [STOP_SHIPS] = APP_SHOW_SHIPS,
        [STOP_RAIN] = APP_SHOW_RAIN, [STOP_DEPARTURES] = APP_SHOW_DEPARTURES, [STOP_AIR] = APP_SHOW_AIR,
        [STOP_WEEK] = APP_SHOW_WEEK, [STOP_TIDE] = APP_SHOW_TIDE, [STOP_SAT] = APP_SHOW_SAT,
        [STOP_ROAD] = APP_SHOW_ROAD, [STOP_AURORA] = APP_SHOW_AURORA,
    };
    const view_stop_t *st = &s_stops[i];
    if (st->kind == STOP_OVERVIEW) {
        return g_cfg->auto_overview;
    }
    if (st->kind == STOP_CALENDAR) {
        return g_cfg->cal_rotate;
    }
    if (st->kind == STOP_SAT_EUROPE) {
        return g_cfg->sat_rotate;
    }
    if (st->kind == STOP_MONTH) {
        return g_cfg->mon_rotate;
    }
    if (st->kind == STOP_CLOCK) {
        return g_cfg->clk_rotate;
    }
    if (st->kind == STOP_SPOTIFY) {
        return g_cfg->sp_rotate;
    }
    if (st->kind == STOP_SONOS) {
        return g_cfg->so_rotate;
    }
    if (st->kind == STOP_ISS) {
        return g_cfg->iss_rotate;
    }
    if (st->kind == STOP_PICTURES) {
        return g_cfg->pic_rotate;
    }
    if (st->kind == STOP_ALARM) {
        return g_cfg->al_rotate;
    }
    return (g_cfg->auto_show[st->loc] & bit[st->kind]) != 0;
}

/* The screen the rotation goes to from the one on show: the next of those
 * for this part of the day (app_config_rot_kinds), or if none of these is
 * shown, of the usual ones. The one on show if there is no other. */
static int rotation_next(void)
{
    const time_t now = time(NULL);
    uint32_t kinds = 0;
    if (now > PLAUSIBLE_EPOCH_S) {
        struct tm lt;
        localtime_r(&now, &lt);
        kinds = app_config_rot_kinds(g_cfg, lt.tm_wday, lt.tm_hour * 60 + lt.tm_min);
    }
    const int from = g_view_index;
    for (int k = 1; kinds != 0 && k <= s_stop_count; k++) {
        const int next = (from + k) % s_stop_count;
        if (kinds & (1u << s_stops[next].kind)) {
            return next;
        }
    }
    for (int k = 1; k <= s_stop_count; k++) {
        const int next = (from + k) % s_stop_count;
        if (stop_in_rotation(next)) {
            return next;
        }
    }
    return from;
}

/* Whether the rotation is held on the screen on show: */
static bool rotation_held(void)
{
    return s_nav != NULL ||                               /* the screen menu is open */
           alarm_ringing() ||                             /* its Slumre and Stopp stay */
           (s_night_dim && g_cfg->auto_night_pause) ||    /* nobody's watching (and fetch for one screen only) */
           !s_backlight_on ||                             /* nothing to see, and each switch would fetch */
           s_safe_start;                                  /* crashed again and again: see crash_loop */
}

/* Once a second: after auto_idle_min minutes without a touch, move on to the
 * next screen in the rotation, then again every auto_dwell_s seconds until
 * the next touch - except while the screen is dimmed for the night, if so
 * set. Runs in the LVGL context, like screen_touch_cb. */
static void auto_rotate_timer_cb(lv_timer_t *t)
{
    (void)t;
    const uint32_t now = lv_tick_get();
    if (now - s_last_touch_ms < (uint32_t)g_cfg->auto_idle_min * 60000u || rotation_held()) {
        return;
    }
    if (s_auto_running && now - s_auto_switch_ms < (uint32_t)g_cfg->auto_dwell_s * 1000u) {
        return;
    }
    /* Left on Spotify or Sonos, perhaps to watch what plays: stays, if so
     * set. */
    const uint8_t on = s_stops[g_view_index].kind;
    if (!s_auto_running && ((on == STOP_SPOTIFY && !g_cfg->sp_start) || (on == STOP_SONOS && !g_cfg->so_start))) {
        return;
    }
    s_auto_running = true;
    s_auto_switch_ms = now;
    const int next = rotation_next();
    if (next != g_view_index) {
        view_switch(next, true);
    }
}

/* Departures and traffic take some seconds to fetch, of the 30 or so they
 * are on show for: fetched this long before the rotation comes to them. */
#define PREFETCH_MS      10000
/* Not with less free than this: what the screen on show needs goes first. */
#define PREFETCH_PSRAM   (256 * 1024)
#define PREFETCH_PICTURE (640 * 1024) /* the camera's: 300 KB, and as much again to decode it */
#define PREFETCH_DRAM    (40 * 1024)

/* Weather task: the ms till the next screen should be fetched ahead (0 or
 * less: now); INT32_MAX if there is nothing to fetch ahead. */
static int32_t prefetch_in(void)
{
    if (!s_auto_running || rotation_held()) {
        return INT32_MAX;
    }
    const uint8_t kind = s_stops[rotation_next()].kind;
    if (kind != STOP_DEPARTURES && kind != STOP_ROAD) {
        return INT32_MAX;
    }
    const int32_t dwell = (int32_t)g_cfg->auto_dwell_s * 1000;
    const int32_t left = dwell - (int32_t)(lv_tick_get() - s_auto_switch_ms);
    return left - (dwell / 2 < PREFETCH_MS ? dwell / 2 : PREFETCH_MS);
}

static void prefetch(void)
{
    const view_stop_t next = s_stops[rotation_next()];
    const size_t psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (psram < PREFETCH_PSRAM || heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < PREFETCH_DRAM) {
        return;
    }
    if (next.kind == STOP_DEPARTURES) {
        departures_prefetch(next.loc);
    } else if (next.kind == STOP_ROAD) {
        road_prefetch(next.loc, next.cam, s_stops[g_view_index].kind != STOP_ROAD && psram >= PREFETCH_PICTURE);
    }
}

/* /screen, when allowed on the setup page (g_cfg->screen_ctl): with no
 * query, the screens a tap cycles through and which is on show; with
 * ?vis=N (1-based, as listed) or ?sted=N&type=tidevann (and for traffic
 * &kamera=N), switch to that one as a tap would, so /screen.png can capture it. */
static const char *const STOP_NAMES[] = {
    [STOP_OVERVIEW] = "oversikt", [STOP_WEATHER] = "vaer", [STOP_RADAR] = "fly", [STOP_SHIPS] = "skip",
    [STOP_RAIN] = "nedbor", [STOP_DEPARTURES] = "avganger", [STOP_AIR] = "luft", [STOP_WEEK] = "uke",
    [STOP_TIDE] = "tidevann", [STOP_CALENDAR] = "kalender", [STOP_SAT_EUROPE] = "europa",
    [STOP_SAT] = "satellitt", [STOP_MONTH] = "maned", [STOP_CLOCK] = "klokke",
    [STOP_SPOTIFY] = "spotify", [STOP_SONOS] = "sonos", [STOP_ISS] = "iss",
    [STOP_PICTURES] = "bilder", [STOP_ROAD] = "trafikk", [STOP_ALARM] = "alarm",
    [STOP_AURORA] = "nordlys",
};

static esp_err_t screen_send_list(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "vises", g_view_index + 1);
    cJSON_AddBoolToObject(root, "lyser", s_backlight_on);
    if (s_stops[g_view_index].kind == STOP_PICTURES) {
        /* For the navigation page's picker: the one on show, and whether
         * it was picked there and is held. */
        char name[PIC_NAME_MAX];
        bool held = false;
        if (pictures_showing(name, sizeof(name), &held)) {
            cJSON_AddStringToObject(root, "bilde", name);
            cJSON_AddBoolToObject(root, "holdt", held);
        }
    }
    cJSON *list = cJSON_AddArrayToObject(root, "skjermer");
    for (int i = 0; i < s_stop_count; i++) {
        const view_stop_t *st = &s_stops[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "vis", i + 1);
        cJSON_AddStringToObject(o, "type", STOP_NAMES[st->kind]);
        if (!stop_is_global(st->kind)) {
            cJSON_AddNumberToObject(o, "sted", st->loc + 1);
            cJSON_AddStringToObject(o, "navn", g_cfg->locations[st->loc].name);
            if (stop_number(st) > 0) {
                cJSON_AddNumberToObject(o, "kamera", stop_number(st));
            }
        }
        cJSON_AddItemToArray(list, o);
    }
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == NULL) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, json);
    cJSON_free(json);
    return err;
}

/* Switch to stop `want` from the web, as a tap: hold off the rotation, and
 * light a screen switched off for the night. */
static void screen_go(int want)
{
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        s_last_touch_ms = lv_tick_get();
        s_auto_running = false;
        backlight(true);
        if (want != g_view_index) {
            view_switch(want, false);
        }
        esp_lv_adapter_unlock();
    }
}

void app_alarm_wake(void)
{
    int idx = -1;
    for (int i = 0; i < s_stop_count && idx < 0; i++) {
        idx = s_stops[i].kind == STOP_ALARM ? i : -1;
    }
    if (idx >= 0) {
        screen_go(idx);
    } else if (esp_lv_adapter_lock(-1) == ESP_OK) {
        s_last_touch_ms = lv_tick_get();
        backlight(true);
        esp_lv_adapter_unlock();
    }
}

/* Switch the screen off from the web, as the screen menu's button does. */
static void screen_off(void)
{
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        s_off_by_hand = true;
        backlight(false);
        esp_lv_adapter_unlock();
    }
}

static esp_err_t screen_handler(httpd_req_t *req)
{
    if (!g_cfg->screen_ctl) {
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_sendstr(req, "Valg av skjerm over nettet er sl\xC3\xA5tt av p\xC3\xA5 oppsettsiden "
                                       "(Vedlikehold > Skjermbilder).\n");
    }
    char q[64], val[16];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) {
        return screen_send_list(req);
    }
    int want = -1;
    if (httpd_query_key_value(q, "vis", val, sizeof(val)) == ESP_OK) {
        const int n = atoi(val);
        if (n >= 1 && n <= s_stop_count) {
            want = n - 1;
        }
    } else if (httpd_query_key_value(q, "type", val, sizeof(val)) == ESP_OK) {
        char loc[8] = "1";
        httpd_query_key_value(q, "sted", loc, sizeof(loc));
        const int l = atoi(loc) - 1;
        char cam[8] = "1";
        httpd_query_key_value(q, "kamera", cam, sizeof(cam));
        for (int i = 0; i < s_stop_count && want < 0; i++) {
            const view_stop_t *st = &s_stops[i];
            const bool global = stop_is_global(st->kind);
            if (strcmp(STOP_NAMES[st->kind], val) == 0 && (global || st->loc == l) &&
                (st->kind != STOP_ROAD || st->cam == atoi(cam) - 1)) {
                want = i;
            }
        }
    }
    if (want < 0) {
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_sendstr(req, "Ingen slik skjerm - se /screen for listen.\n");
    }
    if (!wifi_provision_not_cross_site(req)) {
        return ESP_OK; /* not from an <img> on another site */
    }
    screen_go(want);
    return screen_send_list(req);
}

/* The navigation page's (wifi_provision.c, nav_page.js): GET /nav.json is
 * /screen's list, POST /nav with vis=N switches as /screen?vis=N does, and
 * with lys=0 or lys=1 switches the screen off (till a touch) or lights it.
 * While the picture screen is on show, bilde=<name> shows that picture and
 * holds it, and tilfeldig=1 goes back to the random order - each a touch,
 * as a press on a screen's button is.
 * On unless unticked on the setup page (g_cfg->nav_page). */
static bool nav_allowed(httpd_req_t *req)
{
    if (g_cfg->nav_page) {
        return true;
    }
    httpd_resp_set_status(req, "403 Forbidden");
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_sendstr(req, "Navigasjonssiden er sl\xC3\xA5tt av p\xC3\xA5 oppsettsiden.\n");
    return false;
}

static esp_err_t nav_list_handler(httpd_req_t *req)
{
    return nav_allowed(req) ? screen_send_list(req) : ESP_OK;
}

static esp_err_t nav_go_handler(httpd_req_t *req)
{
    if (!nav_allowed(req)) {
        return ESP_OK;
    }
    char body[3 * PIC_NAME_MAX + 16] = "", val[8]; /* a picture's name may come all %-escaped */
    if (req->content_len > 0 && req->content_len < sizeof(body)) {
        const int r = httpd_req_recv(req, body, req->content_len);
        body[r > 0 ? r : 0] = '\0';
    }
    char pic[PIC_NAME_MAX + 4];
    const bool want_pic = form_field(body, "bilde", pic, sizeof(pic));
    if (want_pic || form_field(body, "tilfeldig", val, sizeof(val))) {
        if (s_stops[g_view_index].kind != STOP_PICTURES) {
            httpd_resp_set_status(req, "409 Conflict");
            return httpd_resp_sendstr(req, "Bildeskjermen vises ikke.");
        }
        if (!pictures_pick(want_pic ? pic : NULL)) {
            httpd_resp_set_status(req, "400 Bad Request");
            return httpd_resp_sendstr(req, "Ukjent bilde.");
        }
        screen_go(g_view_index);
        return screen_send_list(req);
    }
    if (form_field(body, "lys", val, sizeof(val))) {
        if (strcmp(val, "0") == 0) {
            screen_off();
        } else {
            screen_go(g_view_index);
        }
        return screen_send_list(req);
    }
    const int n = form_field(body, "vis", val, sizeof(val)) ? atoi(val) : 0;
    if (n < 1 || n > s_stop_count) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Ingen slik skjerm.");
    }
    screen_go(n - 1);
    return screen_send_list(req);
}

static void build_ui(lv_obj_t *screen)
{
    theme_apply(screen);

    lv_obj_set_style_text_font(screen, g_font_body, 0);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    /* One container per kind of screen; the radar screen and the departure
     * board exist only if some location has them. */
    s_detail_root = weather_build(screen);
    s_overview_root = overview_build(screen);
    if (s_any_radar) {
        s_radar_root = radar_build(screen);
    }
    if (s_any_departures) {
        s_dep_root = departures_build(screen);
    }
    if (s_any_air) {
        s_air_root = air_build(screen);
    }
    if (s_any_week) {
        s_week_root = week_build(screen);
    }
    if (s_any_tide) {
        s_tide_root = tide_build(screen);
    }
    if (s_any_road) {
        s_road_root = road_build(screen);
    }
    if (s_any_aurora) {
        s_aurora_root = aurora_screen_build(screen);
    }
    if (g_cfg->cal_show) {
        s_cal_root = calendar_build(screen);
    }
    if (g_cfg->mon_show) {
        s_month_root = month_build(screen);
    }
    if (g_cfg->clk_show) {
        s_clock_root = clockscreen_build(screen);
    }
    if (g_cfg->sp_show) {
        s_spotify_root = spotify_build(screen);
    }
    if (g_cfg->so_show) {
        s_sonos_root = sonos_build(screen);
    }
    if (g_cfg->sat_show || s_any_sat) {
        s_sat_root = satellite_build(screen);
    }
    if (g_cfg->iss_show) {
        s_iss_root = iss_build(screen);
    }
    if (g_cfg->pic_show) {
        s_pic_root = pictures_build(screen);
    }
    if (g_cfg->al_show) {
        s_alarm_root = alarm_build(screen);
    }

    /* Created after the screens so it sits on top of whichever is shown:
     * loading/error text, centered over the screen until data lands. */
    g_status_label = lv_label_create(screen);
    lv_obj_align(g_status_label, LV_ALIGN_CENTER, 0, 0);

    /* Offline marker, bottom left (see night_timer_cb). LVGL's built-in
     * Montserrat, for its WiFi and warning symbols. */
    s_offline_label = lv_label_create(screen);
    lv_obj_set_style_text_font(s_offline_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_offline_label, lv_color_hex(0xE07000), 0);
    lv_obj_set_style_bg_color(s_offline_label, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_offline_label, LV_OPA_50, 0);
    lv_obj_set_style_pad_hor(s_offline_label, 6, 0);
    lv_obj_set_style_pad_ver(s_offline_label, 2, 0);
    lv_obj_set_style_radius(s_offline_label, 4, 0);
    lv_obj_align(s_offline_label, LV_ALIGN_BOTTOM_LEFT, 4, -4);
    lv_obj_add_flag(s_offline_label, LV_OBJ_FLAG_HIDDEN);

    /* Full-screen tap catcher. In LVGL 9 every lv_obj/lv_chart is clickable by
     * default, so a tap lands on whichever chart or row widget covers that
     * point and never reaches the screen. This overlay is the topmost child,
     * so it catches every tap anywhere on screen. It doubles as the night
     * dimming overlay (see nightly_housekeeping): the backlight on this board
     * is switched on/off through an I2C GPIO expander with no PWM output, so
     * it can't be dimmed in hardware - a translucent black layer over the
     * content is the closest software equivalent. Transparent (invisible) by
     * default; starts black-with-opacity, so no style is set here. */
    s_tap_layer = lv_obj_create(screen);
    lv_obj_remove_style_all(s_tap_layer);
    lv_obj_set_pos(s_tap_layer, 0, 0);
    lv_obj_set_size(s_tap_layer, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(s_tap_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_tap_layer, LV_OBJ_FLAG_SCROLLABLE);
    /* PRESSED (not CLICKED): fires on touch-down regardless of tiny finger
     * movement, so a quick tap is never lost to scroll/gesture detection. */
    lv_obj_add_event_cb(s_tap_layer, screen_touch_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_tap_layer, screen_touch_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_tap_layer, screen_touch_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_tap_layer, screen_touch_cb, LV_EVENT_PRESS_LOST, NULL);

    lv_timer_create(night_timer_cb, 1000, NULL);

    /* Automatic rotation, counting the idle time from boot. */
    s_last_touch_ms = lv_tick_get();
    if (g_cfg->auto_idle_min > 0) {
        lv_timer_create(auto_rotate_timer_cb, 1000, NULL);
    }

    /* Start on whichever screen g_view_index was restored to (the first stop
     * unless another was showing before the previous reboot). */
    view_enter(g_view_index);
    lv_label_set_text(g_status_label, "Kobler til WiFi...");
}

/* The setup portal's corner: a QR code of the user guide's address, for
 * one setting up a display they were given (adapter lock held). */
static void setup_guide_qr(bool show)
{
    static lv_obj_t *box;
    if (box == NULL && show) {
        char url[APP_CONFIG_OTA_URL_MAX + 8];
        app_config_guide_url(g_cfg->ota_url, url, sizeof(url));
        if (url[0] == '\0') {
            return;
        }
        lv_obj_t *top = lv_layer_top();
        box = lv_obj_create(top);
        lv_obj_remove_style_all(box);
        lv_obj_set_size(box, 172, 200);
        lv_obj_align(box, LV_ALIGN_BOTTOM_RIGHT, -12, -12);
        lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(box, lv_color_white(), 0);
        lv_obj_set_style_radius(box, 8, 0);
        lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *qr = lv_qrcode_create(box);
        lv_qrcode_set_size(qr, 148);
        lv_qrcode_set_dark_color(qr, lv_color_black());
        lv_qrcode_set_light_color(qr, lv_color_white());
        lv_qrcode_update(qr, url, strlen(url));
        lv_obj_align(qr, LV_ALIGN_TOP_MID, 0, 12);
        lv_obj_t *l = lv_label_create(box);
        lv_obj_set_style_text_color(l, lv_color_black(), 0);
        lv_label_set_text(l, "Brukerveiledning");
        lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -8);
        ESP_LOGI(TAG, "Setup: the guide at %s", url);
    }
    if (box != NULL) {
        if (show) {
            lv_obj_clear_flag(box, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(box, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/* Shown on the status label while wifi_provision works (connecting, or the
 * setup-portal instructions, with the guide's QR code). */
static void provision_status_cb(const char *msg)
{
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        lv_label_set_text(g_status_label, msg);
        setup_guide_qr(strncmp(msg, "Oppsett:", 8) == 0);
        esp_lv_adapter_unlock();
    }
}

/* The next local NIGHTLY_REBOOT_HOUR:00 - today's if the clock hasn't
 * reached it yet, otherwise tomorrow's, by calendar day so that a DST
 * change doesn't make two (nb_next_local). `now` must already be a
 * plausible (synced) epoch. */
static time_t compute_next_nightly_reboot(time_t now)
{
    return nb_next_local(now, NIGHTLY_REBOOT_HOUR, 0);
}

/* The night window's look (adapter lock held): the dimming layer, or the
 * backlight off. */
static void night_apply(void)
{
    const bool dim = s_night_dim && !g_cfg->night_off;
    if (dim) {
        lv_obj_set_style_bg_color(s_tap_layer, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(s_tap_layer, NIGHT_DIM_OPA, 0);
    } else {
        lv_obj_set_style_bg_opa(s_tap_layer, LV_OPA_TRANSP, 0);
    }
    if (!s_off_by_hand) { /* switched off from the menu: not lit by the morning either */
        backlight(!(s_night_dim && g_cfg->night_off));
    }
}

/* Once a second, in the LVGL task: switch the screen off again a while
 * after a touch lit it at night, and show whether the display is online. */
static void night_timer_cb(lv_timer_t *t)
{
    (void)t;
    nightly_housekeeping();
    if (s_crash_count != 0 && esp_timer_get_time() > CRASH_QUICK_S * 1000000LL) {
        s_crash_count = 0; /* this start has lasted */
    }
    if (s_night_dim && g_cfg->night_off && s_backlight_on && !alarm_ringing() &&
        lv_tick_get() - s_last_touch_ms > g_cfg->night_wake_min * 60u * 1000u) {
        backlight(false);
    }
    const diag_net_t net = diag_net_state();
    if (net != DIAG_ONLINE) {
        lv_label_set_text(s_offline_label, net == DIAG_NO_WIFI ? LV_SYMBOL_WIFI " Ingen WiFi"
                                                                : LV_SYMBOL_WARNING " Ingen internett");
        lv_obj_clear_flag(s_offline_label, LV_OBJ_FLAG_HIDDEN);
    } else if (!clock_is_set() && esp_timer_get_time() > CLOCK_WARN_US) {
        /* Built-in font: no "ø", hence the plain spelling. */
        lv_label_set_text(s_offline_label, LV_SYMBOL_WARNING " Klokken er ikke stilt");
        lv_obj_clear_flag(s_offline_label, LV_OBJ_FLAG_HIDDEN);
    } else if (s_safe_start) {
        lv_label_set_text(s_offline_label, LV_SYMBOL_WARNING " Startet trygt etter flere krasj");
        lv_obj_clear_flag(s_offline_label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_offline_label, LV_OBJ_FLAG_HIDDEN);
    }
}

/* The nightly restart and the night dimming, checked once a second from
 * night_timer_cb (LVGL context, adapter lock held). */
static void nightly_housekeeping(void)
{
    static time_t next_nightly_reboot;  /* 0 = not yet scheduled (clock not synced) */
    time_t now_wall = time(NULL);
    if (now_wall <= PLAUSIBLE_EPOCH_S) {
        return;
    }
    if (next_nightly_reboot == 0) {
        next_nightly_reboot = compute_next_nightly_reboot(now_wall);
        struct tm lt;
        localtime_r(&next_nightly_reboot, &lt);
        ESP_LOGI(TAG, "Nightly reboot scheduled for %04d-%02d-%02d %02d:%02d local",
                 lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);
    } else if (now_wall >= next_nightly_reboot && !alarm_busy()) { /* else once it is stopped, or over */
        ESP_LOGW(TAG, "Nightly maintenance reboot (%02d:00 local)", NIGHTLY_REBOOT_HOUR);
        restart_device();
    }
    /* Booted without the clock (a power cut) on the wrong side of the
     * Christmas season's start or end: once, for the decorations. Only
     * once this firmware is kept, as a restart on trial would undo it - by
     * the flag, since firmware_on_trial() maps flash and this task's stack
     * is in PSRAM. */
    if (s_firmware_kept && !alarm_busy() && theme_season_changed()) {
        ESP_LOGW(TAG, "Christmas season %s - restarting for its decorations", theme_christmas() ? "over" : "begun");
        restart_device();
    }

    /* Night dimming - see s_tap_layer / NIGHT_DIM_OPA. A window that ends
     * before it starts wraps past midnight; one that ends where it starts is
     * empty. */
    struct tm now_lt;
    localtime_r(&now_wall, &now_lt);
    const int now_min = now_lt.tm_hour * 60 + now_lt.tm_min;
    const int from = g_cfg->dim_start, to = g_cfg->dim_end;
    bool want_dim = g_cfg->dim_enabled &&
                    (from <= to ? (now_min >= from && now_min < to) : (now_min >= from || now_min < to));
    if (want_dim != s_night_dim) {
        s_night_dim = want_dim;
        night_apply();
        ESP_LOGI(TAG, "Night %s %s (local time %02d:%02d)", g_cfg->night_off ? "screen off" : "dimming",
                 want_dim ? "on" : "off", now_lt.tm_hour, now_lt.tm_min);
    }
}

/* Once a full pass has run and some fetch has worked, so WiFi, the fetching
 * and the screen all do: keep this firmware. Until then a freshly updated
 * one is on probation, and a restart goes back to the previous (see
 * wifi_provision's h_ota) - also after a night with no internet, which is
 * the price of not keeping one that can't fetch at all. No-op otherwise. */
static bool s_firmware_kept; /* this firmware has fetched something, or wasn't on trial */

static void keep_firmware(void)
{
    if (s_firmware_kept) {
        return;
    }
    s_firmware_kept = true;
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
        st == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "New firmware works - keeping it");
        esp_ota_mark_app_valid_cancel_rollback();
    }
}

/* Whether this firmware is still to prove itself by fetching something (an
 * update installed at night): polled for even with the screen off, or the
 * nightly restart would roll it back. */
static bool firmware_on_trial(void)
{
    if (s_firmware_kept) {
        return false;
    }
    esp_ota_img_states_t st;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
           st == ESP_OTA_IMG_PENDING_VERIFY;
}

/* Drop every kept-alive HTTPS connection (and its TLS buffers). */
static void close_clients(void)
{
    adsb_client_close();
    ais_client_close();
    rain_client_close();
    entur_client_close();
    http_met_close();
    display_key_close();
}

static void yr_weather_task(void *arg)
{
    /* Connects in station mode, or blocks forever in the setup portal (and
     * reboots when the form is saved). */
    /* The clock (clock.c) starts in the background as WiFi connects; until
     * it's set, the loop below treats the time of day as unknown. */
    wifi_provision_before_connect(clock_start);
    chip_temp_start(); /* before the portal too: its page shows the reading */
    wifi_provision_connect(g_cfg, provision_status_cb);
    wifi_provision_add_get_handler("/screen.png", screenshot_handler);
    wifi_provision_add_get_handler("/screen", screen_handler);
    wifi_provision_add_get_handler("/nav.json", nav_list_handler);
    wifi_provision_add_post_handler("/nav", nav_go_handler);
    spotify_add_handlers();
    events_add_handlers();
    pictures_add_handlers();
    alarm_add_handlers();
    alarm_start();
    sonos_events_add_handler();
    diag_start();
    report_start();
    share_start();
    updater_start(xTaskGetCurrentTaskHandle());

    /* Let WiFi's own connection-setup buffers settle before hitting it with
     * a large TLS handshake - the two compete hard for the same scarce
     * internal DRAM in the first moment after association. */
    vTaskDelay(pdMS_TO_TICKS(3000));


    int active_view = -1; /* -1 forces a first render; else == g_view_index */
    int saved_view = s_saved_view;
    int prefetched = -1; /* the view something was fetched ahead from */
    TickType_t view_since = 0; /* when active_view was switched to */
    bool refetch_sel = false;

    while (1) {
        wd_weather_beat();

        /* Adopt a view switch made by a tap or the rotation (view_enter has
         * already put the screen up). */
        const int want_view = g_view_index;
        const view_stop_t *stop = &s_stops[want_view];
        if (want_view != active_view) {
            const bool first = (active_view < 0);
            active_view = want_view;
            prefetched = -1;
            view_since = xTaskGetTickCount();
            /* A tap to a weather screen refetches its forecast even if the
             * cache isn't stale yet; the rotation, passing by every few
             * seconds, shows it as kept fresh by the 10-minute refresh. */
            refetch_sel = (stop->kind == STOP_WEATHER) && !s_view_auto;

            /* Each client keeps its HTTPS connection open between polls; drop
             * those (and their TLS buffers) not needed on this screen. */
            if (stop->kind != STOP_RADAR) {
                adsb_client_close();
            }
            if (stop->kind != STOP_SHIPS) {
                ais_client_close();
            }
            if (stop->kind != STOP_RAIN) {
                rain_client_close();
            }
            if (stop->kind != STOP_DEPARTURES) {
                entur_client_close();
            }
            if (stop->kind != STOP_SPOTIFY) {
                spotify_close();
                spotify_release();
            }
            if (stop->kind != STOP_SONOS) {
                sonos_release();
            }
            if (stop->kind != STOP_ISS) {
                iss_release();
            }
            if (stop->kind != STOP_PICTURES) {
                pictures_release();
            }
            if (stop->kind != STOP_ROAD) {
                road_release();
                display_key_close();
            }
            if (stop->kind != STOP_OVERVIEW && stop->kind != STOP_WEATHER && stop->kind != STOP_WEEK &&
                stop->kind != STOP_AIR) {
                http_met_close(); /* only these ask api.met.no through http_util */
            }

            if (first) {
                /* Put the screen's own status back after the WiFi connect's. */
                if (esp_lv_adapter_lock(-1) == ESP_OK) {
                    if (g_view_index == want_view) {
                        view_enter(want_view);
                    }
                    esp_lv_adapter_unlock();
                }
            } else {
                vTaskDelay(pdMS_TO_TICKS(VIEW_SETTLE_MS));
                if (g_view_index != active_view) {
                    continue;
                }
            }
            /* The switch woke us; left pending, that wake would end the
             * wait after this poll at once and poll (and draw) again. */
            ulTaskNotifyTake(pdTRUE, 0);
        }

        /* Switched off for the night: nothing is fetched - nobody sees it -
         * until the screen is lit again (by the morning, or a touch, which
         * wakes this task at once). The clock keeps itself set by NTP on
         * its own. The loop still comes round every DARK_POLL_MS for the
         * watchdog and the firmware update check. */
        /* The radar's images, and its rain frames once too old to show
         * again, are given back while another kind of screen shows; with
         * PSRAM short, the rain frames and the satellite views at once
         * (fetched again when next shown) - before a forecast fails to
         * parse for want of it. */
        const bool short_of_memory = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < TRIM_PSRAM;
        const size_t free_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        bool trimmed = false;
        if (s_radar_root != NULL && stop->kind != STOP_RADAR && stop->kind != STOP_SHIPS && stop->kind != STOP_RAIN) {
            radar_release(short_of_memory);
        }
        if (short_of_memory && s_sat_root != NULL && stop->kind != STOP_SAT && stop->kind != STOP_SAT_EUROPE) {
            trimmed |= satellite_release();
        }
        if (short_of_memory) {
            const size_t free_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
            trimmed |= free_after > free_before;
            if (trimmed) {
                ESP_LOGW(TAG, "PSRAM short (%u free): gave back %u bytes of kept images", (unsigned)free_before,
                         (unsigned)(free_after - free_before));
            }
        }

        uint32_t wait_ms;
        const bool dark = !s_backlight_on && !firmware_on_trial();
        if (dark) {
            close_clients();
            wait_ms = DARK_POLL_MS;
        } else {
            switch ((stop_kind_t)stop->kind) {
            case STOP_RADAR:
            case STOP_SHIPS:
            case STOP_RAIN:
                wait_ms = radar_poll(stop->kind, stop->loc, active_view);
                break;
            case STOP_DEPARTURES:
                wait_ms = departures_poll(stop->loc, active_view);
                break;
            case STOP_AIR:
                wait_ms = air_poll(stop->loc, active_view);
                break;
            case STOP_WEEK:
                wait_ms = week_poll(stop->loc, active_view);
                break;
            case STOP_TIDE:
                wait_ms = tide_poll(stop->loc, active_view);
                break;
            case STOP_ROAD:
                wait_ms = road_poll(stop->loc, stop->cam, active_view);
                break;
            case STOP_AURORA:
                wait_ms = aurora_screen_poll(stop->loc, active_view);
                break;
            case STOP_CALENDAR:
                wait_ms = calendar_poll(active_view);
                break;
            case STOP_MONTH:
                wait_ms = month_poll(active_view);
                break;
            case STOP_CLOCK:
                wait_ms = clockscreen_poll(active_view);
                break;
            case STOP_SPOTIFY:
                wait_ms = spotify_poll(active_view);
                break;
            case STOP_SONOS:
                wait_ms = sonos_poll(active_view);
                break;
            case STOP_SAT_EUROPE:
                wait_ms = satellite_poll(-1, active_view);
                break;
            case STOP_SAT:
                wait_ms = satellite_poll(stop->loc, active_view);
                break;
            case STOP_ISS:
                wait_ms = iss_poll(active_view);
                break;
            case STOP_PICTURES:
                wait_ms = pictures_poll(active_view);
                break;
            case STOP_ALARM:
                wait_ms = alarm_poll(active_view);
                break;
            default:
                wait_ms = weather_poll(stop->kind == STOP_OVERVIEW, stop->loc, refetch_sel, active_view);
                refetch_sel = false;
                break;
            }
        }
        if (g_view_index != active_view) {
            continue;
        }
        wd_weather_beat();
        if (diag_any_ok()) {
            keep_firmware();
        }
        /* A poll made in the dark for a firmware on trial: no more till light. */
        if (!s_backlight_on && wait_ms < DARK_POLL_MS) {
            wait_ms = DARK_POLL_MS;
        }

        /* A Spotify login just made on the setup page: its code traded for
         * the tokens, whatever screen is on show. */
        if (g_cfg->sp_client_id[0]) {
            spotify_auth_service();
        }

        /* Firmware updates: a check or install that is due or was asked for
         * on the setup page. The current screen puts its status back after. */
        if (updater_poll(&wait_ms) && esp_lv_adapter_lock(-1) == ESP_OK) {
            if (g_view_index == active_view) {
                view_enter(active_view);
            }
            esp_lv_adapter_unlock();
        }

        /* Wait for the next poll; a tap or the rotation notifies us, cutting
         * the wait short. Meanwhile, so a reboot of any kind - nightly,
         * power cycle, crash - comes back showing the screen last picked by
         * tap instead of the overview, save it once it has been shown for
         * LAST_VIEW_SAVE_MS: waking for that alone, not to poll again. */
        /* NVE's warnings come over it only every so often: not kept open. */
        if (stop->kind != STOP_ROAD) {
            display_key_close();
        }
        const TickType_t poll_at = xTaskGetTickCount() + pdMS_TO_TICKS(wait_ms);
        for (;;) {
            const TickType_t now = xTaskGetTickCount();
            const bool unsaved = !s_view_auto && active_view != saved_view;
            if (unsaved && now - view_since >= pdMS_TO_TICKS(LAST_VIEW_SAVE_MS)) {
                app_config_save_last_view(stop->kind,
                                          stop_is_global(stop->kind) ? NULL : &g_cfg->locations[stop->loc], stop->cam);
                saved_view = active_view;
                continue;
            }
            const int32_t ahead = prefetched == active_view ? INT32_MAX : prefetch_in();
            if (ahead <= 0) {
                prefetched = active_view;
                prefetch();
                wd_weather_beat();
                continue;
            }
            TickType_t left = poll_at - now;
            if ((int32_t)left <= 0) {
                break;
            }
            if (ahead != INT32_MAX && pdMS_TO_TICKS(ahead) + 1 < left) {
                left = pdMS_TO_TICKS(ahead) + 1;
            }
            if (unsaved) {
                const TickType_t save_in = view_since + pdMS_TO_TICKS(LAST_VIEW_SAVE_MS) - now;
                left = save_in < left ? save_in : left;
            }
            if (ulTaskNotifyTake(pdTRUE, left) != 0) {
                break;
            }
        }
    }
}

/* Every failed allocation is logged, with who asked: running out of PSRAM
 * or internal DRAM otherwise shows up only as some unrelated failure. */
static void alloc_failed_cb(size_t size, uint32_t caps, const char *function_name)
{
    esp_rom_printf("ALLOC FAILED: %u bytes, caps 0x%x, in %s; free psram %u (largest %u), int %u (largest %u)\n",
                   (unsigned)size, (unsigned)caps, function_name ? function_name : "?",
                   (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                   (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
                   (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                   (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

/* The panel's bounce buffers are refilled from PSRAM in its DMA interrupt,
 * which is installed on the core that creates the panel. app_main runs on
 * core 0 beside WiFi, whose interrupts and critical sections delayed the
 * refill until it fell a whole buffer behind and the bottom lines showed at
 * the top. So the panel (and touch) are created from a short task on
 * core 1. */
typedef struct {
    uint8_t fb_count;
    esp_lcd_panel_handle_t panel;
    esp_lcd_touch_handle_t touch;
    TaskHandle_t caller;
} lcd_init_args_t;

static void lcd_init_task(void *arg)
{
    lcd_init_args_t *a = arg;
    ESP_ERROR_CHECK(waveshare_esp32_s3_rgb_lcd_init(a->fb_count, &a->panel, &a->touch));
    xTaskNotifyGive(a->caller);
    vTaskDelete(NULL);
}

/* A setup password saved as typed (1.46 and before) is kept hashed from
 * now on (docs/improvements.md, 53). Going back to 1.46 then needs BOOT
 * held at power-on to get in, and the password set again. */
static void hash_setup_password(void)
{
    uint8_t salt[WEB_AUTH_SALT_LEN], hash[WEB_AUTH_HASH_LEN];
    if (g_cfg->web_pass[0] == '\0' || web_auth_pass_parse(g_cfg->web_pass, salt, hash)) {
        return;
    }
    char kept[sizeof(g_cfg->web_pass)];
    if (!wifi_provision_pass_keep(g_cfg->web_pass, kept, sizeof(kept))) {
        ESP_LOGE(TAG, "Couldn't hash the setup password");
        return;
    }
    const esp_err_t err = app_config_save_web_pass(kept);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Couldn't save the hashed setup password: %s", esp_err_to_name(err));
        return;
    }
    snprintf(g_cfg->web_pass, sizeof(g_cfg->web_pass), "%s", kept);
    ESP_LOGI(TAG, "The setup password is now kept hashed");
}

void app_main(void)
{
    diag_init();
    heap_caps_register_failed_alloc_callback(alloc_failed_cb);
    /* Logged first, unconditionally, so a boot that never reaches "Got IP"
     * still leaves a trail: reason 1 is a normal power-on, but e.g. 3 (panic)
     * or 8 (task/int watchdog) points at a crash-reboot loop rather than a
     * genuinely stuck WiFi connect. */
    ESP_LOGI(TAG, "Reset reason: %d", esp_reset_reason());

    /* Europe/Oslo: CET (UTC+1), CEST (UTC+2) from the last Sunday of March
     * 02:00 to the last Sunday of October 03:00. Process-wide, so yr_client's
     * localtime_r() calls render the forecast's UTC timestamps in Norwegian
     * wall-clock time. Set before the weather task starts. */
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();

    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);
    g_cfg = heap_caps_calloc(1, sizeof(*g_cfg), MALLOC_CAP_SPIRAM);
    assert(g_cfg != NULL);
    app_config_load(g_cfg);
    app_config_log(g_cfg);
    hash_setup_password();
    events_init();
    alarm_init();
    sd_card_init();
    yr_client_set_contact_email(g_cfg->yr_email);
    char sp_redirect[160];
    app_config_spotify_redirect(g_cfg->ota_url, sp_redirect, sizeof(sp_redirect));
    spotify_init(g_cfg->sp_client_id, sp_redirect);

    /* Resume on whatever screen was showing before this boot (see
     * app_config_save_last_view) rather than always starting at the
     * overview - or on the alarm that was ringing, or if it keeps crashing,
     * on the first. */
    build_stops();
    weather_init();
    uint8_t kinds[sizeof(s_stops) / sizeof(s_stops[0])];
    int8_t locs[sizeof(s_stops) / sizeof(s_stops[0])];
    uint8_t cams[sizeof(s_stops) / sizeof(s_stops[0])];
    int alarm_stop = -1;
    for (int i = 0; i < s_stop_count; i++) {
        kinds[i] = s_stops[i].kind;
        locs[i] = stop_is_global(s_stops[i].kind) ? -1 : (int8_t)s_stops[i].loc;
        cams[i] = s_stops[i].cam;
        alarm_stop = s_stops[i].kind == STOP_ALARM ? i : alarm_stop;
    }
    s_saved_view = app_config_find_last_view(g_cfg, kinds, locs, cams, s_stop_count);
    s_safe_start = crash_loop();
    if (s_safe_start) {
        ESP_LOGE(TAG, "Crashed %u times in a row soon after starting: on the first screen, the rotation off",
                 (unsigned)s_crash_count);
    }
    g_view_index = s_safe_start ? 0 : alarm_ringing() && alarm_stop >= 0 ? alarm_stop : s_saved_view;

    const esp_lv_adapter_rotation_t rotation = ESP_LV_ADAPTER_ROTATE_0;
    const esp_lv_adapter_tear_avoid_mode_t tear_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_DEFAULT_RGB;
    const uint8_t frame_buffer_count = esp_lv_adapter_get_required_frame_buffer_count(tear_mode, rotation);

    lcd_init_args_t lcd = { .fb_count = frame_buffer_count, .caller = xTaskGetCurrentTaskHandle() };
    xTaskCreatePinnedToCore(lcd_init_task, "lcd_init", 4096, &lcd, tskIDLE_PRIORITY + 5, NULL, 1);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    esp_lcd_panel_handle_t panel_handle = lcd.panel;
    screenshot_init(panel_handle, frame_buffer_count);
    esp_lcd_touch_handle_t touch_handle = lcd.touch;
    ESP_ERROR_CHECK(waveshare_rgb_lcd_backlight_on());

    esp_lv_adapter_config_t adapter_config = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_config.task_stack_size = 12 * 1024;
    adapter_config.stack_in_psram = true;
    ESP_ERROR_CHECK(esp_lv_adapter_init(&adapter_config));

    esp_lv_adapter_display_config_t disp_config = ESP_LV_ADAPTER_DISPLAY_RGB_DEFAULT_CONFIG(
        panel_handle,
        NULL,
        BOARD_LCD_H_RES,
        BOARD_LCD_V_RES,
        rotation);
    disp_config.profile.use_psram = true;
    /* DEFAULT_RGB (TRIPLE_PARTIAL) allocates a hor_res * buffer_height partial
     * draw buffer, and the adapter hardcodes it to *internal* DRAM regardless
     * of use_psram. At the default 50 lines that's ~80 KB of the ~230 KB
     * internal heap - enough that esp_wifi_init() and FreeType glyph
     * rendering start failing their allocations. 16 lines (~25 KB) leaves the
     * headroom; the cost is more (smaller) flush cycles, which is fine for a
     * near-static weather screen. Trimmed further (16 -> 10) to make room for
     * the overview screen and the wind markers - below ~10 the WiFi PHY's own
     * esp_timer_create() starts failing its allocation at startup. */
    disp_config.profile.buffer_height = 10;

    lv_display_t *disp = esp_lv_adapter_register_display(&disp_config);
    assert(disp != NULL);

    if (touch_handle != NULL) {
        esp_lv_adapter_touch_config_t touch_config = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, touch_handle);
        lv_indev_t *touch = esp_lv_adapter_register_touch(&touch_config);
        assert(touch != NULL);
    }

    ESP_ERROR_CHECK(esp_lv_adapter_start());

    ESP_LOGI(TAG, "Starting LVGL YR 48h forecast");
    init_fonts();
    theme_init();
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        build_ui(lv_screen_active());
        esp_lv_adapter_unlock();
    }
    wd_start();
#ifdef CONFIG_MULTIDISPLAY_MEMTRACE
    extern void memtrace_start(void); /* memtrace.c: not in a release */
    memtrace_start();
#endif

    /* This task must keep its stack in internal RAM. With the app running
     * from PSRAM, plain flash reads and writes (NVS) leave the cache on, but
     * memory-mapping flash still freezes it - and the OTA functions map the
     * otadata partition (keep_firmware(), updates), which asserts that the
     * calling task's stack isn't in PSRAM (crash-looped when tried). */
    xTaskCreate(yr_weather_task, "yr_weather", YR_TASK_STACK_SIZE, NULL, tskIDLE_PRIORITY + 1, &s_yr_task);
}
