/* Software watchdog: restart if the LVGL task (everything on screen) or the
 * weather task (all the fetching) stops making progress. A deadlock or a
 * call that never returns would otherwise leave the screen frozen on old
 * data for good: the task watchdog only logs here (ESP_TASK_WDT_PANIC is
 * off), and only notices busy loops, not a blocked task.
 *
 * It also watches the heap: a leak or fragmentation that leaves too little
 * memory for a minute restarts the device too, rather than leaving it to
 * fail in odd ways until the nightly restart - and the memory figures are
 * logged every hour, so a slow leak shows in the log long before that. */

#include <limits.h>
#include <stdatomic.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "app.h"
#include "watchdog.h"
#include "restart.h"

static const char *TAG = "watchdog";

#define WD_CHECK_S          10
#define WD_LVGL_MAX_S       60
/* The weather task beats before and after each screen's fetches, which
 * take a few minutes at most (15-20 s timeouts; the rain radar's hour of
 * images is the longest run), and between them waits 15 minutes at most
 * (the satellite screen). */
#define WD_WEATHER_MAX_S    (20 * 60)

/* Low memory, for WD_LOW_MEM_S on end: a fetch dips internal DRAM to about
 * 36 KB for a moment at worst, and WiFi's buffers start failing below a few
 * KB, or when no block of ~1.6 KB is left. PSRAM holds a few hundred KB of
 * cached screens beyond what is free with none (~600 KB now: the firmware
 * is run from PSRAM, so it costs as much as it grows); a forecast parse
 * needs ~350 KB of it. Memory a screen holds on purpose (wd_psram_held)
 * counts as free: it is given back before another screen's fetches. */
#define WD_LOW_INTERNAL     (16 * 1024)
#define WD_LOW_INTERNAL_BLK (4 * 1024)
#define WD_LOW_PSRAM        (300 * 1024)
#define WD_LOW_MEM_S        60
#define WD_MEM_LOG_S        3600

#define WD_TRIP_LVGL        0x57444c56u
#define WD_TRIP_WEATHER     0x57445754u
#define WD_TRIP_MEMORY      0x5744454du

/* The second (from beat_s) of each task's last sign of life; 0 = not
 * watched (the weather task sits in the setup portal indefinitely,
 * legitimately). 32 bits, so the timer task never reads one half written. */
static volatile uint32_t s_wd_lvgl_s;
static volatile uint32_t s_wd_weather_s;
/* Survives the restart, so the next boot can say why it happened. */
static RTC_NOINIT_ATTR uint32_t s_wd_tripped;
static const char *s_boot_trip; /* why the watchdog caused this boot, or NULL */

/* Seconds since boot, from 1. */
static uint32_t beat_s(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000000) + 1;
}

const char *wd_boot_trip(void)
{
    return s_boot_trip;
}

void wd_weather_beat(void)
{
    s_wd_weather_s = beat_s();
}

static void wd_lvgl_beat_cb(lv_timer_t *t)
{
    (void)t;
    s_wd_lvgl_s = beat_s();
}

/* The same for the setup page. */
static const char *trip_reason_no(uint32_t trip)
{
    switch (trip) {
    case WD_TRIP_LVGL:    return "skjermen hadde stanset";
    case WD_TRIP_WEATHER: return "hentingen hadde stanset";
    case WD_TRIP_MEMORY:  return "minnet var nesten brukt opp";
    default:              return NULL;
    }
}

static const char *trip_reason(uint32_t trip)
{
    switch (trip) {
    case WD_TRIP_LVGL:    return "the LVGL task had stalled";
    case WD_TRIP_WEATHER: return "the weather task had stalled";
    case WD_TRIP_MEMORY:  return "memory had run low";
    default:              return NULL;
    }
}

/* ESP-IDF's own lowest figure adds up each region's lowest, reached at
 * different times: 15 KB was said where 47 KB was the least there was. So
 * the sum is looked at after every allocation in internal RAM. */
static DRAM_ATTR atomic_uint s_internal_lowest = UINT_MAX;

/* Called by the heap (CONFIG_HEAP_USE_HOOKS), from any task or interrupt;
 * its header puts it in IRAM. */
void esp_heap_trace_alloc_hook(void *ptr, size_t size, uint32_t caps)
{
    if (ptr == NULL || !esp_ptr_internal(ptr)) {
        return;
    }
    const unsigned left = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    unsigned low = atomic_load(&s_internal_lowest);
    while (left < low && !atomic_compare_exchange_weak(&s_internal_lowest, &low, left)) {
    }
#ifdef CONFIG_MULTIDISPLAY_MEMTRACE
    extern void memtrace_alloc(void *ptr, size_t size, uint32_t left);
    memtrace_alloc(ptr, size, left);
#endif
}

size_t wd_internal_lowest(void)
{
    return atomic_load(&s_internal_lowest);
}

static void log_memory(const char *what)
{
    ESP_LOGI(TAG, "%s: internal %u free (lowest %u, largest block %u), PSRAM %u free (lowest %u)", what,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)wd_internal_lowest(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
}

static atomic_int s_psram_held;

void wd_psram_held(int delta)
{
    atomic_fetch_add(&s_psram_held, delta);
}

/* Whether memory is low right now. */
static bool memory_low(void)
{
    const int held = atomic_load(&s_psram_held);
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < WD_LOW_INTERNAL ||
           heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) < WD_LOW_INTERNAL_BLK ||
           heap_caps_get_free_size(MALLOC_CAP_SPIRAM) + (held > 0 ? (size_t)held : 0) < WD_LOW_PSRAM;
}

static void wd_check_cb(void *arg)
{
    (void)arg;
    static int low_checks, checks;
    const uint32_t now = beat_s();
    const uint32_t lvgl = s_wd_lvgl_s, weather = s_wd_weather_s;

    if (++checks * WD_CHECK_S >= WD_MEM_LOG_S) {
        checks = 0;
        log_memory("Memory");
    }
    low_checks = memory_low() ? low_checks + 1 : 0;

    if (lvgl != 0 && now - lvgl > WD_LVGL_MAX_S) {
        s_wd_tripped = WD_TRIP_LVGL;
    } else if (weather != 0 && now - weather > WD_WEATHER_MAX_S) {
        s_wd_tripped = WD_TRIP_WEATHER;
    } else if (low_checks * WD_CHECK_S >= WD_LOW_MEM_S) {
        s_wd_tripped = WD_TRIP_MEMORY;
        log_memory("Low memory");
    } else {
        return;
    }
    ESP_LOGE(TAG, "Watchdog: %s - restarting", trip_reason(s_wd_tripped));
    restart_device();
}

bool wd_caused_boot(void)
{
    return esp_reset_reason() == ESP_RST_SW && trip_reason(s_wd_tripped) != NULL;
}

/* Start watching, and report whether the watchdog caused this boot. */
void wd_start(void)
{
    const char *why = trip_reason(s_wd_tripped);
    if (esp_reset_reason() == ESP_RST_SW && why != NULL) {
        ESP_LOGW(TAG, "Restarted by the watchdog: %s", why);
        s_boot_trip = trip_reason_no(s_wd_tripped);
    }
    s_wd_tripped = 0;
    s_wd_lvgl_s = beat_s();
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        lv_timer_create(wd_lvgl_beat_cb, 1000, NULL);
        esp_lv_adapter_unlock();
    }
    const esp_timer_create_args_t args = { .callback = wd_check_cb, .name = "watchdog" };
    esp_timer_handle_t timer;
    ESP_ERROR_CHECK(esp_timer_create(&args, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, WD_CHECK_S * 1000000LL));
}
