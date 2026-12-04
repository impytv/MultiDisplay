#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "aurora_client.h"
#include "nb_text.h"
#include "yr_client.h"

#include "cJSON.h"
#include "esp_log.h"

static const char *TAG = "aurora_client";

#define AURORA_HTTP_TIMEOUT_MS  15000
#define AURORA_MAX_RESPONSE_LEN (96 * 1024) /* about 18 KB */

/* {"shortIntervals":[{"start":"2026-10-06T20:00:00+02:00","end":...,
 *  "kpIndex":2,"auroraValue":0.22,"condition":{"id":"low_activity",...},
 *  "sunlight":{"id":"night"},
 *  "cloudCover":{"value":94,...}}, ...]} */
bool aurora_parse(const char *json, aurora_t *out)
{
    memset(out, 0, sizeof(*out));
    json_use_psram();
    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        ESP_LOGE(TAG, "Failed to parse JSON response");
        return false;
    }
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(root, "shortIntervals");
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list)
    {
        if (out->count >= AURORA_MAX_HOURS) {
            break;
        }
        const cJSON *start = cJSON_GetObjectItemCaseSensitive(it, "start");
        const cJSON *end = cJSON_GetObjectItemCaseSensitive(it, "end");
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(it, "auroraValue");
        const cJSON *kp = cJSON_GetObjectItemCaseSensitive(it, "kpIndex");
        const cJSON *sun = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(it, "sunlight"), "id");
        const cJSON *cond =
            cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(it, "condition"), "id");
        const cJSON *cloud =
            cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(it, "cloudCover"), "value");
        if (!cJSON_IsString(start) || !cJSON_IsString(end) || !cJSON_IsNumber(value)) {
            continue;
        }
        aurora_hour_t *h = &out->hours[out->count];
        h->start = iso8601_to_epoch(start->valuestring);
        h->end = iso8601_to_epoch(end->valuestring);
        if (h->start == 0 || h->end <= h->start) {
            continue;
        }
        h->value = (float)value->valuedouble;
        h->kp = cJSON_IsNumber(kp) && kp->valuedouble >= 0 && kp->valuedouble <= 9 ? (uint8_t)kp->valuedouble : 0;
        /* Unknown cloud counts as overcast, unknown light as day. */
        h->cloud = cJSON_IsNumber(cloud) && cloud->valuedouble >= 0 && cloud->valuedouble <= 100
                       ? (uint8_t)(cloud->valuedouble + 0.5)
                       : 100;
        h->dark = cJSON_IsString(sun) && strcmp(sun->valuestring, "day") != 0;
        /* Yr's own grading where it gives one: a level above these (as
         * "high_activity") counts, even one it adds later. */
        h->active = cJSON_IsString(cond) && cond->valuestring[0]
                        ? strcmp(cond->valuestring, "no_activity") != 0 && strcmp(cond->valuestring, "low_activity") != 0
                        : h->value >= AURORA_MIN_VALUE;
        out->count++;
    }
    out->valid = cJSON_IsArray(list);
    cJSON_Delete(root);
    if (!out->valid) {
        ESP_LOGE(TAG, "No \"shortIntervals\" in response");
    }
    return out->valid;
}

esp_err_t aurora_client_fetch(double lat, double lon, aurora_t *out, http_cache_t *cache)
{
    char url[128];
    snprintf(url, sizeof(url), "https://www.yr.no/api/v0/locations/%.4f,%.4f/auroraforecast", lat, lon);
    char *body = NULL;
    esp_err_t err = http_get_body_cached(url, yr_client_user_agent(), AURORA_HTTP_TIMEOUT_MS,
                                         AURORA_MAX_RESPONSE_LEN, &body, TAG, cache, false);
    if (err != ESP_OK) {
        return err;
    }
    const bool ok = aurora_parse(body, out);
    free(body);
    if (!ok && cache != NULL) {
        memset(cache, 0, sizeof(*cache));
    }
    return ok ? ESP_OK : ESP_FAIL;
}

/* "i kveld", "i natt", "i morgen", "i morgen kveld", "lørdag kveld", "natt
 * til søndag" - when `t` is, from `now`. */
void aurora_when_words(time_t t, time_t now, char *out, size_t len)
{
    struct tm lt;
    localtime_r(&t, &lt);
    const int64_t diff = nb_day_number(t) - nb_day_number(now);
    const int h = lt.tm_hour;
    if (diff == 0) {
        snprintf(out, len, "%s", h >= 18 ? "i kveld" : h < 6 ? "i natt" : "i dag");
    } else if (diff == 1 && h < 6) {
        /* "I natt" from the evening before; from the small hours it is the
         * next night. */
        struct tm n;
        localtime_r(&now, &n);
        if (n.tm_hour >= 12) {
            snprintf(out, len, "i natt");
        } else {
            snprintf(out, len, "natt til %s", NB_WEEKDAY[lt.tm_wday]);
        }
    } else if (diff == 1) {
        snprintf(out, len, "%s", h >= 18 ? "i morgen kveld" : "i morgen");
    } else if (h < 6) {
        snprintf(out, len, "natt til %s", NB_WEEKDAY[lt.tm_wday]);
    } else {
        snprintf(out, len, "%s%s", NB_WEEKDAY[lt.tm_wday], h >= 18 ? " kveld" : "");
    }
}

/* The headline: the next good window, or why there is none. */
void aurora_headline(const aurora_t *a, time_t now, char *out, size_t len, bool *good_now)
{
    *good_now = false;
    int first = -1, last = -1;
    for (int i = 0; i < a->count; i++) {
        if (a->hours[i].end <= now) {
            continue;
        }
        if (aurora_good(&a->hours[i]) && (first < 0 || i - first < 12)) {
            if (first < 0) {
                first = i;
            }
            last = i; /* at most 12 hours: a clear polar night may run for days */
        } else if (first >= 0) {
            break;
        }
    }
    if (first >= 0) {
        struct tm s, e;
        const time_t ts = (time_t)a->hours[first].start, te = (time_t)a->hours[last].end;
        localtime_r(&ts, &s);
        localtime_r(&te, &e);
        if (ts <= now) {
            *good_now = true;
            snprintf(out, len, "Gode sjanser n\xC3\xA5, til kl. %02d", e.tm_hour);
        } else {
            char when[32];
            aurora_when_words(ts, now, when, sizeof(when));
            snprintf(out, len, "Gode sjanser %s kl. %02d\xE2\x80\x93%02d", when, s.tm_hour, e.tm_hour);
        }
        return;
    }
    /* None: what stands in the way, most often, in the dark hours ahead. */
    int dark = 0, active_dark = 0;
    for (int i = 0; i < a->count; i++) {
        const aurora_hour_t *h = &a->hours[i];
        if (h->end > now && h->dark) {
            dark++;
            active_dark += h->active;
        }
    }
    if (dark == 0) {
        snprintf(out, len, "For lyst til nordlys n\xC3\xA5");
    } else if (active_dark > 0) {
        snprintf(out, len, "Aktivitet ventes, men det er skyet");
    } else {
        snprintf(out, len, "Lite nordlys ventet de neste d\xC3\xB8gnene");
    }
}
