#ifndef _AURORA_CLIENT_H_
#define _AURORA_CLIENT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "esp_err.h"
#include "http_util.h"

/* Yr's aurora forecast for a place, an hour at a time for about the next
 * three days: what yr.no shows under "Nordlys". It is Yr's website API
 * (www.yr.no/api/v0/locations/LAT,LON/auroraforecast), not a documented
 * one: it may change without notice, and the weather screen then simply
 * shows no aurora. */

#define AURORA_MAX_HOURS 80

/* An hour worth looking up for: more than Yr's lowest activity - its
 * "condition" anything but "no_activity" and "low_activity" (low goes up
 * to about 0.33, Kp 3 in Tromsø; "high_activity" starts about 0.44), or,
 * for an hour without one, an aurora value of at least AURORA_MIN_VALUE -
 * with cloud over at most AURORA_MAX_CLOUD percent of the sky, and dark
 * (Yr's "sunlight" anything but "day"). Oslo needs a strong storm. */
#define AURORA_MIN_VALUE 0.4f
#define AURORA_MAX_CLOUD 50

typedef struct {
    int64_t start, end; /* epoch seconds */
    float value;        /* 0..1 */
    uint8_t cloud;      /* percent of the sky */
    uint8_t kp;
    bool dark;
    bool active; /* more than Yr's lowest activity (see AURORA_MIN_VALUE) */
} aurora_hour_t;

typedef struct {
    bool valid;
    int count;
    aurora_hour_t hours[AURORA_MAX_HOURS];
} aurora_t;

/* Fill `out` from Yr's JSON; false if it doesn't read as one. */
bool aurora_parse(const char *json, aurora_t *out);

/* Whether hour `h` is one to show (see AURORA_MIN_VALUE). */
static inline bool aurora_good(const aurora_hour_t *h)
{
    return h->dark && h->active && h->cloud <= AURORA_MAX_CLOUD;
}

/* Fetch the forecast for (lat, lon), as http_get_body_cached does: may be
 * HTTP_NOT_MODIFIED with `out` untouched. */
esp_err_t aurora_client_fetch(double lat, double lon, aurora_t *out, http_cache_t *cache);

/* For the aurora screen: "i kveld", "i natt", "i morgen kveld", "lørdag
 * kveld", "natt til søndag" - when `t` is, seen from `now`. */
void aurora_when_words(time_t t, time_t now, char *out, size_t len);

/* The aurora screen's headline from `a` at `now`: the next run of good
 * hours ("Gode sjanser i kveld kl. 21–01", "Gode sjanser nå, til kl. 02",
 * *good_now set), or why there is none (too light, cloud, little
 * activity). */
void aurora_headline(const aurora_t *a, time_t now, char *out, size_t len, bool *good_now);

#endif
