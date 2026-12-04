/* The alarms' schedule and storage (see alarm_sched.h). */

#include <stdio.h>
#include <string.h>

#include "alarm_sched.h"
#include "civil_time.h"
#include "nvs.h"

#define ALARM_NVS_NS  "alarm"
#define ALARM_NVS_KEY "list2"
#define ALARM_NVS_KEY_V1 "list" /* 1.43: without the fade-in and the skip */
#define ALARM_NVS_PAUSE "pause"
#define ALARM_DAYS_AHEAD 15 /* two weeks and a day: every other week's next is in it */

static const char *const DAY_NAME[7] = { "mandag", "tirsdag", "onsdag", "torsdag", "fredag", "l\xC3\xB8rdag",
                                         "s\xC3\xB8ndag" };
static const char *const DAY_SHORT[7] = { "man", "tir", "ons", "tor", "fre", "l\xC3\xB8r", "s\xC3\xB8n" };

static bool key_ok(const char *s, size_t max)
{
    const size_t n = strnlen(s, max);
    if (n == 0 || n >= max) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

bool alarm_valid(const alarm_t *a)
{
    return a->hour < 24 && a->minute < 60 && (a->days & ALARM_ALL_DAYS) != 0 && (a->days & ~ALARM_ALL_DAYS) == 0 &&
           (a->every == 1 || a->every == 2) && a->parity <= 1 && a->volume >= 1 && a->volume <= 100 &&
           a->vol_start >= 1 && a->vol_start <= 100 && a->fade_s <= ALARM_FADE_MAX &&
           a->on <= 1 && strnlen(a->room, ALARM_ROOM_MAX) > 0 && strnlen(a->room, ALARM_ROOM_MAX) < ALARM_ROOM_MAX &&
           key_ok(a->radio, ALARM_RADIO_MAX);
}

/* The local date of `t`, as days since 1970-01-01. */
static int64_t local_day(time_t t)
{
    struct tm lt;
    localtime_r(&t, &lt);
    return days_from_civil(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
}

/* Day z's weekday, Monday 0, and its week counted from the one 1970-01-01
 * (a Thursday) is in. */
static int weekday_of(int64_t z)
{
    return (int)(((z + 3) % 7 + 7) % 7);
}

static int64_t week_of(int64_t z)
{
    return (z + 3 - weekday_of(z)) / 7;
}

int alarm_week_parity(time_t t)
{
    return (int)(week_of(local_day(t)) & 1);
}

int alarm_iso_week(time_t t)
{
    const int64_t z = local_day(t);
    const int64_t thursday = z - weekday_of(z) + 3; /* its week's: the year the week counts in */
    int y, m, d;
    civil_from_days(thursday, &y, &m, &d);
    return (int)((thursday - days_from_civil(y, 1, 1)) / 7 + 1);
}

time_t alarm_next(const alarm_t *a, time_t after)
{
    if (!a->on || (a->days & ALARM_ALL_DAYS) == 0) {
        return 0;
    }
    const int64_t today = local_day(after);
    for (int k = 0; k <= ALARM_DAYS_AHEAD; k++) {
        const int64_t z = today + k;
        if (!(a->days & (ALARM_MON << weekday_of(z)))) {
            continue;
        }
        if (a->every == 2 && (week_of(z) & 1) != a->parity) {
            continue;
        }
        int y, m, d;
        civil_from_days(z, &y, &m, &d);
        struct tm t = { .tm_year = y - 1900, .tm_mon = m - 1, .tm_mday = d, .tm_hour = a->hour,
                        .tm_min = a->minute, .tm_isdst = -1 };
        const time_t when = mktime(&t);
        if (when != (time_t)-1 && when > after) {
            return when;
        }
    }
    return 0;
}

int32_t alarm_day_of(time_t t)
{
    return (int32_t)local_day(t);
}

bool alarm_left_out(const alarm_t *a, time_t t, int32_t pause_day)
{
    return (a->skip_at != 0 && (time_t)a->skip_at == t) || (pause_day > 0 && local_day(t) <= pause_day);
}

time_t alarm_next_ring(const alarm_t *a, time_t after, int32_t pause_day)
{
    if (pause_day > 0 && local_day(after) <= pause_day) {
        /* From the pause's end: its last day's 23:59:59. */
        int y, m, d;
        civil_from_days(pause_day, &y, &m, &d);
        struct tm t = { .tm_year = y - 1900, .tm_mon = m - 1, .tm_mday = d, .tm_hour = 23, .tm_min = 59,
                        .tm_sec = 59, .tm_isdst = -1 };
        const time_t end = mktime(&t);
        after = end > after ? end : after;
    }
    for (int k = 0; k < 3; k++) { /* at most the skipped one in the way */
        const time_t t = alarm_next(a, after);
        if (t == 0 || !alarm_left_out(a, t, pause_day)) {
            return t;
        }
        after = t;
    }
    return 0;
}

void alarm_days_text(uint8_t days, char *out, size_t len)
{
    days &= ALARM_ALL_DAYS;
    out[0] = '\0';
    if (days == ALARM_ALL_DAYS) {
        snprintf(out, len, "hver dag");
        return;
    }
    if (days == 0x60) {
        snprintf(out, len, "%s og %s", DAY_NAME[5], DAY_NAME[6]);
        return;
    }
    int first = -1, last = -1, count = 0;
    for (int i = 0; i < 7; i++) {
        if (days & (1 << i)) {
            first = first < 0 ? i : first;
            last = i;
            count++;
        }
    }
    if (count == 1) {
        snprintf(out, len, "%s", DAY_NAME[first]);
    } else if (count >= 3 && last - first + 1 == count) {
        snprintf(out, len, "%s-%s", DAY_NAME[first], DAY_NAME[last]); /* in a row */
    } else {
        size_t n = 0;
        for (int i = 0; i < 7 && n < len; i++) {
            if (days & (1 << i)) {
                const int w = snprintf(out + n, len - n, "%s%s", n ? ", " : "", DAY_SHORT[i]);
                n = w < 0 ? len : n + (size_t)w;
            }
        }
    }
}

/* As 1.43 saved them. */
typedef struct {
    uint8_t on, hour, minute, days, every, parity, volume, pad;
    char room[ALARM_ROOM_MAX];
    char radio[ALARM_RADIO_MAX];
} alarm_v1_t;

int alarm_load(alarm_t *a)
{
    nvs_handle_t h;
    if (nvs_open(ALARM_NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return 0;
    }
    alarm_t got[ALARM_MAX];
    size_t len = sizeof(got), count = 0;
    const esp_err_t found = nvs_get_blob(h, ALARM_NVS_KEY, got, &len);
    if (found == ESP_OK) {
        count = len % sizeof(alarm_t) == 0 ? len / sizeof(alarm_t) : 0; /* 1 byte: none */
    } else if (found == ESP_ERR_NVS_NOT_FOUND) {
        alarm_v1_t old[ALARM_MAX];
        len = sizeof(old);
        if (nvs_get_blob(h, ALARM_NVS_KEY_V1, old, &len) == ESP_OK && len % sizeof(alarm_v1_t) == 0) {
            count = len / sizeof(alarm_v1_t);
            for (size_t i = 0; i < count; i++) {
                got[i] = (alarm_t){ .on = old[i].on, .hour = old[i].hour, .minute = old[i].minute,
                                    .days = old[i].days, .every = old[i].every, .parity = old[i].parity,
                                    .volume = old[i].volume, .vol_start = old[i].volume };
                memcpy(got[i].room, old[i].room, sizeof(got[i].room));
                memcpy(got[i].radio, old[i].radio, sizeof(got[i].radio));
            }
        }
    }
    int n = 0;
    {
        for (size_t i = 0; i < count; i++) {
            got[i].room[ALARM_ROOM_MAX - 1] = '\0';
            got[i].radio[ALARM_RADIO_MAX - 1] = '\0';
            if (alarm_valid(&got[i])) {
                a[n++] = got[i];
            }
        }
    }
    nvs_close(h);
    return n;
}

esp_err_t alarm_save(const alarm_t *a, int n)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ALARM_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    /* None as one byte, not as no key: the key there means 1.43's list
     * (left for a firmware rolled back to it) is not read again. */
    static const uint8_t none = 0;
    err = n > 0 ? nvs_set_blob(h, ALARM_NVS_KEY, a, (size_t)n * sizeof(alarm_t))
                : nvs_set_blob(h, ALARM_NVS_KEY, &none, 1);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

int32_t alarm_pause_load(void)
{
    nvs_handle_t h;
    int32_t day = 0;
    if (nvs_open(ALARM_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_i32(h, ALARM_NVS_PAUSE, &day);
        nvs_close(h);
    }
    return day > 0 ? day : 0;
}

esp_err_t alarm_pause_save(int32_t day)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ALARM_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = day > 0 ? nvs_set_i32(h, ALARM_NVS_PAUSE, day) : nvs_erase_key(h, ALARM_NVS_PAUSE);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

cJSON *alarm_to_json(const alarm_t *a, int n)
{
    cJSON *list = cJSON_CreateArray();
    for (int i = 0; list != NULL && i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        if (o == NULL) {
            cJSON_Delete(list);
            return NULL;
        }
        char hm[8];
        snprintf(hm, sizeof(hm), "%02u:%02u", (unsigned)(a[i].hour % 24), (unsigned)(a[i].minute % 60));
        cJSON_AddBoolToObject(o, "on", a[i].on);
        cJSON_AddStringToObject(o, "time", hm);
        cJSON *days = cJSON_AddArrayToObject(o, "days");
        for (int d = 0; d < 7; d++) {
            if (a[i].days & (1 << d)) {
                cJSON_AddItemToArray(days, cJSON_CreateNumber(d + 1)); /* ISO: Monday 1 */
            }
        }
        cJSON_AddNumberToObject(o, "every_weeks", a[i].every);
        cJSON_AddNumberToObject(o, "week_parity", a[i].parity);
        cJSON_AddNumberToObject(o, "volume", a[i].volume);
        cJSON_AddNumberToObject(o, "start_volume", a[i].vol_start);
        cJSON_AddNumberToObject(o, "fade_s", a[i].fade_s);
        cJSON_AddStringToObject(o, "room", a[i].room);
        cJSON_AddStringToObject(o, "radio", a[i].radio);
        cJSON_AddItemToArray(list, o);
    }
    return list;
}

static bool num(const cJSON *o, const char *name, int lo, int hi, int *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, name);
    if (!cJSON_IsNumber(v) || v->valuedouble < lo || v->valuedouble > hi) {
        return false;
    }
    *out = (int)v->valuedouble;
    return true;
}

static bool str(const cJSON *o, const char *name, char *out, size_t len)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, name);
    if (!cJSON_IsString(v) || v->valuestring == NULL || strlen(v->valuestring) >= len) {
        return false;
    }
    snprintf(out, len, "%s", v->valuestring);
    return true;
}

int alarm_from_json(const cJSON *json, alarm_t *a, char *err, size_t err_len)
{
    if (!cJSON_IsArray(json) || cJSON_GetArraySize(json) > ALARM_MAX) {
        snprintf(err, err_len, "Alarmene i filen er ikke en liste med h\xC3\xB8yst %d.", ALARM_MAX);
        return -1;
    }
    int n = 0;
    const cJSON *o;
    cJSON_ArrayForEach(o, json)
    {
        alarm_t x = { 0 };
        int hour = -1, minute = -1, every = 0, parity = 0, volume = 0;
        const cJSON *t = cJSON_GetObjectItemCaseSensitive(o, "time");
        const cJSON *days = cJSON_GetObjectItemCaseSensitive(o, "days");
        bool ok = cJSON_IsString(t) && t->valuestring != NULL && strlen(t->valuestring) == 5 &&
                  sscanf(t->valuestring, "%2d:%2d", &hour, &minute) == 2 && hour >= 0 && hour < 24 &&
                  minute >= 0 && minute < 60 && cJSON_IsArray(days) &&
                  num(o, "every_weeks", 1, 2, &every) && num(o, "volume", 1, 100, &volume) &&
                  str(o, "room", x.room, sizeof(x.room)) && str(o, "radio", x.radio, sizeof(x.radio));
        num(o, "week_parity", 0, 1, &parity);
        int vol_start = -1, fade = 0; /* not in a 1.43 backup: the volume at once */
        num(o, "start_volume", 1, 100, &vol_start);
        num(o, "fade_s", 0, ALARM_FADE_MAX, &fade);
        const cJSON *d;
        cJSON_ArrayForEach(d, days)
        {
            if (!cJSON_IsNumber(d) || d->valuedouble < 1 || d->valuedouble > 7) {
                ok = false;
            } else {
                x.days |= (uint8_t)(1 << ((int)d->valuedouble - 1));
            }
        }
        x.on = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "on")) ? 1 : 0;
        x.hour = (uint8_t)hour;
        x.minute = (uint8_t)minute;
        x.every = (uint8_t)every;
        x.parity = (uint8_t)parity;
        x.volume = (uint8_t)volume;
        x.vol_start = (uint8_t)(vol_start > 0 ? vol_start : volume);
        x.fade_s = (uint16_t)fade;
        if (!ok || !alarm_valid(&x)) {
            snprintf(err, err_len, "Alarm %d i filen er ikke hel.", n + 1);
            return -1;
        }
        a[n++] = x;
    }
    return n;
}
