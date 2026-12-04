#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

#include "yr_client.h"

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"

#include "http_util.h"
#include "nb_text.h"

static const char *TAG = "yr_client";

#define YR_HTTP_TIMEOUT_MS   15000
#define YR_MAX_RESPONSE_LEN  (512 * 1024) /* safety cap against a runaway server */

/* Fetched with http_util's http_get_body, which sets no
 * crt_bundle_attach/cacert: esp-tls then configures MBEDTLS_SSL_VERIFY_NONE
 * (its documented behavior with no CA configured), skipping certificate
 * verification. Chosen deliberately - the HARICA/GEANT chain behind
 * api.met.no needs a 4096-bit RSA verify that doesn't reliably fit in this
 * board's internal RAM once LVGL+FreeType+WiFi have their share, and this is
 * a read-only fetch of public weather data, not a channel carrying secrets. */

/* Precipitation/symbol are reported for a period following the instant
 * (next_1_hours, falling back to next_6_hours/next_12_hours when the
 * 1-hour breakdown isn't available for that time step, e.g. further out
 * in the 9-day forecast). Amounts from a wider period are not rescaled -
 * they are still the best available estimate for "upcoming precipitation"
 * at that point. */
static void parse_period_fallback(cJSON *data, float *out_precip_mm, float *out_precip_min_mm,
                                  float *out_precip_max_mm, char *out_symbol, size_t symbol_len)
{
    static const char *periods[] = { "next_1_hours", "next_6_hours", "next_12_hours" };

    for (size_t i = 0; i < sizeof(periods) / sizeof(periods[0]); i++) {
        cJSON *period = cJSON_GetObjectItemCaseSensitive(data, periods[i]);
        if (period == NULL) {
            continue;
        }

        cJSON *details = cJSON_GetObjectItemCaseSensitive(period, "details");
        cJSON *precip = cJSON_GetObjectItemCaseSensitive(details, "precipitation_amount");
        if (cJSON_IsNumber(precip)) {
            *out_precip_mm = (float)precip->valuedouble;
        }
        /* MET's forecast uncertainty range for the same period - min/max, not
         * always present (e.g. missing this far out even when the point
         * estimate above is). Default to the point estimate (no bar behind
         * it worth drawing) unless both are actually reported. */
        cJSON *precip_min = cJSON_GetObjectItemCaseSensitive(details, "precipitation_amount_min");
        cJSON *precip_max = cJSON_GetObjectItemCaseSensitive(details, "precipitation_amount_max");
        if (cJSON_IsNumber(precip_min) && cJSON_IsNumber(precip_max)) {
            *out_precip_min_mm = (float)precip_min->valuedouble;
            *out_precip_max_mm = (float)precip_max->valuedouble;
        } else {
            *out_precip_min_mm = *out_precip_mm;
            *out_precip_max_mm = *out_precip_mm;
        }

        cJSON *summary = cJSON_GetObjectItemCaseSensitive(period, "summary");
        cJSON *symbol = cJSON_GetObjectItemCaseSensitive(summary, "symbol_code");
        if (cJSON_IsString(symbol)) {
            snprintf(out_symbol, symbol_len, "%s", symbol->valuestring);
        }

        return;
    }
}


/* Broken-down local time for an ISO8601 UTC timestamp, honouring the TZ the
 * app set (Europe/Oslo, so CET/CEST incl. DST). Returns false if unparseable. */
static bool iso_utc_to_local(const char *iso_utc, struct tm *out_local)
{
    int64_t epoch = iso8601_to_epoch(iso_utc);
    if (epoch <= 0) {
        return false;
    }
    time_t t = (time_t)epoch;
    localtime_r(&t, out_local);
    return true;
}

/* Fill "HH:MM" (Europe/Oslo local time) from an ISO8601 UTC timestamp. */
static void format_local_hm(const char *time_str, char *out, size_t out_len)
{
    struct tm local;
    if (iso_utc_to_local(time_str, &local)) {
        snprintf(out, out_len, "%02d:%02d", local.tm_hour, local.tm_min);
    } else {
        out[0] = '\0';
    }
}

/* Axis label: "HH:MM" in local time, plus a flag for the entry that lands on
 * local midnight (the start of a new day along the x-axis). */
static void extract_hour_minute(const char *time_str, char *out, size_t out_len, bool *is_first_of_day)
{
    struct tm local;
    if (!iso_utc_to_local(time_str, &local)) {
        out[0] = '\0';
        *is_first_of_day = false;
        return;
    }

    snprintf(out, out_len, "%02d:%02d", local.tm_hour, local.tm_min);
    *is_first_of_day = (local.tm_hour == 0);
}

static float num_at(const cJSON *o, const char *k, float fallback)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? (float)v->valuedouble : fallback;
}

/* Sum the whole timeseries (about nine days: hourly, then 6-hourly) up per
 * local day. Precipitation: each step's own period - next_1_hours where the
 * steps are hourly, next_6_hours after - so nothing is counted twice. */
static void parse_days(const cJSON *timeseries, yr_forecast_t *out)
{
    int best_dist[YR_DAYS];
    const cJSON *entry;
    out->day_count = 0;
    cJSON_ArrayForEach(entry, timeseries)
    {
        const cJSON *time = cJSON_GetObjectItemCaseSensitive(entry, "time");
        const int64_t t = iso8601_to_epoch(cJSON_IsString(time) ? time->valuestring : NULL);
        if (t <= 0) {
            continue;
        }
        const time_t tt = (time_t)t;
        struct tm lt;
        localtime_r(&tt, &lt);
        const int hour = lt.tm_hour;
        const int64_t day = (int64_t)nb_midnight(tt, 0);

        int d = out->day_count - 1;
        if (d < 0 || out->days[d].start != day) {
            if (d >= 0 && day < out->days[d].start) {
                continue; /* out of order */
            }
            if (out->day_count == YR_DAYS) {
                break;
            }
            d = out->day_count++;
            yr_day_t *nd = &out->days[d];
            memset(nd, 0, sizeof(*nd));
            nd->start = day;
            nd->temp_max_c = -1000.0f;
            nd->temp_min_c = 1000.0f;
            best_dist[d] = 99;
        }
        yr_day_t *dy = &out->days[d];
        const cJSON *data = cJSON_GetObjectItemCaseSensitive(entry, "data");
        const cJSON *inst = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(data, "instant"),
                                                             "details");
        const float temp = num_at(inst, "air_temperature", NAN);
        if (!isnan(temp)) {
            dy->temp_max_c = fmaxf(dy->temp_max_c, temp);
            dy->temp_min_c = fminf(dy->temp_min_c, temp);
        }
        dy->wind_max_ms = fmaxf(dy->wind_max_ms, num_at(inst, "wind_speed", 0.0f));
        dy->gust_max_ms = fmaxf(dy->gust_max_ms, num_at(inst, "wind_speed_of_gust", 0.0f));
        dy->uv_max = fmaxf(dy->uv_max, num_at(inst, "ultraviolet_index_clear_sky", 0.0f));

        const cJSON *h1 = cJSON_GetObjectItemCaseSensitive(data, "next_1_hours");
        const cJSON *h6 = cJSON_GetObjectItemCaseSensitive(data, "next_6_hours");
        const cJSON *h6d = cJSON_GetObjectItemCaseSensitive(h6, "details");
        const cJSON *pd = h1 != NULL ? cJSON_GetObjectItemCaseSensitive(h1, "details") : h6d;
        if (h1 != NULL || h6 != NULL) {
            const float mm = num_at(pd, "precipitation_amount", 0.0f);
            dy->precip_mm += mm;
            dy->precip_max_mm += fmaxf(mm, num_at(pd, "precipitation_amount_max", mm));
        }
        if (h1 == NULL && h6 != NULL) {
            /* The 6-hour extremes cover hours the samples don't. */
            const float mx = num_at(h6d, "air_temperature_max", NAN), mn = num_at(h6d, "air_temperature_min", NAN);
            if (!isnan(mx)) {
                dy->temp_max_c = fmaxf(dy->temp_max_c, mx);
            }
            if (!isnan(mn)) {
                dy->temp_min_c = fminf(dy->temp_min_c, mn);
            }
        }
        /* The day's symbol: the 6-hour one starting nearest midday. */
        const cJSON *sym = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(h6, "summary"),
                                                            "symbol_code");
        const int dist = abs(hour - 12);
        if (cJSON_IsString(sym) && dist < best_dist[d]) {
            best_dist[d] = dist;
            snprintf(dy->symbol_code, sizeof(dy->symbol_code), "%s", sym->valuestring);
        }
    }
    /* A day with no temperature at all isn't worth a card. */
    while (out->day_count > 0 && out->days[out->day_count - 1].temp_max_c < -999.0f) {
        out->day_count--;
    }
}

/* The numbers parse_forecast reads; drop_unused_numbers leaves out the rest. */
static const char *const FORECAST_NUMBERS[] = {
    "air_temperature",      "air_temperature_max",      "air_temperature_min",
    "precipitation_amount", "precipitation_amount_max", "precipitation_amount_min",
    "wind_from_direction",  "wind_speed",               "wind_speed_of_gust",
    "ultraviolet_index_clear_sky",
};

static bool keep_number(const char *name, size_t len)
{
    for (size_t i = 0; i < sizeof(FORECAST_NUMBERS) / sizeof(FORECAST_NUMBERS[0]); i++) {
        if (strlen(FORECAST_NUMBERS[i]) == len && memcmp(FORECAST_NUMBERS[i], name, len) == 0) {
            return true;
        }
    }
    return false;
}

/* Take the "name":number members that parse_forecast doesn't read out of
 * `json`, in place. The complete forecast has about 40 numbers an hour
 * (pressure, humidity, clouds, percentiles...) and the display reads 9;
 * leaving the rest out keeps cJSON's tree about 110 KB smaller, which a
 * screen with ~350 KB of PSRAM free needs. MET sends JSON without spaces;
 * a member written with them is simply kept. */
static void drop_unused_numbers(char *json)
{
    char *r = json, *w = json;
    while (*r != '\0') {
        if (*r != '"') {
            *w++ = *r++;
            continue;
        }
        char *end = r + 1; /* the string's closing quote */
        while (*end != '\0' && *end != '"') {
            end += (end[1] != '\0' && *end == '\\') ? 2 : 1;
        }
        if (*end == '\0') {
            break; /* cut off: cJSON will say so */
        }
        const char *val = end + 1;
        if (*val == ':' && (val[1] == '-' || (val[1] >= '0' && val[1] <= '9')) &&
            !keep_number(r + 1, (size_t)(end - r - 1))) {
            val += 1;
            while (*val != '\0' && strchr("+-.eE0123456789", *val) != NULL) {
                val++;
            }
            if (*val == ',') {
                val++;
            } else if (w > json && w[-1] == ',') {
                w--; /* the last member: its comma before goes instead */
            }
            r = (char *)val;
            continue;
        }
        const size_t n = (size_t)(end + 1 - r);
        memmove(w, r, n);
        w += n;
        r = end + 1;
    }
    memmove(w, r, strlen(r) + 1);
}

static bool parse_forecast(char *json, yr_forecast_t *out)
{
    json_use_psram();
    drop_unused_numbers(json);
    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        ESP_LOGE(TAG, "Failed to parse JSON response");
        return false;
    }

    bool ok = false;
    cJSON *properties = cJSON_GetObjectItemCaseSensitive(root, "properties");

    cJSON *meta = cJSON_GetObjectItemCaseSensitive(properties, "meta");
    cJSON *updated_at = cJSON_GetObjectItemCaseSensitive(meta, "updated_at");
    if (cJSON_IsString(updated_at)) {
        snprintf(out->updated_time, sizeof(out->updated_time), "%s", updated_at->valuestring);
        format_local_hm(updated_at->valuestring, out->updated_hour_minute,
                        sizeof(out->updated_hour_minute));
    }

    cJSON *timeseries = cJSON_GetObjectItemCaseSensitive(properties, "timeseries");
    if (!cJSON_IsArray(timeseries) || cJSON_GetArraySize(timeseries) == 0) {
        ESP_LOGE(TAG, "No timeseries entries in response");
        goto done;
    }

    int n = 0;
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, timeseries)
    {
        if (n >= YR_FORECAST_BASE_POINTS) {
            break;
        }

        yr_forecast_point_t *point = &out->points[n];
        memset(point, 0, sizeof(*point));

        cJSON *time = cJSON_GetObjectItemCaseSensitive(entry, "time");
        const char *time_str = cJSON_IsString(time) ? time->valuestring : NULL;
        extract_hour_minute(time_str, point->hour_minute, sizeof(point->hour_minute),
                             &point->is_first_of_day);
        point->epoch_utc = iso8601_to_epoch(time_str);

        cJSON *data = cJSON_GetObjectItemCaseSensitive(entry, "data");
        cJSON *instant = cJSON_GetObjectItemCaseSensitive(data, "instant");
        cJSON *instant_details = cJSON_GetObjectItemCaseSensitive(instant, "details");

        cJSON *temp = cJSON_GetObjectItemCaseSensitive(instant_details, "air_temperature");
        if (!cJSON_IsNumber(temp)) {
            /* No point in keeping a forecast entry with no temperature. */
            continue;
        }
        point->air_temperature_c = (float)temp->valuedouble;

        cJSON *wind = cJSON_GetObjectItemCaseSensitive(instant_details, "wind_speed");
        if (cJSON_IsNumber(wind)) {
            point->wind_speed_ms = (float)wind->valuedouble;
        }
        cJSON *gust = cJSON_GetObjectItemCaseSensitive(instant_details, "wind_speed_of_gust");
        if (cJSON_IsNumber(gust)) {
            point->wind_speed_of_gust_ms = (float)gust->valuedouble;
        }
        cJSON *wind_dir = cJSON_GetObjectItemCaseSensitive(instant_details, "wind_from_direction");
        if (cJSON_IsNumber(wind_dir)) {
            point->wind_from_deg = (float)wind_dir->valuedouble;
        }

        parse_period_fallback(data, &point->precipitation_mm, &point->precipitation_min_mm,
                              &point->precipitation_max_mm, point->symbol_code, sizeof(point->symbol_code));

        n++;
    }

    if (n == 0) {
        ESP_LOGE(TAG, "No usable timeseries entries in response");
        goto done;
    }

    out->point_count = n;
    parse_days(timeseries, out);
    out->valid = true;
    ok = true;

done:
    cJSON_Delete(root);
    return ok;
}

/* The User-Agent MET asks for: the app and a contact (see the setup page). */
static char s_user_agent[96];

float yr_feels_like_c(float air_c, float wind_ms)
{
    const float kmh = wind_ms * 3.6f;
    if (air_c > 10.0f || kmh < 4.8f) {
        return air_c;
    }
    const float v = powf(kmh, 0.16f);
    const float wc = 13.12f + 0.6215f * air_c - 11.37f * v + 0.3965f * air_c * v;
    return wc < air_c ? wc : air_c;
}

void yr_client_set_contact_email(const char *email)
{
    if (email == NULL || email[0] == '\0') {
        s_user_agent[0] = '\0';
    } else {
        snprintf(s_user_agent, sizeof(s_user_agent), "MultiDisplay/1.0 (%s)", email);
    }
}

const char *yr_client_user_agent(void)
{
    return s_user_agent[0] ? s_user_agent : CONFIG_MULTIDISPLAY_USER_AGENT;
}


esp_err_t yr_client_fetch_forecast(double lat, double lon, yr_forecast_t *out, http_cache_t *cache, bool force)
{

    /* "complete", not "compact": the wind chart wants wind_speed_of_gust,
     * which compact strips out. ~90 KB vs ~37 KB for a 9-day forecast -
     * well under YR_MAX_RESPONSE_LEN, and only the first YR_FORECAST_BASE_POINTS
     * entries are kept regardless. */
    char url[192];
    snprintf(url, sizeof(url),
             "https://api.met.no/weatherapi/locationforecast/2.0/complete?lat=%.4f&lon=%.4f",
             lat, lon);

    char *body = NULL;
    esp_err_t err = http_get_body_cached(url, yr_client_user_agent(), YR_HTTP_TIMEOUT_MS, YR_MAX_RESPONSE_LEN, &body,
                                         TAG, cache, force);
    if (err != ESP_OK) {
        return err;
    }

    memset(out, 0, sizeof(*out));
    bool ok = parse_forecast(body, out);
    free(body);
    if (!ok && cache != NULL) {
        memset(cache, 0, sizeof(*cache)); /* ask for all of it next time */
    }
    return ok ? ESP_OK : ESP_FAIL;
}

static bool parse_nowcast(const char *json, yr_nowcast_t *out)
{
    json_use_psram();
    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        ESP_LOGE(TAG, "Failed to parse nowcast JSON");
        return false;
    }

    bool ok = false;
    cJSON *properties = cJSON_GetObjectItemCaseSensitive(root, "properties");
    cJSON *meta = cJSON_GetObjectItemCaseSensitive(properties, "meta");

    cJSON *radar = cJSON_GetObjectItemCaseSensitive(meta, "radar_coverage");
    out->radar_ok = (cJSON_IsString(radar) && strcmp(radar->valuestring, "ok") == 0);

    cJSON *updated_at = cJSON_GetObjectItemCaseSensitive(meta, "updated_at");
    if (cJSON_IsString(updated_at)) {
        format_local_hm(updated_at->valuestring, out->updated_hour_minute,
                        sizeof(out->updated_hour_minute));
    }

    cJSON *timeseries = cJSON_GetObjectItemCaseSensitive(properties, "timeseries");
    if (!cJSON_IsArray(timeseries) || cJSON_GetArraySize(timeseries) == 0) {
        ESP_LOGE(TAG, "No nowcast timeseries entries");
        goto done;
    }

    int n = 0;
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, timeseries)
    {
        if (n >= YR_NOWCAST_MAX_POINTS) {
            break;
        }

        yr_nowcast_point_t *point = &out->points[n];
        memset(point, 0, sizeof(*point));

        cJSON *time = cJSON_GetObjectItemCaseSensitive(entry, "time");
        const char *time_str = cJSON_IsString(time) ? time->valuestring : NULL;
        extract_hour_minute(time_str, point->hour_minute, sizeof(point->hour_minute),
                             &point->is_first_of_day);
        point->epoch_utc = iso8601_to_epoch(time_str);
        if (point->epoch_utc < 0) {
            continue;
        }

        cJSON *data = cJSON_GetObjectItemCaseSensitive(entry, "data");
        cJSON *instant = cJSON_GetObjectItemCaseSensitive(data, "instant");
        cJSON *idetails = cJSON_GetObjectItemCaseSensitive(instant, "details");

        cJSON *rate = cJSON_GetObjectItemCaseSensitive(idetails, "precipitation_rate");
        cJSON *temp = cJSON_GetObjectItemCaseSensitive(idetails, "air_temperature");
        /* With the radar up, every real step carries a rate; skip anything
         * that doesn't. With it down ("temporarily unavailable"), there is
         * one step with no rate but still the temperature now (the clock
         * screen's); the rates aren't read then (radar_ok false). */
        if (!cJSON_IsNumber(rate) && (out->radar_ok || !cJSON_IsNumber(temp))) {
            continue;
        }
        point->precipitation_rate = cJSON_IsNumber(rate) ? (float)rate->valuedouble : 0.0f;

        if (cJSON_IsNumber(temp)) {
            point->air_temperature_c = (float)temp->valuedouble;
            point->has_instant_details = true;

            cJSON *wind = cJSON_GetObjectItemCaseSensitive(idetails, "wind_speed");
            if (cJSON_IsNumber(wind)) {
                point->wind_speed_ms = (float)wind->valuedouble;
            }
            cJSON *apparent = cJSON_GetObjectItemCaseSensitive(idetails, "apparent_air_temperature");
            if (cJSON_IsNumber(apparent)) {
                point->apparent_c = (float)apparent->valuedouble;
                point->has_apparent = true;
            }
            cJSON *gust = cJSON_GetObjectItemCaseSensitive(idetails, "wind_speed_of_gust");
            if (cJSON_IsNumber(gust)) {
                point->wind_speed_of_gust_ms = (float)gust->valuedouble;
            }
            cJSON *wind_dir = cJSON_GetObjectItemCaseSensitive(idetails, "wind_from_direction");
            if (cJSON_IsNumber(wind_dir)) {
                point->wind_from_deg = (float)wind_dir->valuedouble;
            }
        }

        cJSON *n1h = cJSON_GetObjectItemCaseSensitive(data, "next_1_hours");
        cJSON *summary = cJSON_GetObjectItemCaseSensitive(n1h, "summary");
        cJSON *symbol = cJSON_GetObjectItemCaseSensitive(summary, "symbol_code");
        if (cJSON_IsString(symbol)) {
            snprintf(point->symbol_code, sizeof(point->symbol_code), "%s", symbol->valuestring);
        }

        n++;
    }

    if (n == 0) {
        ESP_LOGE(TAG, "No usable nowcast steps");
        goto done;
    }

    out->point_count = n;
    out->valid = true;
    ok = true;

done:
    cJSON_Delete(root);
    return ok;
}

yr_rain_change_t yr_rain_change(const yr_nowcast_t *nc, int64_t now, int64_t *at)
{
    *at = 0;
    if (nc == NULL || !nc->valid || !nc->radar_ok || nc->point_count < 2) {
        return YR_RAIN_NONE;
    }
    /* The step holding `now`: the last one starting at or before it. */
    int i0 = 0;
    while (i0 + 1 < nc->point_count && nc->points[i0 + 1].epoch_utc <= now) {
        i0++;
    }
    const bool wet = nc->points[i0].precipitation_rate >= YR_RAIN_MM_H;
    for (int i = i0 + 1; i < nc->point_count; i++) {
        if ((nc->points[i].precipitation_rate >= YR_RAIN_MM_H) != wet) {
            *at = nc->points[i].epoch_utc;
            return wet ? YR_RAIN_STOPS : YR_RAIN_STARTS;
        }
    }
    return wet ? YR_RAIN_ONGOING : YR_RAIN_NONE;
}

esp_err_t yr_client_fetch_nowcast(double lat, double lon, yr_nowcast_t *out, http_cache_t *cache, bool force)
{

    char url[192];
    snprintf(url, sizeof(url),
             "https://api.met.no/weatherapi/nowcast/2.0/complete?lat=%.4f&lon=%.4f",
             lat, lon);

    char *body = NULL;
    esp_err_t err = http_get_body_cached(url, yr_client_user_agent(), YR_HTTP_TIMEOUT_MS, YR_MAX_RESPONSE_LEN, &body,
                                         TAG, cache, force);
    if (err != ESP_OK) {
        return err;
    }

    memset(out, 0, sizeof(*out));
    bool ok = parse_nowcast(body, out);
    free(body);
    if (!ok && cache != NULL) {
        memset(cache, 0, sizeof(*cache));
    }
    return ok ? ESP_OK : ESP_FAIL;
}
