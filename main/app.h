#ifndef _APP_H_
#define _APP_H_

/* What the screens (weather.c, radar.c, departures.c) share with main.c. */

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "esp_lv_adapter.h"
#include "app_config.h"

/* Treat the clock as synced once it reads past this (2023-01-01 UTC) -
 * comfortably below "now" for the life of this project, comfortably above
 * the unsynced epoch. */
#define PLAUSIBLE_EPOCH_S 1672531200

/* The kinds of screen a tap cycles through (see build_stops in main.c). */
typedef enum {
    STOP_OVERVIEW = 0, STOP_WEATHER = 1, STOP_RADAR = 2, STOP_SHIPS = 3, STOP_RAIN = 4, STOP_DEPARTURES = 5,
    STOP_AIR = 6, STOP_WEEK = 7, STOP_TIDE = 8, STOP_CALENDAR = 9, STOP_SAT_EUROPE = 10, STOP_SAT = 11,
    STOP_MONTH = 12, STOP_CLOCK = 13, STOP_SPOTIFY = 14, STOP_SONOS = 15, STOP_ISS = 16, STOP_PICTURES = 17,
    STOP_ROAD = 18, STOP_ALARM = 19, STOP_AURORA = 20
} stop_kind_t;

/* The screens that are one for the display, not per location. */
static inline bool stop_is_global(int kind)
{
    return kind == STOP_OVERVIEW || kind == STOP_CALENDAR || kind == STOP_MONTH || kind == STOP_CLOCK ||
           kind == STOP_SPOTIFY || kind == STOP_SONOS || kind == STOP_SAT_EUROPE || kind == STOP_ISS ||
           kind == STOP_PICTURES || kind == STOP_ALARM;
}

/* Runtime settings (WiFi + locations), from NVS via the setup page or the
 * compiled-in defaults. Loaded once in app_main, into PSRAM. */
extern app_config_t *g_cfg;

/* Body and title fonts, at the sizes set on the setup page. */
extern const lv_font_t *g_font_body;
extern const lv_font_t *g_font_large;

/* Loading/error text, centred over whichever screen is shown. */
extern lv_obj_t *g_status_label;

/* Index of the screen on show (see main.c); switched from the LVGL task. */
extern volatile int g_view_index;

/* A FreeType font of the bundled Montserrat at `px`. */
const lv_font_t *load_font(uint8_t px, bool bold);

/* Take the adapter lock to show what was fetched for screen `for_view`;
 * false, without the lock, if the screen has moved on. Checked under the
 * lock, as taps switch screens from the LVGL task. */
bool lock_for_view(int for_view);

/* When some data was fetched, so a screen coming back can tell whether its
 * last data is still worth showing. */
typedef struct {
    bool valid;
    uint32_t tick; /* lv_tick_get() when fetched */
    time_t when;   /* wall clock when fetched, 0 if not synced yet */
} fetch_stamp_t;

static inline void stamp_now(fetch_stamp_t *st)
{
    const time_t now = time(NULL);
    st->valid = true;
    st->tick = lv_tick_get();
    st->when = (now > PLAUSIBLE_EPOCH_S) ? now : 0;
}

static inline bool stamp_fresh(const fetch_stamp_t *st, uint32_t max_ms)
{
    return st->valid && lv_tick_get() - st->tick < max_ms;
}

/* Failed fetches of one source: the first is tried again after a short wait
 * (the screen may have nothing to show yet), later ones only every
 * BACKOFF_MS, so a source that is down - or doesn't cover the place - isn't
 * asked every few seconds. */
#define BACKOFF_MS (5 * 60 * 1000)

typedef struct {
    fetch_stamp_t at; /* the last failure */
    uint8_t count;    /* failures in a row */
} backoff_t;

static inline void backoff_fail(backoff_t *b)
{
    stamp_now(&b->at);
    if (b->count < UINT8_MAX) {
        b->count++;
    }
}

static inline void backoff_ok(backoff_t *b)
{
    b->count = 0;
}

/* The wait after the last failure before asking again: `first_ms` after the
 * first, BACKOFF_MS after more. */
static inline uint32_t backoff_ms(const backoff_t *b, uint32_t first_ms)
{
    return b->count <= 1 ? first_ms : BACKOFF_MS;
}

/* Whether to hold off asking again yet. */
static inline bool backoff_waiting(const backoff_t *b, uint32_t first_ms)
{
    return b->count > 0 && stamp_fresh(&b->at, backoff_ms(b, first_ms));
}

/* Wake the weather task to poll the screen on show now, e.g. for data a
 * button on it asked for. Any task. */
void app_wake_poll(void);
/* An alarm rang (any task but LVGL's): light the display, as a touch does,
 * and show the alarm screen if it is one of the screens. */
void app_alarm_wake(void);

/* A full-screen, transparent container for one screen, hidden until shown. */
lv_obj_t *screen_root_create(lv_obj_t *screen);

/* The large 24-hour clock ("HH:MM:SS") at the top right of the departure
 * board and the weather screen: one label per character in cells of a fixed
 * width, so the digits don't shift as they change. */
#define BIG_CLOCK_CHARS 8
typedef struct {
    lv_obj_t *obj;
    lv_obj_t *ch[BIG_CLOCK_CHARS];
} big_clock_t;

/* Create `c` in `root`, top right, `margin` px from the right edge. */
void big_clock_create(big_clock_t *c, lv_obj_t *root, int margin);
/* Show the time `now`, or dashes until the clock is set; only characters
 * that changed are redrawn. */
void big_clock_set(big_clock_t *c, time_t now);

#endif
