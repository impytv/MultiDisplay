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
 * The weather task rings them (alarm_service), dark or not, whatever
 * screen is on show: an alarm due since it last looked is started - the
 * room taken out of any group, so it plays alone, the volume set, then the
 * channel's own stream (not the update site's pausable copy, so an alarm
 * doesn't hang on the Pi). A start that fails is tried again for some
 * minutes. After a restart, alarms due in the last few minutes still ring;
 * the time last looked is kept over a restart (RTC memory), so none rings
 * twice.
 *
 * The screen lists them, each with the time, the days, the channel, the
 * room and the volume and when it next rings, and a button that tries the
 * channel at that volume in that room ("Test"), and stops it again
 * ("Stopp") - as after an alarm has rung. As on the music screens the
 * buttons are only drawn: the tap layer hands touches here (alarm_tap),
 * and the weather task talks to the speakers. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_attr.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "alarm.h"
#include "alarm_sched.h"
#include "app.h"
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
#define AL_RTC_MAGIC  0xA1A2B0C5u

/* The alarms, as saved. s_lock; s_gen counts the changes. */
static SemaphoreHandle_t s_lock;
static EXT_RAM_BSS_ATTR alarm_t s_al[ALARM_MAX];
static int s_n;
static volatile uint32_t s_gen = 1;

/* Ringing; the weather task's. */
static time_t s_checked;            /* alarms due up to this have been seen to */
static time_t s_pending[ALARM_MAX]; /* due, not started yet; 0 = none */
static time_t s_retry_at[ALARM_MAX];
static uint32_t s_pending_gen;      /* the list s_pending is for */
static EXT_RAM_BSS_ATTR alarm_t s_pending_al[ALARM_MAX]; /* the alarm each is for */
static volatile bool s_want_rooms;  /* the page found no speakers: look for them */
RTC_NOINIT_ATTR static uint32_t s_rtc_magic;
RTC_NOINIT_ATTR static int64_t s_rtc_checked;

static const char *const DAY_SHORT_HTML[7] = { "Man", "Tir", "Ons", "Tor", "Fre", "L&oslash;r", "S&oslash;n" };
static const char *const WDAY_NAME[7] = { "s\xC3\xB8ndag", "mandag", "tirsdag", "onsdag", "torsdag", "fredag",
                                          "l\xC3\xB8rdag" };
static const char *const MONTH[12] = { "januar", "februar", "mars", "april", "mai", "juni", "juli",
                                       "august", "september", "oktober", "november", "desember" };

void alarm_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_n = alarm_load(s_al);
    ESP_LOGI(TAG, "%d alarm(s)", s_n);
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
 * The speakers (weather task)
 * ------------------------------------------------------------------------ */

static EXT_RAM_BSS_ATTR sonos_room_t s_rooms[SONOS_ROOMS_MAX];

/* Start alarm `a`'s channel in its room, alone, at its volume; the room
 * into *room. */
static esp_err_t start(const alarm_t *a, sonos_room_t *room)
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
        ESP_LOGW(TAG, "No room %s among %d", a->room, n);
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
    if ((err = sonos_command(room, SONOS_VOLUME, a->volume)) != ESP_OK) {
        return err;
    }
    char art[SONOS_URL_MAX] = "", file[ALARM_RADIO_MAX + 8];
    snprintf(file, sizeof(file), "%s.jpg", radio->key);
    app_config_radio_url(g_cfg->ota_url, file, art, sizeof(art));
    err = sonos_play_radio(room, radio, art, "");
    if (err == ESP_OK) {
        sonos_command(room, SONOS_VOLUME, a->volume); /* a radio started may bring the room's own */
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
static char s_note[128];
static uint32_t s_note_tick;
static void show(void);

static void note_err(esp_err_t err, const alarm_t *a)
{
    if (err == ESP_ERR_NOT_FOUND) {
        snprintf(s_note, sizeof(s_note), "Fant ikke h\xC3\xB8yttaleren %.48s.", a->room);
    } else if (err == ESP_ERR_INVALID_ARG) {
        snprintf(s_note, sizeof(s_note), "Kjenner ikke radiokanalen.");
    } else {
        snprintf(s_note, sizeof(s_note), "Fikk ikke kontakt med Sonos.");
    }
    s_note_tick = lv_tick_get();
}

static void started(int i, const sonos_room_t *room)
{
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        s_play[i] = (playing_t){ .on = true, .tick = lv_tick_get(), .room = *room };
        s_note[0] = '\0';
        show();
        esp_lv_adapter_unlock();
    }
}

void alarm_service(bool sonos_shown)
{
    const time_t now = time(NULL);
    if (now < PLAUSIBLE_EPOCH_S || s_lock == NULL) {
        return;
    }
    if (s_checked == 0) {
        const bool kept = s_rtc_magic == AL_RTC_MAGIC && s_rtc_checked <= now && now - s_rtc_checked < 3600;
        s_checked = kept ? (time_t)s_rtc_checked : now - AL_CATCHUP_S;
    }
    static EXT_RAM_BSS_ATTR alarm_t al[ALARM_MAX]; /* the weather task's; its stack is 8 KB */
    uint32_t gen;
    const int n = copy_alarms(al, &gen);
    if (gen != s_pending_gen) {
        /* The list changed: those pending kept with their alarm where it is
         * still there unchanged (by content, its place may have moved),
         * dropped where it was changed or deleted. s_checked has passed
         * their time, so they wouldn't be found again. */
        time_t pend[ALARM_MAX] = { 0 }, retry[ALARM_MAX] = { 0 };
        for (int j = 0; j < ALARM_MAX; j++) {
            for (int i = 0; s_pending[j] != 0 && i < n; i++) {
                if (pend[i] == 0 && memcmp(&al[i], &s_pending_al[j], sizeof(alarm_t)) == 0) {
                    pend[i] = s_pending[j];
                    retry[i] = s_retry_at[j];
                    break;
                }
            }
        }
        memcpy(s_pending, pend, sizeof(pend));
        memcpy(s_retry_at, retry, sizeof(retry));
        memcpy(s_pending_al, al, sizeof(s_pending_al));
        s_pending_gen = gen;
    }
    for (int i = 0; i < n; i++) {
        const time_t due = s_pending[i] ? 0 : alarm_next(&al[i], s_checked);
        if (due != 0 && due <= now) {
            ESP_LOGI(TAG, "Alarm %d (%02u:%02u) rings: %s in %s at %u%%", i + 1, al[i].hour, al[i].minute,
                     al[i].radio, al[i].room, al[i].volume);
            s_pending[i] = due;
            s_retry_at[i] = 0;
            s_pending_al[i] = al[i];
        }
    }
    s_checked = now;
    s_rtc_checked = now;
    s_rtc_magic = AL_RTC_MAGIC;

    bool used = false;
    for (int i = 0; i < n; i++) {
        if (s_pending[i] == 0 || now < s_retry_at[i]) {
            continue;
        }
        sonos_room_t room;
        used = true;
        const esp_err_t err = start(&al[i], &room);
        if (err == ESP_OK) {
            s_pending[i] = 0;
            started(i, &room);
        } else if (now - s_pending[i] >= AL_RETRY_S) {
            ESP_LOGE(TAG, "Alarm %d not started: %s; given up", i + 1, esp_err_to_name(err));
            s_pending[i] = 0;
        } else {
            ESP_LOGW(TAG, "Alarm %d not started: %s; trying again", i + 1, esp_err_to_name(err));
            s_retry_at[i] = now + AL_RETRY_MS / 1000;
        }
    }
    if (s_want_rooms) {
        s_want_rooms = false;
        int count = 0;
        used = true;
        const esp_err_t err = sonos_get_rooms(s_rooms, SONOS_ROOMS_MAX, &count);
        ESP_LOGI(TAG, "Looked for speakers for the page: %d room(s) (%s)", count, esp_err_to_name(err));
    }
    if (used && !sonos_shown) {
        sonos_client_release();
    }
}

uint32_t alarm_wait_ms(void)
{
    const time_t now = time(NULL);
    if (now < PLAUSIBLE_EPOCH_S || s_lock == NULL) {
        return UINT32_MAX;
    }
    alarm_t al[ALARM_MAX];
    const int n = copy_alarms(al, NULL);
    int64_t best = INT64_MAX;
    for (int i = 0; i < n; i++) {
        const time_t next = s_pending[i] ? s_retry_at[i] : alarm_next(&al[i], now);
        if (next != 0 && next - now < best) {
            best = next - now;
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

typedef struct {
    lv_obj_t *card, *time, *days, *what, *next, *btn, *btn_label;
} card_t;

static lv_obj_t *s_root, *s_empty, *s_note_label;
static card_t s_card[ALARM_MAX];
static big_clock_t s_clock;
/* Under the adapter lock: the buttons pressed, for the weather task. */
typedef enum { CMD_NONE, CMD_TEST, CMD_STOP } cmd_t;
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

static lv_obj_t *line(lv_obj_t *parent, int w)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_width(l, w);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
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
        lv_obj_set_style_pad_row(col, 4, 0);
        lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        const int w = AL_BTN_X - AL_TEXT_X - 12;
        c->days = line(col, w);
        c->what = line(col, w);
        c->next = line(col, w);
        lv_obj_set_style_text_color(c->next, muted, 0);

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
    lv_timer_create(clock_timer_cb, 1000, NULL);
    return s_root;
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
    for (int i = 0; i < ALARM_MAX; i++) {
        card_t *c = &s_card[i];
        if (i >= n) {
            lv_obj_add_flag(c->card, LV_OBJ_FLAG_HIDDEN);
            s_play[i].on = false;
            continue;
        }
        const alarm_t *a = &al[i];
        lv_obj_clear_flag(c->card, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text_fmt(c->time, "%02u:%02u", a->hour, a->minute);
        char days[48];
        alarm_days_text(a->days, days, sizeof(days));
        days[0] = (char)(days[0] >= 'a' && days[0] <= 'z' ? days[0] - 'a' + 'A' : days[0]);
        lv_label_set_text_fmt(c->days, "%s%s", days, a->every == 2 ? ", annenhver uke" : "");
        const sonos_radio_t *r = find_radio(a->radio);
        lv_label_set_text_fmt(c->what, "%s p\xC3\xA5 %s, volum %u", r != NULL ? r->name : a->radio, a->room,
                              a->volume);
        if (!a->on) {
            lv_label_set_text(c->next, "Av");
        } else if (now < PLAUSIBLE_EPOCH_S) {
            lv_label_set_text(c->next, "Venter p\xC3\xA5 klokken");
        } else {
            char when[64];
            const time_t next = alarm_next(a, now);
            when_text(next, now, when, sizeof(when));
            lv_label_set_text_fmt(c->next, "Neste: %s", next != 0 ? when : "aldri");
        }
        lv_obj_set_style_opa(c->time, a->on ? LV_OPA_COVER : LV_OPA_50, 0);
        lv_obj_set_style_opa(c->days, a->on ? LV_OPA_COVER : LV_OPA_50, 0);
        lv_obj_set_style_opa(c->what, a->on ? LV_OPA_COVER : LV_OPA_50, 0);
        if (s_play[i].on && tick - s_play[i].tick >= AL_PLAY_MS) {
            s_play[i].on = false;
        }
        const bool stop = s_play[i].on;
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
}

void alarm_enter(void)
{
    drop_cmds(); /* from an earlier visit */
    big_clock_set(&s_clock, time(NULL));
    lv_label_set_text(g_status_label, "");
    show();
}

bool alarm_tap(int x, int y)
{
    for (int i = 0; i < ALARM_MAX; i++) {
        if (lv_obj_has_flag(s_card[i].card, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        const int bx = AL_X + AL_BTN_X, by = AL_TOP + i * (AL_CARD_H + AL_GAP) + (AL_CARD_H - AL_BTN_H) / 2;
        if (x >= bx - AL_TAP_PAD && x < bx + AL_BTN_W + AL_TAP_PAD && y >= by - AL_TAP_PAD &&
            y < by + AL_BTN_H + AL_TAP_PAD) {
            if (!s_busy[i]) {
                s_cmd[i] = s_play[i].on ? CMD_STOP : CMD_TEST;
                s_cmd_tick[i] = lv_tick_get();
                s_busy[i] = true;
                show();
                app_wake_poll();
            }
            return true;
        }
    }
    return false;
}

uint32_t alarm_poll(int for_view)
{
    cmd_t cmds[ALARM_MAX];
    static EXT_RAM_BSS_ATTR playing_t play[ALARM_MAX]; /* the weather task's */
    if (esp_lv_adapter_lock(-1) != ESP_OK) {
        return AL_POLL_MS;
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
    esp_lv_adapter_unlock();

    static EXT_RAM_BSS_ATTR alarm_t al[ALARM_MAX];
    const int n = copy_alarms(al, NULL);
    bool used = false;
    for (int i = 0; i < ALARM_MAX; i++) {
        if (cmds[i] == CMD_NONE) {
            continue;
        }
        used = true;
        esp_err_t err = ESP_ERR_INVALID_STATE;
        sonos_room_t room;
        if (cmds[i] == CMD_STOP && !play[i].on) {
            err = ESP_OK; /* deleted or timed out meanwhile: nothing of ours to stop */
        } else if (cmds[i] == CMD_STOP) {
            err = sonos_command(&play[i].room, SONOS_STOP, 0);
            ESP_LOGI(TAG, "Alarm %d stopped in %s: %s", i + 1, play[i].room.name, esp_err_to_name(err));
        } else if (i < n) {
            err = start(&al[i], &room);
            ESP_LOGI(TAG, "Alarm %d tried: %s", i + 1, esp_err_to_name(err));
        }
        if (esp_lv_adapter_lock(-1) == ESP_OK) {
            s_busy[i] = false;
            if (cmds[i] == CMD_STOP) {
                s_play[i].on = false; /* stopped, or gone: tried again as a test */
                if (err != ESP_OK && i < n) {
                    note_err(err, &al[i]);
                }
            } else if (err == ESP_OK) {
                s_play[i] = (playing_t){ .on = true, .tick = lv_tick_get(), .room = room };
                s_note[0] = '\0';
            } else if (i < n) {
                note_err(err, &al[i]);
            }
            esp_lv_adapter_unlock();
        }
    }
    if (used) {
        sonos_client_release();
    }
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
        const time_t next = alarm_next(a, now);
        when_text(next, now, when, sizeof(when));
        p = buf_append(p, end, "<small>Neste gang: <b>%s</b></small>", next ? when : "aldri");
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
    p = buf_append(p, end,
                   "</select><label>Volum</label><div class=vol><input type=range name=vol min=1 max=100 value=%u "
                   "oninput=\"this.nextElementSibling.textContent=this.value\"><output>%u</output></div>"
                   "<button type=submit>%s</button></form>",
                   a->volume, a->volume, idx >= 0 ? "Lagre" : "Legg til");
    if (idx < 0) {
        p = buf_append(p, end, "</details>");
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
        app_wake_poll();
        p = buf_append(p, end,
                       "<p><small>Leter etter Sonos-h&oslash;yttalere. Last siden p&aring; nytt om litt for &aring; "
                       "f&aring; dem i listen.</small></p>");
    }
    alarm_t al[ALARM_MAX];
    uint32_t gen;
    const int n = copy_alarms(al, &gen);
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

/* GET /alarmer, ?ok=1 (saved) or 2 (deleted). */
static esp_err_t h_page(httpd_req_t *req)
{
    char q[16], v[4];
    const char *ok = NULL;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, "ok", v, sizeof(v)) == ESP_OK) {
        ok = v[0] == '1' ? "Lagret." : v[0] == '2' ? "Slettet." : NULL;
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
    ESP_LOGI(TAG, "%s alarm: %02u:%02u days 0x%02x every %u, %s in %s at %u%%%s",
             f.idx >= 0 ? "Changed an" : "Added an", a->hour, a->minute, a->days, a->every, a->radio, a->room,
             a->volume, a->on ? "" : " (off)");
    app_wake_poll();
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
        /* The buttons follow the list: what played is the screen's no longer. */
        memset(s_play, 0, sizeof(s_play));
        drop_cmds();
        show();
        esp_lv_adapter_unlock();
    }
    app_wake_poll();
    return see_other(req, "/alarmer?ok=2");
}

void alarm_add_handlers(void)
{
    wifi_provision_add_page_handler("/alarmer", h_page);
    wifi_provision_add_post_handler("/alarmer", h_save);
    wifi_provision_add_post_handler("/alarmer/slett", h_delete);
}
