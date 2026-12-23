/* The alarms: at most three, each starting a radio channel on a Sonos
 * speaker at a time of day, on chosen days of the week, every week or
 * every other week, at a set volume (components/alarm_sched.h).
 *
 * They are set on the page /alarmer, linked from the navigation page: a
 * form for each, and one for a new one while there is room. Saving writes
 * NVS at once; no restart. A form names the list's generation, so one
 * changed in another browser meanwhile is refused rather than the wrong
 * alarm changed.
 *
 * A task of their own rings them (alarm_task), dark or not, whatever screen
 * is on show and however long the weather task waits for a server: an alarm due since it last looked is started - the
 * room taken out of any group, so it plays alone, the volume set, then the
 * channel's own stream (not the update site's pausable copy, so an alarm
 * doesn't hang on the Pi). A start that fails is tried again for some
 * minutes. After a restart, alarms due in the last few minutes still ring;
 * the time last looked is kept over a restart (RTC memory), so none rings
 * twice - and with it a snooze, a start being tried again, a fade-in and
 * the ring on show, which go on after it. The nightly restart waits for
 * them (alarm_busy).
 *
 * A volume can rise from a start volume to the alarm's over a fade-in time
 * (set every few seconds). A ring lights the display
 * and shows the alarm screen with "Slumre" (nine minutes) and "Stopp". A
 * ring can be skipped ("Hopp over neste"), and all paused till a date.
 *
 * The screen lists them, each with the time, the days, the channel, the
 * room and the volume and when it next rings, and a button that tries the
 * channel at that volume in that room ("Test"), and stops it again
 * ("Stopp") - as after an alarm has rung. As on the music screens the
 * buttons are only drawn: the tap layer hands touches here (alarm_tap),
 * and the alarm task talks to the speakers. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_attr.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "alarm.h"
#include "alarm_sched.h"
#include "app.h"
#include "civil_time.h"
#include "form_util.h"
#include "sonos_client.h"
#include "theme.h"
#include "waveshare_rgb_lcd_port.h"
#include "wifi_provision.h"

static const char *TAG = "alarm";

#define AL_PAGE_MAX   (24 * 1024) /* PSRAM; three forms are about 12 KB */
#define AL_BODY_MAX   768
#define AL_CATCHUP_S  180              /* after a restart, alarms due this long ago still ring */
#define AL_RETRY_S    300              /* a start that failed tried again till this long after */
#define AL_RETRY_MS   20000
#define AL_PLAY_MS    (60 * 60 * 1000) /* "Stopp" shown this long after a start */
#define AL_POLL_MS    30000
#define AL_NOTE_MS    15000
#define AL_CMD_MS     15000            /* a tap not seen to in this long is dropped */
#define AL_RTC_MAGIC  0xA1A2B0C6u
#define AL_STACK      (10 * 1024)      /* PSRAM: the task neither writes flash nor maps it */
#define AL_ROUND_MS   15000            /* at least this often: the clock may be set meanwhile */
#define AL_FADE_STEP_S 3               /* a fade-in's volume set at most this often */
#define AL_FAIL_S     (12 * 3600)      /* an alarm that didn't start is shown so for this long */

/* The alarms, as saved. s_lock; s_gen counts the changes. */
static SemaphoreHandle_t s_lock;
static EXT_RAM_BSS_ATTR alarm_t s_al[ALARM_MAX];
static int s_n;
static volatile uint32_t s_gen = 1;
static volatile int32_t s_pause_day; /* alarm_pause_load(); 0 = none */

/* Ringing; the alarm task's. */
static time_t s_checked;            /* alarms due up to this have been seen to */
static time_t s_pending[ALARM_MAX]; /* due, not started yet; 0 = none */
static time_t s_retry_at[ALARM_MAX];
static uint32_t s_pending_gen;      /* the list s_pending is for */
static EXT_RAM_BSS_ATTR alarm_t s_pending_al[ALARM_MAX]; /* the alarm each is for */
static volatile bool s_want_rooms;  /* the page found no speakers: look for them */
/* A fade-in under way: the volume set from `from` to `to` over `dur` s. */
typedef struct {
    bool on;
    uint8_t from, to, last, fails;
    uint16_t dur;
    time_t t0, last_at;
    sonos_room_t room;
} fade_t;
static EXT_RAM_BSS_ATTR fade_t s_fade[ALARM_MAX];
/* What goes on after a restart; crc over the rest. An alarm is known again
 * by the CRC of its settings. */
typedef struct {
    uint32_t magic;
    int8_t ring; /* s_ring */
    int64_t checked, pending[ALARM_MAX];
    uint32_t id[ALARM_MAX];
    fade_t fade[ALARM_MAX];
    sonos_room_t ring_room;
    uint32_t crc;
} rtc_t;
RTC_NOINIT_ATTR static rtc_t s_rtc;
static bool s_restored;         /* s_pending and s_fade are from before a restart */
static volatile bool s_going;   /* alarm_busy() */
static TaskHandle_t s_task;

static uint32_t rtc_crc(const rtc_t *r)
{
    return esp_rom_crc32_le(0, (const uint8_t *)r, offsetof(rtc_t, crc));
}

static uint32_t alarm_id(const alarm_t *a)
{
    alarm_t x = *a;
    x.skip_at = 0;
    return esp_rom_crc32_le(0, (const uint8_t *)&x, sizeof(x));
}

/* Have the alarm task look now. Any task. */
static void wake(void)
{
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

static const char *const DAY_SHORT_HTML[7] = { "Man", "Tir", "Ons", "Tor", "Fre", "L&oslash;r", "S&oslash;n" };
static const char *const WDAY_NAME[7] = { "s\xC3\xB8ndag", "mandag", "tirsdag", "onsdag", "torsdag", "fredag",
                                          "l\xC3\xB8rdag" };
static const char *const MONTH[12] = { "januar", "februar", "mars", "april", "mai", "juni", "juli",
                                       "august", "september", "oktober", "november", "desember" };

static void restore(void);

void alarm_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_n = alarm_load(s_al);
    s_pause_day = alarm_pause_load();
    ESP_LOGI(TAG, "%d alarm(s)%s", s_n, s_pause_day ? ", paused" : "");
    sonos_client_init();
    restore();
}

/* A copy of the alarms; their count. */
static int copy_alarms(alarm_t *out, uint32_t *gen)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const int n = s_n;
    memcpy(out, s_al, sizeof(s_al));
    if (gen != NULL) {
        *gen = s_gen;
    }
    xSemaphoreGive(s_lock);
    return n;
}

static const sonos_radio_t *find_radio(const char *key)
{
    int count = 0;
    const sonos_radio_t *r = sonos_radios(&count);
    for (int i = 0; i < count; i++) {
        if (strcmp(r[i].key, key) == 0) {
            return &r[i];
        }
    }
    return NULL;
}

/* "i dag kl. 06:30", "i morgen kl. 06:30", "torsdag 10. desember kl. 06:30". */
static void when_text(time_t t, time_t now, char *out, size_t len)
{
    struct tm a, b;
    localtime_r(&t, &a);
    localtime_r(&now, &b);
    const time_t tomorrow_t = now + 86400;
    struct tm c;
    localtime_r(&tomorrow_t, &c);
    if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) {
        snprintf(out, len, "i dag kl. %02d:%02d", a.tm_hour, a.tm_min);
    } else if (a.tm_year == c.tm_year && a.tm_yday == c.tm_yday) {
        snprintf(out, len, "i morgen kl. %02d:%02d", a.tm_hour, a.tm_min);
    } else {
        snprintf(out, len, "%s %d. %s kl. %02d:%02d", WDAY_NAME[a.tm_wday], a.tm_mday, MONTH[a.tm_mon], a.tm_hour,
                 a.tm_min);
    }
}

/* --------------------------------------------------------------------------
 * The speakers (alarm task)
 * ------------------------------------------------------------------------ */

static EXT_RAM_BSS_ATTR sonos_room_t s_rooms[SONOS_ROOMS_MAX];

/* Start alarm `a`'s channel in its room, alone, at volume `vol`; the room
 * into *room. */
static esp_err_t start(const alarm_t *a, int vol, sonos_room_t *room)
{
    const sonos_radio_t *radio = find_radio(a->radio);
    if (radio == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    int n = 0;
    esp_err_t err = sonos_get_rooms(s_rooms, SONOS_ROOMS_MAX, &n);
    if (err != ESP_OK) {
        return err;
    }
    int r = -1;
    for (int i = 0; i < n && r < 0; i++) {
        r = strcmp(s_rooms[i].name, a->room) == 0 ? i : -1;
    }
    if (r < 0) {
        ESP_LOGW(TAG, "The alarm's room isn't among the %d found", n);
        return ESP_ERR_NOT_FOUND;
    }
    *room = s_rooms[r];
    bool grouped = strcmp(room->coord, room->uuid) != 0;
    for (int i = 0; i < n; i++) {
        grouped |= i != r && strcmp(s_rooms[i].coord, room->uuid) == 0;
    }
    if (grouped && (err = sonos_leave(room)) != ESP_OK) {
        return err;
    }
    snprintf(room->coord, sizeof(room->coord), "%s", room->uuid);
    /* The volume first, so it doesn't start loud. */
    if ((err = sonos_command(room, SONOS_VOLUME, vol)) != ESP_OK) {
        return err;
    }
    char art[SONOS_URL_MAX] = "", file[ALARM_RADIO_MAX + 8];
    snprintf(file, sizeof(file), "%s.jpg", radio->key);
    app_config_radio_url(g_cfg->ota_url, file, art, sizeof(art));
    err = sonos_play_radio(room, radio, art, "");
    if (err == ESP_OK) {
        sonos_command(room, SONOS_VOLUME, vol); /* a radio started may bring the room's own */
    }
    return err;
}

/* What plays after a start (the screen's "Stopp"): adapter lock. */
typedef struct {
    bool on;
    uint32_t tick;
    sonos_room_t room;
} playing_t;
static EXT_RAM_BSS_ATTR playing_t s_play[ALARM_MAX];
static int s_ring = -1;                /* the alarm whose ring is shown with Slumre and Stopp */
static time_t s_snooze_at[ALARM_MAX];  /* snoozed: rings again at this */
static char s_note[128];
static uint32_t s_note_tick;
/* An alarm that gave up starting: when it was due, and why (adapter lock). */
static time_t s_fail_at[ALARM_MAX];
static EXT_RAM_BSS_ATTR char s_fail_why[ALARM_MAX][96];
static void show(void);
static lv_obj_t *s_root; /* the alarm screen, NULL if it isn't shown */

/* What was under way before a restart (alarm_init: no other task yet). */
static void restore(void)
{
    if (s_rtc.magic != AL_RTC_MAGIC || s_rtc.crc != rtc_crc(&s_rtc)) {
        memset(&s_rtc, 0, sizeof(s_rtc));
        return;
    }
    s_checked = (time_t)s_rtc.checked;
    s_restored = true;
    memcpy(s_pending_al, s_al, sizeof(s_pending_al));
    s_pending_gen = s_gen;
    for (int i = 0; i < s_n; i++) {
        if (s_rtc.id[i] != alarm_id(&s_al[i])) {
            continue; /* changed: by a backup restored, say */
        }
        s_pending[i] = (time_t)s_rtc.pending[i];
        s_fade[i] = s_rtc.fade[i];
        if (s_rtc.ring == i) {
            s_play[i] = (playing_t){ .on = true, .room = s_rtc.ring_room };
            s_ring = g_cfg->al_show ? i : -1;
        }
    }
}

/* The clock known after a restart: what is too long ago dropped. */
static void restored_check(time_t now)
{
    const bool old = s_checked > now || now - s_checked >= 3600;
    if (old) {
        s_checked = now - AL_CATCHUP_S;
    }
    for (int i = 0; i < ALARM_MAX; i++) {
        if (s_pending[i] != 0 && (now - s_pending[i] >= AL_RETRY_S || s_pending[i] - now > ALARM_SNOOZE_S)) {
            s_pending[i] = 0;
        }
        s_retry_at[i] = s_pending[i] > now ? s_pending[i] : 0; /* snoozed: not before then */
        if (s_fade[i].on && (s_fade[i].t0 > now || now - s_fade[i].t0 > s_fade[i].dur + 60)) {
            s_fade[i].on = false;
        }
        if (s_pending[i] != 0 || s_fade[i].on) {
            ESP_LOGI(TAG, "Alarm %d goes on after the restart: %s", i + 1,
                     s_pending[i] > now ? "snoozed" : s_pending[i] ? "being started" : "fading in");
        }
    }
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        for (int i = 0; i < ALARM_MAX; i++) {
            s_snooze_at[i] = s_pending[i] > now ? s_pending[i] : 0;
            s_play[i].on &= !old; /* the ring on show */
        }
        show();
        esp_lv_adapter_unlock();
    }
}

/* What is under way, into RTC memory, and whether anything is. */
static void keep(const alarm_t *al, int n)
{
    static EXT_RAM_BSS_ATTR rtc_t r;
    memset(&r, 0, sizeof(r));
    r.magic = AL_RTC_MAGIC;
    r.checked = s_checked;
    r.ring = -1;
    bool going = false;
    for (int i = 0; i < n; i++) {
        r.id[i] = alarm_id(&al[i]);
        r.pending[i] = s_pending[i];
        r.fade[i] = s_fade[i];
        going |= s_pending[i] != 0 || s_fade[i].on;
    }
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        if (s_ring >= 0 && s_play[s_ring].on) {
            r.ring = (int8_t)s_ring;
            r.ring_room = s_play[s_ring].room;
            going = true;
        }
        esp_lv_adapter_unlock();
    }
    r.crc = rtc_crc(&r);
    memcpy(&s_rtc, &r, sizeof(r));
    s_going = going;
}

bool alarm_busy(void)
{
    return s_going;
}

/* Why a start failed, for the screen. */
static void err_text(esp_err_t err, const alarm_t *a, char *out, size_t len)
{
    if (err == ESP_ERR_NOT_FOUND) {
        snprintf(out, len, "Fant ikke h\xC3\xB8yttaleren %.48s.", a->room);
    } else if (err == ESP_ERR_INVALID_ARG) {
        snprintf(out, len, "Kjenner ikke radiokanalen.");
    } else {
        snprintf(out, len, "Fikk ikke kontakt med Sonos.");
    }
}

static void note_err(esp_err_t err, const alarm_t *a)
{
    err_text(err, a, s_note, sizeof(s_note));
    s_note_tick = lv_tick_get();
}

/* Alarm i, due at `due`, gave up starting (alarm task): said on its card
 * for AL_FAIL_S, and the display lit on the alarm screen, so a sleeper
 * waking later sees why there was no radio. */
static void failed(int i, time_t due, esp_err_t err, const alarm_t *a)
{
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        s_fail_at[i] = due;
        err_text(err, a, s_fail_why[i], sizeof(s_fail_why[i]));
        show();
        esp_lv_adapter_unlock();
    }
    app_alarm_wake();
}

/* An alarm rang (alarm task): its Stopp, and its ring shown on a lit
 * alarm screen. */
static void started(int i, const sonos_room_t *room)
{
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        s_play[i] = (playing_t){ .on = true, .tick = lv_tick_get(), .room = *room };
        s_snooze_at[i] = 0;
        s_fail_at[i] = 0;
        /* Without an alarm screen there is no panel to take away again. */
        s_ring = s_root != NULL ? i : -1;
        s_note[0] = '\0';
        show();
        esp_lv_adapter_unlock();
    }
    app_alarm_wake();
}

static void fade_start(int i, const alarm_t *a, const sonos_room_t *room, time_t now)
{
    if (a->fade_s == 0 || a->vol_start == a->volume) {
        s_fade[i].on = false;
        return;
    }
    s_fade[i] = (fade_t){ .on = true, .from = a->vol_start, .to = a->volume, .last = a->vol_start,
                          .dur = a->fade_s, .t0 = now, .last_at = now, .room = *room };
}

/* The fade-ins' next volume, every AL_FADE_STEP_S; whether one was set. */
static bool fade_step(time_t now)
{
    bool used = false;
    for (int i = 0; i < ALARM_MAX; i++) {
        fade_t *f = &s_fade[i];
        if (!f->on || now - f->last_at < AL_FADE_STEP_S) {
            continue;
        }
        const int64_t gone = now - f->t0;
        const int v = gone >= f->dur ? f->to : f->from + (int)((f->to - f->from) * gone / f->dur);
        if (v != f->last) {
            used = true;
            const esp_err_t err = sonos_command(&f->room, SONOS_VOLUME, v);
            if (err == ESP_OK) {
                f->last = (uint8_t)v;
                f->fails = 0;
            } else {
                f->fails++;
                ESP_LOGW(TAG, "Alarm %d: volume %d not set: %s", i + 1, v, esp_err_to_name(err));
            }
        }
        f->last_at = now;
        if (gone >= f->dur && f->last == f->to) {
            ESP_LOGI(TAG, "Alarm %d: at volume %u", i + 1, f->to);
            f->on = false;
        } else if (f->fails >= 3 || gone >= f->dur + 60) {
            /* The speaker gone, say: each try could hold the task up. */
            ESP_LOGW(TAG, "Alarm %d: fade-in given up at volume %u", i + 1, f->last);
            f->on = false;
        }
    }
    return used;
}

/* Whether a and b are the same alarm, but for a skip set or taken away. */
static bool same_alarm(const alarm_t *a, const alarm_t *b)
{
    alarm_t x = *a, y = *b;
    x.skip_at = y.skip_at = 0;
    return memcmp(&x, &y, sizeof(x)) == 0;
}

/* Alarm task: s_pending and s_fade (by the list's place) brought to the
 * list `al` of generation `gen`. Those pending or fading are kept with
 * their alarm where it is still there unchanged (by content: its place may
 * have moved), dropped where it was changed or deleted - s_checked has
 * passed their time, so they wouldn't be found again. A snooze dropped
 * goes from the screen too. */
static void pending_sync(const alarm_t *al, int n, uint32_t gen)
{
    if (gen == s_pending_gen) {
        return;
    }
    time_t pend[ALARM_MAX] = { 0 }, retry[ALARM_MAX] = { 0 };
    static EXT_RAM_BSS_ATTR fade_t fades[ALARM_MAX];
    static EXT_RAM_BSS_ATTR alarm_t old_al[ALARM_MAX]; /* the list before */
    memcpy(old_al, s_pending_al, sizeof(old_al));
    memset(fades, 0, sizeof(fades));
    for (int j = 0; j < ALARM_MAX; j++) {
        for (int i = 0; (s_pending[j] != 0 || s_fade[j].on) && i < n; i++) {
            if (pend[i] == 0 && !fades[i].on && same_alarm(&al[i], &s_pending_al[j])) {
                pend[i] = s_pending[j];
                retry[i] = s_retry_at[j];
                fades[i] = s_fade[j];
                break;
            }
        }
    }
    memcpy(s_pending, pend, sizeof(pend));
    memcpy(s_retry_at, retry, sizeof(retry));
    memcpy(s_fade, fades, sizeof(fades));
    memcpy(s_pending_al, al, sizeof(s_pending_al));
    s_pending_gen = gen;
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        /* A failure note goes with its alarm (by content, as above). */
        time_t fail[ALARM_MAX] = { 0 };
        static EXT_RAM_BSS_ATTR char why[ALARM_MAX][sizeof(s_fail_why[0])];
        for (int j = 0; j < ALARM_MAX; j++) {
            for (int i = 0; s_fail_at[j] != 0 && i < n; i++) {
                if (fail[i] == 0 && same_alarm(&al[i], &old_al[j])) {
                    fail[i] = s_fail_at[j];
                    memcpy(why[i], s_fail_why[j], sizeof(why[i]));
                    break;
                }
            }
        }
        memcpy(s_fail_at, fail, sizeof(fail));
        memcpy(s_fail_why, why, sizeof(why));
        for (int i = 0; i < ALARM_MAX; i++) {
            if (s_snooze_at[i] != 0 && s_pending[i] == 0) {
                s_snooze_at[i] = 0;
            }
        }
        show();
        esp_lv_adapter_unlock();
    }
}

/* Every round: start the alarms that are due (with the screen dark too),
 * and step the fade-ins. */
static void service(void)
{
    const time_t now = time(NULL);
    if (now < PLAUSIBLE_EPOCH_S || s_lock == NULL) {
        return;
    }
    if (s_restored) {
        s_restored = false;
        restored_check(now);
    } else if (s_checked == 0) {
        s_checked = now - AL_CATCHUP_S;
    }
    static EXT_RAM_BSS_ATTR alarm_t al[ALARM_MAX]; /* the alarm task's */
    uint32_t gen;
    const int n = copy_alarms(al, &gen);
    pending_sync(al, n, gen);
    for (int i = 0; i < n; i++) {
        const time_t due = s_pending[i] ? 0 : alarm_next(&al[i], s_checked);
        if (due != 0 && due <= now && alarm_left_out(&al[i], due, s_pause_day)) {
            ESP_LOGI(TAG, "Alarm %d (%02u:%02u) left out: %s", i + 1, al[i].hour, al[i].minute,
                     al[i].skip_at == (uint32_t)due ? "skipped" : "paused");
        } else if (due != 0 && due <= now) {
            ESP_LOGI(TAG, "Alarm %d (%02u:%02u) rings: %s at %u%%", i + 1, al[i].hour, al[i].minute,
                     al[i].radio, al[i].volume);
            s_pending[i] = due;
            s_retry_at[i] = 0;
            s_pending_al[i] = al[i];
        }
    }
    s_checked = now;
    keep(al, n); /* before the speakers: a restart meanwhile starts them again */

    bool used = false;
    for (int i = 0; i < n; i++) {
        if (s_pending[i] == 0 || now < s_retry_at[i]) {
            continue;
        }
        sonos_room_t room;
        used = true;
        const esp_err_t err = start(&al[i], al[i].fade_s ? al[i].vol_start : al[i].volume, &room);
        if (err == ESP_OK) {
            s_pending[i] = 0;
            fade_start(i, &al[i], &room, now);
            started(i, &room);
        } else if (now - s_pending[i] >= AL_RETRY_S) {
            ESP_LOGE(TAG, "Alarm %d not started: %s; given up", i + 1, esp_err_to_name(err));
            failed(i, s_pending[i], err, &al[i]);
            s_pending[i] = 0;
        } else {
            ESP_LOGW(TAG, "Alarm %d not started: %s; trying again", i + 1, esp_err_to_name(err));
            s_retry_at[i] = now + AL_RETRY_MS / 1000;
        }
    }
    used |= fade_step(now);
    if (s_want_rooms) {
        s_want_rooms = false;
        int count = 0;
        used = true;
        const esp_err_t err = sonos_get_rooms(s_rooms, SONOS_ROOMS_MAX, &count);
        ESP_LOGI(TAG, "Looked for speakers for the page: %d room(s) (%s)", count, esp_err_to_name(err));
    }
    if (used) {
        sonos_client_release();
        keep(al, n);
    }
}

/* The ms till service() has something to do. */
static uint32_t next_ms(void)
{
    const time_t now = time(NULL);
    if (now < PLAUSIBLE_EPOCH_S || s_lock == NULL) {
        return UINT32_MAX;
    }
    alarm_t al[ALARM_MAX];
    const int n = copy_alarms(al, NULL);
    int64_t best = INT64_MAX;
    for (int i = 0; i < n; i++) {
        const time_t next = s_pending[i] ? s_retry_at[i] : alarm_next_ring(&al[i], now, s_pause_day);
        if (next != 0 && next - now < best) {
            best = next - now;
        }
    }
    for (int i = 0; i < ALARM_MAX; i++) {
        if (s_fade[i].on) {
            const int64_t step = s_fade[i].last_at + AL_FADE_STEP_S - now;
            best = step < best ? step : best;
        }
    }
    if (s_want_rooms) {
        best = 0;
    }
    if (best == INT64_MAX) {
        return UINT32_MAX;
    }
    best = best < 0 ? 0 : best;
    return best > 24 * 3600 ? 24 * 3600 * 1000u : (uint32_t)best * 1000u + 300; /* just past the second */
}

/* --------------------------------------------------------------------------
 * The screen
 * ------------------------------------------------------------------------ */

#define AL_X      12
#define AL_TOP    68
#define AL_CARD_W (BOARD_LCD_H_RES - 2 * AL_X)
#define AL_CARD_H 126
#define AL_GAP    10
#define AL_BTN_W  150
#define AL_BTN_H  78
#define AL_BTN_X  (AL_CARD_W - 16 - AL_BTN_W) /* in the card */
#define AL_TEXT_X 196
#define AL_TAP_PAD 10
/* The ring: a panel over the cards with two big buttons. */
#define AL_RING_Y   64
#define AL_RBTN_Y   (AL_RING_Y + 216)
#define AL_RBTN_W   340
#define AL_RBTN_H   124
#define AL_RBTN_X1  40
#define AL_RBTN_X2  (BOARD_LCD_H_RES - 40 - AL_RBTN_W)

typedef struct {
    lv_obj_t *card, *time, *days, *what, *vol, *next, *btn, *btn_label;
} card_t;

static lv_obj_t *s_empty, *s_note_label, *s_pause_label;
static lv_obj_t *s_ring_panel, *s_ring_time, *s_ring_what, *s_ring_vol;
static card_t s_card[ALARM_MAX];
static lv_color_t s_muted; /* the cards' "Neste" line */
static big_clock_t s_clock;
/* Under the adapter lock: the buttons pressed, for the alarm task. */
typedef enum { CMD_NONE, CMD_TEST, CMD_STOP, CMD_SNOOZE } cmd_t;
static cmd_t s_cmd[ALARM_MAX];
static bool s_busy[ALARM_MAX]; /* a command on its way */
static uint32_t s_cmd_tick[ALARM_MAX];

/* Drop the taps not seen to (adapter lock held): they would otherwise wait
 * for the screen and play the radio when it is next shown. */
static void drop_cmds(void)
{
    memset(s_cmd, 0, sizeof(s_cmd));
    memset(s_busy, 0, sizeof(s_busy));
}

static void clock_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!lv_obj_has_flag(s_root, LV_OBJ_FLAG_HIDDEN)) {
        big_clock_set(&s_clock, time(NULL));
    }
}

static lv_obj_t *ring_button(lv_obj_t *parent, int x, const char *text, lv_palette_t colour)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_pos(b, x, AL_RBTN_Y - AL_RING_Y);
    lv_obj_set_size(b, AL_RBTN_W, AL_RBTN_H);
    lv_obj_set_style_radius(b, AL_RBTN_H / 2, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, lv_palette_main(colour), 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_obj_set_style_text_font(l, g_font_large, 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

static lv_obj_t *line(lv_obj_t *parent, int w)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_width(l, w);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(l, lv_font_get_line_height(lv_obj_get_style_text_font(l, LV_PART_MAIN))); /* one line */
    lv_label_set_text(l, "");
    return l;
}

lv_obj_t *alarm_build(lv_obj_t *screen)
{
    s_root = screen_root_create(screen);
    lv_obj_t *title = lv_label_create(s_root);
    lv_obj_set_style_text_font(title, g_font_large, 0);
    lv_obj_set_pos(title, AL_X, 4);
    lv_label_set_text(title, "Alarmer");
    big_clock_create(&s_clock, s_root, AL_X);

    s_note_label = lv_label_create(s_root);
    lv_obj_set_pos(s_note_label, 200, 18);
    lv_obj_set_width(s_note_label, 330);
    lv_label_set_long_mode(s_note_label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_color(s_note_label, lv_palette_main(LV_PALETTE_RED), 0);
    lv_label_set_text(s_note_label, "");

    const lv_font_t *big = load_font(56, true);
    const lv_color_t muted = theme_color(0x9AA7B2, 0x5A6875);
    for (int i = 0; i < ALARM_MAX; i++) {
        card_t *c = &s_card[i];
        c->card = lv_obj_create(s_root);
        lv_obj_remove_style_all(c->card);
        lv_obj_set_pos(c->card, AL_X, AL_TOP + i * (AL_CARD_H + AL_GAP));
        lv_obj_set_size(c->card, AL_CARD_W, AL_CARD_H);
        lv_obj_set_style_radius(c->card, 12, 0);
        lv_obj_set_style_bg_opa(c->card, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(c->card, theme_color(0x262D33, 0xEEF1F4), 0);
        lv_obj_clear_flag(c->card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

        c->time = lv_label_create(c->card);
        lv_obj_set_style_text_font(c->time, big != NULL ? big : g_font_large, 0);
        lv_obj_align(c->time, LV_ALIGN_LEFT_MID, 20, 0);

        lv_obj_t *col = lv_obj_create(c->card);
        lv_obj_remove_style_all(col);
        lv_obj_set_pos(col, AL_TEXT_X, 0);
        lv_obj_set_size(col, AL_BTN_X - AL_TEXT_X - 12, AL_CARD_H);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(col, 2, 0);
        lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        const int w = AL_BTN_X - AL_TEXT_X - 12;
        c->days = line(col, w);
        c->what = line(col, w);
        c->vol = line(col, w);
        c->next = line(col, w);
        lv_obj_set_style_text_color(c->next, muted, 0);
        s_muted = muted;

        c->btn = lv_obj_create(c->card);
        lv_obj_remove_style_all(c->btn);
        lv_obj_set_pos(c->btn, AL_BTN_X, (AL_CARD_H - AL_BTN_H) / 2);
        lv_obj_set_size(c->btn, AL_BTN_W, AL_BTN_H);
        lv_obj_set_style_radius(c->btn, AL_BTN_H / 2, 0);
        lv_obj_set_style_bg_opa(c->btn, LV_OPA_COVER, 0);
        lv_obj_clear_flag(c->btn, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        c->btn_label = lv_label_create(c->btn);
        lv_obj_set_style_text_color(c->btn_label, lv_color_white(), 0);
        lv_obj_set_style_text_font(c->btn_label, g_font_large, 0);
        lv_obj_center(c->btn_label);
        lv_obj_add_flag(c->card, LV_OBJ_FLAG_HIDDEN);
    }

    s_empty = lv_label_create(s_root);
    lv_obj_set_width(s_empty, 600);
    lv_obj_set_style_text_align(s_empty, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_empty, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(s_empty, LV_ALIGN_CENTER, 0, 20);
    lv_label_set_text(s_empty, "Ingen alarmer enn\xC3\xA5.\n\nLegg dem til under Alarmer p\xC3\xA5 skjermens "
                               "nettside (navigasjonssiden).");
    lv_obj_add_flag(s_empty, LV_OBJ_FLAG_HIDDEN);

    s_pause_label = lv_label_create(s_root);
    lv_obj_set_pos(s_pause_label, 200, 42);
    lv_obj_set_width(s_pause_label, 330);
    lv_label_set_long_mode(s_pause_label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_color(s_pause_label, muted, 0);
    lv_label_set_text(s_pause_label, "");

    s_ring_panel = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_ring_panel);
    lv_obj_set_pos(s_ring_panel, 0, AL_RING_Y);
    lv_obj_set_size(s_ring_panel, BOARD_LCD_H_RES, BOARD_LCD_V_RES - AL_RING_Y);
    lv_obj_set_style_bg_opa(s_ring_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_ring_panel, theme_color(0x1B2126, 0xF7F7F7), 0);
    lv_obj_clear_flag(s_ring_panel, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    s_ring_time = lv_label_create(s_ring_panel);
    lv_obj_set_style_text_font(s_ring_time, big != NULL ? big : g_font_large, 0);
    lv_obj_align(s_ring_time, LV_ALIGN_TOP_MID, 0, 24);
    s_ring_what = lv_label_create(s_ring_panel);
    lv_obj_set_width(s_ring_what, BOARD_LCD_H_RES - 80);
    lv_obj_set_style_text_align(s_ring_what, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_ring_what, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_ring_what, g_font_large, 0);
    lv_obj_align(s_ring_what, LV_ALIGN_TOP_MID, 0, 104);
    s_ring_vol = lv_label_create(s_ring_panel);
    lv_obj_set_style_text_color(s_ring_vol, muted, 0);
    lv_obj_align(s_ring_vol, LV_ALIGN_TOP_MID, 0, 152);
    ring_button(s_ring_panel, AL_RBTN_X1, "Slumre 9 min", LV_PALETTE_BLUE);
    ring_button(s_ring_panel, AL_RBTN_X2, "Stopp", LV_PALETTE_RED);
    lv_obj_add_flag(s_ring_panel, LV_OBJ_FLAG_HIDDEN);
    lv_timer_create(clock_timer_cb, 1000, NULL);
    return s_root;
}

/* "volum 30", or "volum 5 til 30 over 10 minutter". */
static void volume_text(const alarm_t *a, char *out, size_t len)
{
    if (a->fade_s == 0 || a->vol_start == a->volume) {
        snprintf(out, len, "volum %u", a->volume);
    } else if (a->fade_s < 60) {
        snprintf(out, len, "volum %u til %u over %u sekunder", a->vol_start, a->volume, a->fade_s);
    } else {
        snprintf(out, len, "volum %u til %u over %u minutt%s", a->vol_start, a->volume, a->fade_s / 60,
                 a->fade_s < 120 ? "" : "er");
    }
}

/* Fill the cards from the alarms (adapter lock held). */
static void show(void)
{
    if (s_root == NULL) {
        return;
    }
    alarm_t al[ALARM_MAX];
    const int n = copy_alarms(al, NULL);
    const time_t now = time(NULL);
    const uint32_t tick = lv_tick_get();
    const int32_t pause = s_pause_day;
    for (int i = 0; i < ALARM_MAX; i++) {
        card_t *c = &s_card[i];
        if (i >= n) {
            lv_obj_add_flag(c->card, LV_OBJ_FLAG_HIDDEN);
            s_play[i].on = false;
            s_snooze_at[i] = 0;
            s_fail_at[i] = 0;
            continue;
        }
        if (s_snooze_at[i] != 0 && now > s_snooze_at[i] + AL_RETRY_S) {
            s_snooze_at[i] = 0; /* rung again, or given up */
        }
        const alarm_t *a = &al[i];
        lv_obj_clear_flag(c->card, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text_fmt(c->time, "%02u:%02u", a->hour, a->minute);
        char days[48];
        alarm_days_text(a->days, days, sizeof(days));
        days[0] = (char)(days[0] >= 'a' && days[0] <= 'z' ? days[0] - 'a' + 'A' : days[0]);
        lv_label_set_text_fmt(c->days, "%s%s", days, a->every == 2 ? ", annenhver uke" : "");
        const sonos_radio_t *r = find_radio(a->radio);
        char vol[40];
        volume_text(a, vol, sizeof(vol));
        lv_label_set_text_fmt(c->what, "%s p\xC3\xA5 %s", r != NULL ? r->name : a->radio, a->room);
        vol[0] = (char)(vol[0] - 'a' + 'A');
        lv_label_set_text(c->vol, vol);
        if (s_fail_at[i] != 0 && (now < s_fail_at[i] || now - s_fail_at[i] > AL_FAIL_S)) {
            s_fail_at[i] = 0;
        }
        lv_obj_set_style_text_color(c->next, s_fail_at[i] != 0 ? lv_palette_main(LV_PALETTE_RED) : s_muted, 0);
        if (s_fail_at[i] != 0 && s_snooze_at[i] == 0) {
            char hm[8];
            struct tm lt;
            localtime_r(&s_fail_at[i], &lt);
            snprintf(hm, sizeof(hm), "%02d:%02d", lt.tm_hour, lt.tm_min);
            lv_label_set_text_fmt(c->next, "Startet ikke %s: %s", hm, s_fail_why[i]);
        } else if (s_snooze_at[i] != 0) {
            char hm[8];
            struct tm lt;
            localtime_r(&s_snooze_at[i], &lt);
            snprintf(hm, sizeof(hm), "%02d:%02d", lt.tm_hour, lt.tm_min);
            lv_label_set_text_fmt(c->next, "Slumrer til %s", hm);
        } else if (!a->on) {
            lv_label_set_text(c->next, "Av");
        } else if (now < PLAUSIBLE_EPOCH_S) {
            lv_label_set_text(c->next, "Venter p\xC3\xA5 klokken");
        } else {
            char when[64];
            const time_t next = alarm_next_ring(a, now, pause);
            when_text(next, now, when, sizeof(when));
            const bool skips = a->skip_at != 0 && (time_t)a->skip_at > now;
            lv_label_set_text_fmt(c->next, "Neste: %s%s", next != 0 ? when : "aldri", skips ? " (hopper over en)" : "");
        }
        lv_obj_set_style_opa(c->time, a->on ? LV_OPA_COVER : LV_OPA_50, 0);
        lv_obj_set_style_opa(c->days, a->on ? LV_OPA_COVER : LV_OPA_50, 0);
        lv_obj_set_style_opa(c->what, a->on ? LV_OPA_COVER : LV_OPA_50, 0);
        lv_obj_set_style_opa(c->vol, a->on ? LV_OPA_COVER : LV_OPA_50, 0);
        if (s_play[i].on && tick - s_play[i].tick >= AL_PLAY_MS) {
            s_play[i].on = false;
        }
        const bool stop = s_play[i].on || s_snooze_at[i] != 0;
        lv_label_set_text(c->btn_label, s_busy[i] ? "..." : stop ? "Stopp" : "Test");
        lv_obj_set_style_bg_color(c->btn, lv_palette_main(stop ? LV_PALETTE_RED : LV_PALETTE_BLUE), 0);
    }
    if (n == 0) {
        lv_obj_clear_flag(s_empty, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_empty, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_note[0] && tick - s_note_tick >= AL_NOTE_MS) {
        s_note[0] = '\0';
    }
    lv_label_set_text(s_note_label, s_note);
    if (pause > 0 && pause >= alarm_day_of(now)) {
        int y, m, d;
        civil_from_days(pause, &y, &m, &d);
        lv_label_set_text_fmt(s_pause_label, "Pause til og med %d. %s", d, MONTH[(m - 1) % 12]);
    } else {
        lv_label_set_text(s_pause_label, "");
    }

    /* The ring, while its alarm plays. */
    if (s_ring >= 0 && (s_ring >= n || !s_play[s_ring].on)) {
        s_ring = -1;
    }
    if (s_ring >= 0) {
        const alarm_t *a = &al[s_ring];
        const sonos_radio_t *r = find_radio(a->radio);
        char vol[40];
        volume_text(a, vol, sizeof(vol));
        lv_label_set_text_fmt(s_ring_time, "%02u:%02u", a->hour, a->minute);
        lv_label_set_text_fmt(s_ring_what, "%s p\xC3\xA5 %s", r != NULL ? r->name : a->radio, a->room);
        vol[0] = (char)(vol[0] - 'a' + 'A');
        lv_label_set_text(s_ring_vol, vol);
        lv_obj_clear_flag(s_ring_panel, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_ring_panel, LV_OBJ_FLAG_HIDDEN);
    }
}

void alarm_enter(void)
{
    drop_cmds(); /* from an earlier visit */
    big_clock_set(&s_clock, time(NULL));
    lv_label_set_text(g_status_label, "");
    show();
}

static bool in_box(int x, int y, int bx, int by, int w, int h)
{
    return x >= bx - AL_TAP_PAD && x < bx + w + AL_TAP_PAD && y >= by - AL_TAP_PAD && y < by + h + AL_TAP_PAD;
}

bool alarm_ringing(void)
{
    return s_ring >= 0;
}

bool alarm_tap(int x, int y)
{
    if (!lv_obj_has_flag(s_ring_panel, LV_OBJ_FLAG_HIDDEN)) {
        const int i = s_ring;
        const bool snooze = in_box(x, y, AL_RBTN_X1, AL_RBTN_Y, AL_RBTN_W, AL_RBTN_H);
        if (i >= 0 && !s_busy[i] && (snooze || in_box(x, y, AL_RBTN_X2, AL_RBTN_Y, AL_RBTN_W, AL_RBTN_H))) {
            s_cmd[i] = snooze ? CMD_SNOOZE : CMD_STOP;
            s_cmd_tick[i] = lv_tick_get();
            s_busy[i] = true;
            s_ring = -1; /* the panel away at once */
            show();
            wake();
        }
        if (i >= 0 && s_ring == i) { /* beside the buttons: the panel away, the radio left playing */
            s_ring = -1;
            show();
        }
        return true;
    }
    for (int i = 0; i < ALARM_MAX; i++) {
        if (lv_obj_has_flag(s_card[i].card, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        const int bx = AL_X + AL_BTN_X, by = AL_TOP + i * (AL_CARD_H + AL_GAP) + (AL_CARD_H - AL_BTN_H) / 2;
        if (x >= bx - AL_TAP_PAD && x < bx + AL_BTN_W + AL_TAP_PAD && y >= by - AL_TAP_PAD &&
            y < by + AL_BTN_H + AL_TAP_PAD) {
            if (!s_busy[i]) {
                s_cmd[i] = s_play[i].on || s_snooze_at[i] != 0 ? CMD_STOP : CMD_TEST;
                s_cmd_tick[i] = lv_tick_get();
                s_busy[i] = true;
                show();
                wake();
            }
            return true;
        }
    }
    return false;
}

/* The buttons pressed, seen to; and whether the ring on show was stopped
 * elsewhere, asked every AL_POLL_MS. */
static void commands(void)
{
    cmd_t cmds[ALARM_MAX];
    static EXT_RAM_BSS_ATTR playing_t play[ALARM_MAX]; /* the alarm task's */
    if (esp_lv_adapter_lock(-1) != ESP_OK) {
        return;
    }
    const uint32_t tick = lv_tick_get();
    for (int i = 0; i < ALARM_MAX; i++) {
        if (s_cmd[i] != CMD_NONE && tick - s_cmd_tick[i] >= AL_CMD_MS) {
            ESP_LOGW(TAG, "Alarm %d: a tap %lu ms old dropped", i + 1, (unsigned long)(tick - s_cmd_tick[i]));
            s_cmd[i] = CMD_NONE;
            s_busy[i] = false;
        }
    }
    memcpy(cmds, s_cmd, sizeof(cmds));
    memcpy(play, s_play, sizeof(play));
    memset(s_cmd, 0, sizeof(s_cmd));
    const int ring = s_ring;
    esp_lv_adapter_unlock();

    static EXT_RAM_BSS_ATTR alarm_t al[ALARM_MAX];
    uint32_t gen;
    const int n = copy_alarms(al, &gen);
    pending_sync(al, n, gen); /* s_pending by this list's places */
    const time_t now = time(NULL);
    bool used = false;
    for (int i = 0; i < ALARM_MAX; i++) {
        if (cmds[i] == CMD_NONE) {
            continue;
        }
        used = true;
        esp_err_t err = ESP_ERR_INVALID_STATE;
        sonos_room_t room;
        time_t snooze = 0;
        if (cmds[i] == CMD_STOP || cmds[i] == CMD_SNOOZE) {
            s_fade[i].on = false;
            s_pending[i] = 0; /* a snooze, or a start tried again */
            err = ESP_OK;
            if (play[i].on) { /* else deleted or timed out meanwhile: nothing of ours to stop */
                err = sonos_command(&play[i].room, SONOS_STOP, 0);
                ESP_LOGI(TAG, "Alarm %d %s: %s", i + 1, cmds[i] == CMD_SNOOZE ? "snoozed" : "stopped",
                         esp_err_to_name(err));
            }
            if (cmds[i] == CMD_SNOOZE && i < n) {
                /* Rung again as one due then (service). */
                snooze = now + ALARM_SNOOZE_S;
                s_pending[i] = snooze;
                s_retry_at[i] = snooze;
                s_pending_al[i] = al[i];
            }
        } else if (i < n) {
            err = start(&al[i], al[i].volume, &room); /* the test: at the volume it ends at */
            ESP_LOGI(TAG, "Alarm %d tried: %s", i + 1, esp_err_to_name(err));
        }
        if (esp_lv_adapter_lock(-1) == ESP_OK) {
            s_busy[i] = false;
            if (cmds[i] != CMD_TEST) {
                s_play[i].on = false; /* stopped, or gone: tried again as a test */
                s_snooze_at[i] = snooze;
                if (err != ESP_OK && i < n) {
                    note_err(err, &al[i]);
                }
            } else if (err == ESP_OK) {
                s_play[i] = (playing_t){ .on = true, .tick = lv_tick_get(), .room = room };
                s_fail_at[i] = 0;
                s_note[0] = '\0';
            } else if (i < n) {
                note_err(err, &al[i]);
            }
            esp_lv_adapter_unlock();
        }
    }
    /* The ring stopped elsewhere (the Sonos app, the speaker's own button):
     * the panel away. Asked once the radio has had time to start. */
    static uint32_t asked;
    if (ring >= 0 && ring < ALARM_MAX && cmds[ring] == CMD_NONE && play[ring].on &&
        tick - play[ring].tick >= AL_POLL_MS && tick - asked >= AL_POLL_MS) {
        asked = tick;
        sonos_state_t st;
        static uint32_t seen_playing; /* the ring (its start tick) seen playing; the alarm task's */
        used = true;
        const esp_err_t gerr = sonos_get_state(&play[ring].room, &st);
        if (gerr == ESP_OK && st == SONOS_PLAYING) {
            seen_playing = play[ring].tick;
        }
        /* Only once it has played: a stream that never started stays up
         * with Slumre and Stopp. */
        if (gerr == ESP_OK && (st == SONOS_STOPPED || st == SONOS_PAUSED) && seen_playing == play[ring].tick) {
            ESP_LOGI(TAG, "Alarm %d stopped from elsewhere", ring + 1);
            s_fade[ring].on = false;
            if (esp_lv_adapter_lock(-1) == ESP_OK) {
                if (s_ring == ring && s_play[ring].on && s_play[ring].tick == play[ring].tick) {
                    s_ring = -1;
                    s_play[ring].on = false;
                }
                esp_lv_adapter_unlock();
            }
        }
    }
    if (used) {
        sonos_client_release();
        keep(al, n);
        if (esp_lv_adapter_lock(-1) == ESP_OK) {
            show();
            esp_lv_adapter_unlock();
        }
    }
}

static void alarm_task(void *arg)
{
    (void)arg;
    for (;;) {
        commands();
        service();
        const uint32_t ms = next_ms();
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ms < AL_ROUND_MS ? ms : AL_ROUND_MS));
    }
}

void alarm_start(void)
{
    /* Above the weather task: a forecast being parsed doesn't hold up a
     * ring. The stack is some 10 KB that internal memory can't spare. */
    if (xTaskCreateWithCaps(alarm_task, "alarm", AL_STACK, NULL, tskIDLE_PRIORITY + 2, &s_task,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "No memory for the alarm task: no alarm will ring");
        s_task = NULL;
    }
}

uint32_t alarm_poll(int for_view)
{
    if (lock_for_view(for_view)) {
        show();
        esp_lv_adapter_unlock();
    }
    return AL_POLL_MS;
}

/* --------------------------------------------------------------------------
 * The page
 * ------------------------------------------------------------------------ */

typedef struct {
    int idx;         /* the alarm the form is for, -1 = a new one */
    alarm_t a;
    const char *err; /* "" = none */
} form_t;

static char *esc(char *p, char *end, const char *s)
{
    for (; *s && p < end - 7; s++) {
        switch (*s) {
        case '&': p = buf_append(p, end, "&amp;"); break;
        case '<': p = buf_append(p, end, "&lt;"); break;
        case '>': p = buf_append(p, end, "&gt;"); break;
        case '"': p = buf_append(p, end, "&quot;"); break;
        case '\'': p = buf_append(p, end, "&#39;"); break;
        default: *p++ = *s; *p = '\0'; break;
        }
    }
    return p;
}

static void new_alarm(alarm_t *a)
{
    memset(a, 0, sizeof(*a));
    a->on = 1;
    a->hour = 7;
    a->days = ALARM_WORKDAYS;
    a->every = 1;
    a->volume = ALARM_VOLUME_DEFAULT;
    a->vol_start = 5;
    snprintf(a->room, sizeof(a->room), "%s", g_cfg->so_room);
    if (a->room[0] == '\0') {
        char names[1][48];
        if (sonos_known_rooms(names, 1) == 1) {
            snprintf(a->room, sizeof(a->room), "%s", names[0]);
        }
    }
    snprintf(a->radio, sizeof(a->radio), "nrk_p1");
}

/* One alarm's form: slot `slot` (shown from 1), alarm `idx` or a new one. */
static char *build_form(char *p, char *end, int slot, int idx, const alarm_t *a, const char *err, uint32_t gen,
                        char (*rooms)[48], int n_rooms, time_t now)
{
    if (idx >= 0) {
        p = buf_append(p, end, "<h2 id=a%d>Alarm %d</h2>", slot + 1, slot + 1);
    } else {
        /* Folded away unless there are none or it came back with an error,
         * so it isn't taken for an alarm already saved. */
        const bool open = slot == 0 || (err != NULL && err[0]);
        p = buf_append(p, end, "<details class=add%s><summary>Legg til en alarm</summary>", open ? " open" : "");
    }
    if (idx >= 0 && a->on && now > PLAUSIBLE_EPOCH_S) {
        char when[64];
        const time_t next = alarm_next_ring(a, now, s_pause_day);
        when_text(next, now, when, sizeof(when));
        p = buf_append(p, end, "<small>Neste gang: <b>%s</b></small>", next ? when : "aldri");
        if (a->skip_at != 0 && (time_t)a->skip_at > now) {
            when_text((time_t)a->skip_at, now, when, sizeof(when));
            p = buf_append(p, end, "<br><small>Hopper over %s.</small>", when);
        }
    } else if (idx >= 0 && !a->on) {
        p = buf_append(p, end, "<small>Av.</small>");
    }
    if (err != NULL && err[0]) {
        p = buf_append(p, end, "<p class=err>%s</p>", err);
    }
    p = buf_append(p, end,
                   "<form method=post action=/alarmer><input type=hidden name=i value=%d>"
                   "<input type=hidden name=g value=%lu>%s<div class=chk><label><input type=checkbox name=on value=1%s>"
                   "P&aring;</label></div><label>Klokkeslett</label><input name=tid maxlength=5 inputmode=numeric "
                   "placeholder=07:00 required value=\"%02u:%02u\"><label>Dager</label><div class=chk>",
                   idx, (unsigned long)gen,
                   now >= PLAUSIBLE_EPOCH_S ? (alarm_week_parity(now) ? "<input type=hidden name=p value=1>"
                                                                       : "<input type=hidden name=p value=0>")
                                            : "",
                   a->on ? " checked" : "", a->hour, a->minute);
    for (int d = 0; d < 7; d++) {
        p = buf_append(p, end, "<label><input type=checkbox name=d%d value=1%s>%s</label>", d,
                       a->days & (1 << d) ? " checked" : "", DAY_SHORT_HTML[d]);
    }
    const int cp = alarm_week_parity(now), w = alarm_iso_week(now), w1 = alarm_iso_week(now + 7 * 86400);
    const int rep = a->every != 2 ? 1 : a->parity == cp ? 2 : 3;
    p = buf_append(p, end,
                   "</div><label>Hvor ofte</label><select name=rep><option value=1%s>Hver uke</option>"
                   "<option value=2%s>Annenhver uke, med denne uken (uke %d)</option>"
                   "<option value=3%s>Annenhver uke, med neste uke (uke %d)</option></select>"
                   "<label>Radiokanal</label><select name=kanal>",
                   rep == 1 ? " selected" : "", rep == 2 ? " selected" : "", w, rep == 3 ? " selected" : "", w1);
    int count = 0;
    const sonos_radio_t *radios = sonos_radios(&count);
    for (int k = 0; k < count; k++) {
        p = buf_append(p, end, "<option value=%s%s>", radios[k].key,
                       strcmp(radios[k].key, a->radio) == 0 ? " selected" : "");
        p = esc(p, end, radios[k].name);
        p = buf_append(p, end, "</option>");
    }
    p = buf_append(p, end, "</select><label>H&oslash;yttaler</label><select name=rom>");
    bool found = false;
    for (int k = 0; k < n_rooms; k++) {
        const bool sel = strcmp(rooms[k], a->room) == 0;
        found |= sel;
        p = buf_append(p, end, "<option value=\"");
        p = esc(p, end, rooms[k]);
        p = buf_append(p, end, "\"%s>", sel ? " selected" : "");
        p = esc(p, end, rooms[k]);
        p = buf_append(p, end, "</option>");
    }
    if (!found && a->room[0]) {
        p = buf_append(p, end, "<option value=\"");
        p = esc(p, end, a->room);
        p = buf_append(p, end, "\" selected>");
        p = esc(p, end, a->room);
        p = buf_append(p, end, n_rooms ? " (ikke funnet n&aring;)</option>" : "</option>");
    } else if (n_rooms == 0) {
        p = buf_append(p, end, "<option value=''>Ingen funnet enn&aring;</option>");
    }
    static const uint16_t FADES[] = { 0, 30, 60, 120, 180, 300, 600, 900, 1200, 1800 };
    p = buf_append(p, end, "</select><label>Volumet</label><select name=fade onchange=\"this.form.querySelector("
                           "'.v0').hidden=this.value=='0';this.form.querySelector('.v1').textContent=this.value=="
                           "'0'?'Volum':'Sluttvolum'\">");
    bool fade_found = false;
    for (size_t k = 0; k < sizeof(FADES) / sizeof(FADES[0]); k++) {
        const bool sel = FADES[k] == a->fade_s;
        fade_found |= sel;
        if (FADES[k] == 0) {
            p = buf_append(p, end, "<option value=0%s>Straks</option>", sel ? " selected" : "");
        } else if (FADES[k] < 60) {
            p = buf_append(p, end, "<option value=%u%s>&Oslash;ker over %u sekunder</option>", FADES[k],
                           sel ? " selected" : "", FADES[k]);
        } else {
            p = buf_append(p, end, "<option value=%u%s>&Oslash;ker over %u minutt%s</option>", FADES[k],
                           sel ? " selected" : "", FADES[k] / 60, FADES[k] == 60 ? "" : "er");
        }
    }
    if (!fade_found) { /* from a backup */
        p = buf_append(p, end, "<option value=%u selected>&Oslash;ker over %u sekunder</option>", a->fade_s,
                       a->fade_s);
    }
    const bool fades = a->fade_s != 0;
    p = buf_append(p, end,
                   "</select><div class=v0%s><label>Startvolum</label><div class=vol><input type=range name=vol0 "
                   "min=1 max=100 value=%u oninput=\"this.nextElementSibling.textContent=this.value\"><output>%u"
                   "</output></div></div><label class=v1>%s</label><div class=vol><input type=range name=vol min=1 "
                   "max=100 value=%u oninput=\"this.nextElementSibling.textContent=this.value\"><output>%u</output>"
                   "</div><button type=submit>%s</button></form>",
                   fades ? "" : " hidden", a->vol_start, a->vol_start, fades ? "Sluttvolum" : "Volum", a->volume,
                   a->volume, idx >= 0 ? "Lagre" : "Legg til");
    if (idx < 0) {
        p = buf_append(p, end, "</details>");
    }
    if (idx >= 0 && a->on && now > PLAUSIBLE_EPOCH_S) {
        /* Leave out the next ring, or take that back. */
        const bool skips = a->skip_at != 0 && (time_t)a->skip_at > now;
        const time_t next = skips ? 0 : alarm_next_ring(a, now, s_pause_day);
        if (skips || next != 0) {
            char when[64] = "";
            if (next != 0) {
                when_text(next, now, when, sizeof(when));
            }
            p = buf_append(p, end,
                           "<form method=post action=/alarmer/hopp><input type=hidden name=i value=%d>"
                           "<input type=hidden name=g value=%lu><input type=hidden name=s value=%d>"
                           "<button type=submit class=del style='color:var(--acc)'>%s%s</button></form>",
                           idx, (unsigned long)gen, skips ? 0 : 1, skips ? "Ikke hopp over likevel" : "Hopp over neste: ",
                           skips ? "" : when);
        }
    }
    if (idx >= 0) {
        p = buf_append(p, end,
                       "<form method=post action=/alarmer/slett onsubmit=\"return confirm('Slette alarm %d?')\">"
                       "<input type=hidden name=i value=%d><input type=hidden name=g value=%lu>"
                       "<button type=submit class=del>Slett alarm %d</button></form>",
                       slot + 1, idx, (unsigned long)gen, slot + 1);
    }
    return p;
}

static const char PAGE_STYLE[] =
    "<style>p.err{color:var(--err);margin:.4rem 0}p.ok{color:var(--acc);font-weight:600}"
    ".vol{display:flex;gap:.8rem;align-items:center}.vol input{flex:1}.vol output{min-width:2.5rem;text-align:right}"
    "button.del{background:none;color:var(--err);padding:0;width:auto;margin:.2rem 0 1rem}"
    "h2{margin-top:1.6rem}details.add{margin-top:1.6rem}details.add>summary{font-size:1.15rem;font-weight:600;"
    "cursor:pointer;color:var(--acc)}</style>";

static esp_err_t send_page(httpd_req_t *req, const form_t *f, const char *ok)
{
    char *buf = malloc(AL_PAGE_MAX);
    if (buf == NULL) {
        return httpd_resp_send_500(req);
    }
    char *p = buf, *end = buf + AL_PAGE_MAX;
    p = buf_append(p, end,
                   "%s%s<title>Alarmer - V&aelig;rtavla</title><h1>Alarmer</h1><p><a href=/>&larr; Navigasjon</a> "
                   "&middot; <a href=/oppsett>Oppsett</a></p>",
                   wifi_provision_page_head(), PAGE_STYLE);
    if (ok != NULL) {
        p = buf_append(p, end, "<p class=ok>%s</p>", ok);
    }
    p = buf_append(p, end,
                   "<small>Opptil %d alarmer, som hver starter en radiokanal p&aring; en Sonos-h&oslash;yttaler. "
                   "H&oslash;yttaleren tas ut av en gruppe og spiller alene, med volumet som er valgt. Alarmene "
                   "ringer selv om skjermen er av for natten. Pr&oslash;v kanalen og volumet med <i>Test</i> p&aring; "
                   "alarmskjermen (sl&aring;s p&aring; under <i>Alarmer</i> p&aring; <a href=/oppsett>oppsettsiden</a>)."
                   "</small>",
                   ALARM_MAX);
    const time_t now = time(NULL);
    if (now < PLAUSIBLE_EPOCH_S) {
        p = buf_append(p, end, "<p class=err>Skjermen vet ikke hva klokken er enn&aring;.</p>");
    }
    static EXT_RAM_BSS_ATTR char rooms[SONOS_ROOMS_MAX][48];
    const int n_rooms = sonos_known_rooms(rooms, SONOS_ROOMS_MAX);
    if (n_rooms == 0) {
        s_want_rooms = true;
        wake();
        p = buf_append(p, end,
                       "<p><small>Leter etter Sonos-h&oslash;yttalere. Last siden p&aring; nytt om litt for &aring; "
                       "f&aring; dem i listen.</small></p>");
    }
    alarm_t al[ALARM_MAX];
    uint32_t gen;
    const int n = copy_alarms(al, &gen);
    const int32_t pause = s_pause_day;
    if (n > 0 && now >= PLAUSIBLE_EPOCH_S) {
        /* All of them off till a date: a holiday. */
        p = buf_append(p, end, "<h2>Pause</h2>");
        if (pause > 0 && pause >= alarm_day_of(now)) {
            int y, m, d;
            civil_from_days(pause, &y, &m, &d);
            p = buf_append(p, end,
                           "<p>Alarmene ringer ikke til og med <b>%d. %s %d</b>.</p><form method=post "
                           "action=/alarmer/pause><input type=hidden name=til value=''><button type=submit "
                           "class=del style='color:var(--acc)'>Fjern pausen</button></form>",
                           d, MONTH[(m - 1) % 12], y);
        } else {
            p = buf_append(p, end,
                           "<form method=post action=/alarmer/pause><label>Ingen alarmer til og med</label>"
                           "<input type=date name=til required><button type=submit>Sett pause</button></form>");
        }
    }
    if (f != NULL && (f->idx >= n || (f->idx < 0 && n >= ALARM_MAX))) { /* no form to show it in */
        p = buf_append(p, end, "<p class=err>%s</p>", f->err);
    }
    for (int i = 0; i < n; i++) {
        const bool this = f != NULL && f->idx == i;
        p = build_form(p, end, i, i, this ? &f->a : &al[i], this ? f->err : NULL, gen, rooms, n_rooms, now);
    }
    if (n < ALARM_MAX) {
        alarm_t fresh;
        const bool this = f != NULL && f->idx < 0;
        if (!this) {
            new_alarm(&fresh);
        }
        p = build_form(p, end, n, -1, this ? &f->a : &fresh, this ? f->err : NULL, gen, rooms, n_rooms, now);
    }
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, buf);
    free(buf);
    return err;
}

/* GET /alarmer, ?ok=1 (saved), 2 (deleted), 3/4 (skipped or not), 5/6 (paused or not). */
static esp_err_t h_page(httpd_req_t *req)
{
    char q[16], v[4];
    const char *ok = NULL;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, "ok", v, sizeof(v)) == ESP_OK) {
        static const char *const OK[] = { NULL, "Lagret.", "Slettet.", "Neste ringing hoppes over.",
                                          "Neste ringing hoppes ikke over.", "Pausen er satt.", "Pausen er fjernet." };
        ok = v[0] >= '1' && v[0] <= '6' ? OK[v[0] - '0'] : NULL;
    }
    return send_page(req, NULL, ok);
}

static bool read_body(httpd_req_t *req, char *buf, size_t size)
{
    if (req->content_len >= size) {
        return false;
    }
    size_t total = 0;
    while (total < req->content_len) {
        const int r = httpd_req_recv(req, buf + total, req->content_len - total);
        if (r <= 0) {
            return false;
        }
        total += (size_t)r;
    }
    buf[total] = '\0';
    return true;
}

static esp_err_t see_other(httpd_req_t *req, const char *where)
{
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", where);
    return httpd_resp_send(req, NULL, 0);
}

static const char ERR_CHANGED[] = "Alarmene er endret et annet sted i mellomtiden. Se dem under, og pr&oslash;v igjen.";

/* POST /alarmer: add one (i = -1) or change alarm i. */
static esp_err_t h_save(httpd_req_t *req)
{
    static EXT_RAM_BSS_ATTR char body[AL_BODY_MAX];
    static EXT_RAM_BSS_ATTR form_t f;
    memset(&f, 0, sizeof(f));
    if (!read_body(req, body, sizeof(body))) {
        httpd_resp_set_status(req, "413 Content Too Large");
        return httpd_resp_sendstr(req, "Skjemaet er for stort.");
    }
    char v[16];
    f.idx = form_field(body, "i", v, sizeof(v)) ? atoi(v) : -1;
    const uint32_t gen = form_field(body, "g", v, sizeof(v)) ? (uint32_t)strtoul(v, NULL, 10) : 0;
    alarm_t *a = &f.a;
    a->on = form_field(body, "on", v, sizeof(v)) ? 1 : 0;
    const int hm = form_field(body, "tid", v, sizeof(v)) ? form_hhmm(v) : -1;
    a->hour = hm >= 0 ? (uint8_t)(hm / 60) : 7;
    a->minute = hm >= 0 ? (uint8_t)(hm % 60) : 0;
    for (int d = 0; d < 7; d++) {
        char key[4] = { 'd', (char)('0' + d), '\0' };
        a->days |= form_field(body, key, v, sizeof(v)) ? (uint8_t)(1 << d) : 0;
    }
    const int rep = form_field(body, "rep", v, sizeof(v)) ? atoi(v) : 1;
    /* "This week" as the page showed it, not as it is now: past Sunday
     * midnight it would be the other one. */
    const time_t now = time(NULL);
    const int cp = form_field(body, "p", v, sizeof(v)) && (v[0] == '0' || v[0] == '1') ? v[0] - '0'
                   : now >= PLAUSIBLE_EPOCH_S                                        ? alarm_week_parity(now)
                                                                                     : -1;
    a->every = rep == 2 || rep == 3 ? 2 : 1;
    a->parity = (uint8_t)(cp < 0 ? 0 : rep == 3 ? !cp : rep == 2 ? cp : 0);
    form_field(body, "kanal", a->radio, sizeof(a->radio));
    form_field(body, "rom", a->room, sizeof(a->room));
    const int vol = form_field(body, "vol", v, sizeof(v)) ? atoi(v) : ALARM_VOLUME_DEFAULT;
    a->volume = (uint8_t)(vol < 1 ? 1 : vol > 100 ? 100 : vol);
    const int vol0 = form_field(body, "vol0", v, sizeof(v)) ? atoi(v) : a->volume;
    a->vol_start = (uint8_t)(vol0 < 1 ? 1 : vol0 > 100 ? 100 : vol0);
    const int fade = form_field(body, "fade", v, sizeof(v)) ? atoi(v) : 0;
    a->fade_s = (uint16_t)(fade < 0 ? 0 : fade > ALARM_FADE_MAX ? ALARM_FADE_MAX : fade);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool stale = gen != s_gen || f.idx >= s_n || (f.idx < 0 && s_n >= ALARM_MAX);
    xSemaphoreGive(s_lock);
    if (stale) {
        /* Before the form's own errors: shown again with the list as it is
         * now, it would be saved over another alarm. */
        return send_page(req, &(form_t){ .idx = ALARM_MAX, .err = ERR_CHANGED }, NULL);
    }
    if (hm < 0) {
        f.err = "Skriv klokkeslettet som for eksempel 06:30.";
    } else if (a->days == 0) {
        f.err = "Kryss av for minst &eacute;n dag.";
    } else if (a->room[0] == '\0') {
        f.err = "Velg en h&oslash;yttaler.";
    } else if (find_radio(a->radio) == NULL) {
        f.err = "Velg en radiokanal.";
    } else if (a->every == 2 && cp < 0) {
        f.err = "Skjermen vet ikke hva klokken er enn&aring;, s&aring; annenhver uke kan ikke velges n&aring;.";
    } else if (!alarm_valid(a)) {
        f.err = "Alarmen er ikke hel.";
    }
    if (f.err != NULL) {
        return send_page(req, &f, NULL);
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (gen != s_gen || f.idx >= s_n || (f.idx < 0 && s_n >= ALARM_MAX)) {
        f.err = ERR_CHANGED;
    } else {
        alarm_t al[ALARM_MAX];
        memcpy(al, s_al, sizeof(al));
        int n = s_n;
        if (f.idx >= 0) {
            /* A skip kept while the alarm rings when it did. */
            const alarm_t *o = &al[f.idx];
            const bool same_times = o->on == a->on && o->hour == a->hour && o->minute == a->minute &&
                                    o->days == a->days && o->every == a->every && o->parity == a->parity;
            a->skip_at = same_times ? o->skip_at : 0;
        }
        al[f.idx >= 0 ? f.idx : n++] = *a;
        if (alarm_save(al, n) == ESP_OK) {
            memcpy(s_al, al, sizeof(al));
            s_n = n;
            s_gen++;
        } else {
            f.err = "Kunne ikke lagre. Pr&oslash;v igjen.";
        }
    }
    xSemaphoreGive(s_lock);
    if (f.err != NULL) {
        if (f.err == ERR_CHANGED) {
            return send_page(req, &(form_t){ .idx = ALARM_MAX, .err = ERR_CHANGED }, NULL);
        }
        return send_page(req, &f, NULL);
    }
    ESP_LOGI(TAG, "%s alarm: %02u:%02u days 0x%02x every %u, %s at %u%%%s",
             f.idx >= 0 ? "Changed an" : "Added an", a->hour, a->minute, a->days, a->every, a->radio,
             a->volume, a->on ? "" : " (off)");
    wake();
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        show();
        esp_lv_adapter_unlock();
    }
    return see_other(req, "/alarmer?ok=1");
}

/* POST /alarmer/slett: delete alarm i. */
static esp_err_t h_delete(httpd_req_t *req)
{
    char body[96], v[16];
    if (!read_body(req, body, sizeof(body)) || !form_field(body, "i", v, sizeof(v))) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Mangler hvilken alarm.");
    }
    const int i = atoi(v);
    const uint32_t gen = form_field(body, "g", v, sizeof(v)) ? (uint32_t)strtoul(v, NULL, 10) : 0;
    const char *why = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (gen != s_gen || i < 0 || i >= s_n) {
        why = ERR_CHANGED;
    } else {
        alarm_t al[ALARM_MAX];
        memcpy(al, s_al, sizeof(al));
        memmove(&al[i], &al[i + 1], (size_t)(s_n - i - 1) * sizeof(alarm_t));
        if (alarm_save(al, s_n - 1) == ESP_OK) {
            memcpy(s_al, al, sizeof(al));
            s_n--;
            s_gen++;
        } else {
            why = "Kunne ikke slette. Pr&oslash;v igjen.";
        }
    }
    xSemaphoreGive(s_lock);
    if (why != NULL) {
        return send_page(req, &(form_t){ .idx = ALARM_MAX, .err = why }, NULL);
    }
    ESP_LOGI(TAG, "Deleted alarm %d", i + 1);
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        /* The buttons follow the list: those after it move up. */
        memmove(&s_play[i], &s_play[i + 1], (size_t)(ALARM_MAX - i - 1) * sizeof(s_play[0]));
        memset(&s_play[ALARM_MAX - 1], 0, sizeof(s_play[0]));
        memmove(&s_snooze_at[i], &s_snooze_at[i + 1], (size_t)(ALARM_MAX - i - 1) * sizeof(s_snooze_at[0]));
        s_snooze_at[ALARM_MAX - 1] = 0;
        s_ring = s_ring == i ? -1 : s_ring > i ? s_ring - 1 : s_ring;
        drop_cmds();
        show();
        esp_lv_adapter_unlock();
    }
    wake();
    return see_other(req, "/alarmer?ok=2");
}

/* POST /alarmer/hopp: leave out alarm i's next ring (s=1), or not (s=0). */
static esp_err_t h_skip(httpd_req_t *req)
{
    char body[96], v[16];
    if (!read_body(req, body, sizeof(body)) || !form_field(body, "i", v, sizeof(v))) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Mangler hvilken alarm.");
    }
    const int i = atoi(v);
    const uint32_t gen = form_field(body, "g", v, sizeof(v)) ? (uint32_t)strtoul(v, NULL, 10) : 0;
    const bool skip = form_field(body, "s", v, sizeof(v)) && v[0] == '1';
    const time_t now = time(NULL);
    const char *why = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (gen != s_gen || i < 0 || i >= s_n) {
        why = ERR_CHANGED;
    } else {
        alarm_t al[ALARM_MAX];
        memcpy(al, s_al, sizeof(al));
        const time_t next = skip ? alarm_next_ring(&al[i], now, s_pause_day) : 0;
        al[i].skip_at = (uint32_t)next;
        if (skip && next == 0) {
            why = "Alarmen ringer ikke, s&aring; det er ingenting &aring; hoppe over.";
        } else if (alarm_save(al, s_n) == ESP_OK) {
            memcpy(s_al, al, sizeof(al));
            s_gen++;
        } else {
            why = "Kunne ikke lagre. Pr&oslash;v igjen.";
        }
    }
    xSemaphoreGive(s_lock);
    if (why != NULL) {
        return send_page(req, &(form_t){ .idx = ALARM_MAX, .err = why }, NULL);
    }
    ESP_LOGI(TAG, "Alarm %d: next ring %s", i + 1, skip ? "skipped" : "not skipped");
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        show();
        esp_lv_adapter_unlock();
    }
    wake();
    return see_other(req, skip ? "/alarmer?ok=3" : "/alarmer?ok=4");
}

/* POST /alarmer/pause: til=YYYY-MM-DD, the last day without alarms; empty
 * takes the pause away. */
static esp_err_t h_pause(httpd_req_t *req)
{
    char body[96], v[16] = "";
    if (!read_body(req, body, sizeof(body))) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Skjemaet er for stort.");
    }
    form_field(body, "til", v, sizeof(v));
    int y = 0, m = 0, d = 0;
    int32_t day = 0;
    if (v[0] != '\0') {
        const time_t now = time(NULL);
        if (sscanf(v, "%4d-%2d-%2d", &y, &m, &d) != 3 || m < 1 || m > 12 || d < 1 || d > 31) {
            return send_page(req, &(form_t){ .idx = ALARM_MAX, .err = "Velg en dato." }, NULL);
        }
        day = (int32_t)days_from_civil(y, m, d);
        int y2, m2, d2;
        civil_from_days(day, &y2, &m2, &d2);
        if (y2 != y || m2 != m || d2 != d) {
            return send_page(req, &(form_t){ .idx = ALARM_MAX, .err = "Velg en dato." }, NULL);
        }
        if (now < PLAUSIBLE_EPOCH_S || day < alarm_day_of(now)) {
            return send_page(req, &(form_t){ .idx = ALARM_MAX, .err = "Velg en dato fra i dag av." }, NULL);
        }
    }
    if (alarm_pause_save(day) != ESP_OK) {
        return send_page(req, &(form_t){ .idx = ALARM_MAX, .err = "Kunne ikke lagre. Pr&oslash;v igjen." }, NULL);
    }
    s_pause_day = day;
    ESP_LOGI(TAG, "Pause: %s", day ? v : "taken away");
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        show();
        esp_lv_adapter_unlock();
    }
    wake();
    return see_other(req, day ? "/alarmer?ok=5" : "/alarmer?ok=6");
}

void alarm_add_handlers(void)
{
    wifi_provision_add_post_handler("/alarmer/hopp", h_skip);
    wifi_provision_add_post_handler("/alarmer/pause", h_pause);
    wifi_provision_add_page_handler("/alarmer", h_page);
    wifi_provision_add_post_handler("/alarmer", h_save);
    wifi_provision_add_post_handler("/alarmer/slett", h_delete);
}
