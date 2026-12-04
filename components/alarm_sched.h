#ifndef _ALARM_SCHED_H_
#define _ALARM_SCHED_H_

/* The display's alarms (at most ALARM_MAX), set on the alarm page
 * (/alarmer, main/alarm.c): a radio channel started on a Sonos speaker at
 * a time of day, on some days of the week, every week or every other
 * week, at a set volume - reached at once, or rising to it from a start
 * volume over a fade-in time. One ring can be skipped, and all of them
 * paused till a date. Kept in NVS (namespace "alarm").
 *
 * Plain C apart from NVS, tested on the host; the times are local, by the
 * TZ set in main.c. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "cJSON.h"
#include "esp_err.h"

#define ALARM_MAX      3
#define ALARM_ROOM_MAX 48 /* as sonos_room_t's name */
#define ALARM_RADIO_MAX 24
#define ALARM_VOLUME_DEFAULT 20
#define ALARM_FADE_MAX 3600 /* s */
#define ALARM_SNOOZE_S 540  /* "Slumre": nine minutes */

/* Days of the week, Monday first. */
#define ALARM_MON 0x01
#define ALARM_SUN 0x40
#define ALARM_WORKDAYS 0x1F
#define ALARM_ALL_DAYS 0x7F

typedef struct {
    uint8_t on;
    uint8_t hour, minute;
    uint8_t days;   /* ALARM_MON << (0 = Monday ... 6 = Sunday) */
    uint8_t every;  /* 1: every week, 2: every other week */
    uint8_t parity; /* every other week: the weeks with alarm_week_parity() this */
    uint8_t volume;    /* 1-100; with a fade-in, the volume it ends at */
    uint8_t vol_start; /* 1-100: the volume a fade-in starts at */
    char room[ALARM_ROOM_MAX];   /* the Sonos room's name */
    char radio[ALARM_RADIO_MAX]; /* the channel: a key of sonos_radios() */
    uint16_t fade_s;   /* 0: the volume at once; else rising to it over this */
    uint16_t pad;
    uint32_t skip_at;  /* a ring left out ("Hopp over neste"): its time; 0 = none */
} alarm_t;

/* Whether `a` is whole: a time, some days, a room and a channel (the
 * channel only checked to be a key's characters). */
bool alarm_valid(const alarm_t *a);

/* The week `t` (local) is in, counted from the week of 1970-01-01, odd or
 * even: what every other week alternates on, also across New Year (ISO
 * week numbers don't: week 53 is followed by week 1). */
int alarm_week_parity(time_t t);

/* The ISO week number of `t` (local), 1-53. */
int alarm_iso_week(time_t t);

/* The next time `a` rings strictly after `after`; 0 if it is off or
 * never does. A time skipped by summer time rings at the hour after. */
time_t alarm_next(const alarm_t *a, time_t after);

/* The next time `a` really rings strictly after `after`: as alarm_next,
 * but not its skipped ring, nor on a day up to and including `pause_day`
 * (local days since 1970-01-01; 0 = no pause). */
time_t alarm_next_ring(const alarm_t *a, time_t after, int32_t pause_day);

/* Whether a ring of `a` at `t` is left out: skipped, or paused. */
bool alarm_left_out(const alarm_t *a, time_t t, int32_t pause_day);

/* The local day of `t`, as days since 1970-01-01 (for the pause). */
int32_t alarm_day_of(time_t t);

/* `days` as text: "hver dag", "mandag-fredag", "lørdag og søndag",
 * "man, ons, fre", "tirsdag". */
void alarm_days_text(uint8_t days, char *out, size_t len);

/* Load the alarms saved into a[ALARM_MAX] (those not valid left out);
 * their count. */
int alarm_load(alarm_t *a);

/* Save n alarms. */
esp_err_t alarm_save(const alarm_t *a, int n);

/* The pause: the last day (alarm_day_of) the alarms don't ring; 0 = none. */
int32_t alarm_pause_load(void);
esp_err_t alarm_pause_save(int32_t day);

/* For the settings backup: the alarms as a JSON array, and back (at most
 * ALARM_MAX, those not valid refused); -1 with a reason in err if `json`
 * isn't such a list. */
cJSON *alarm_to_json(const alarm_t *a, int n);
int alarm_from_json(const cJSON *json, alarm_t *a, char *err, size_t err_len);

#endif
