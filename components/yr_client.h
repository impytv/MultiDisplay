#ifndef _YR_CLIENT_H_
#define _YR_CLIENT_H_

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "http_util.h"

/* Hourly points taken from the Locationforecast API. */
#define YR_FORECAST_BASE_POINTS 48
/* Array capacity: base hourly points plus the finer Nowcast points that get
 * spliced in ahead of them for the next ~2 hours (see main.c merge_nowcast). */
#define YR_FORECAST_MAX_POINTS 72
/* 5-minute Nowcast steps (~2 hours of radar precipitation nowcast). */
#define YR_NOWCAST_MAX_POINTS 30

typedef struct {
    char hour_minute[6];        /* "HH:MM", Europe/Oslo local time, for axis labels */
    bool is_first_of_day;       /* true if this point is the first hour (00:xx) of a new local day */
    int64_t epoch_utc;          /* seconds since the Unix epoch, for time-delta arithmetic */
    float air_temperature_c;
    float wind_speed_ms;
    float wind_speed_of_gust_ms; /* 0 if the API didn't report one for this point -
                                   * MET only forecasts gusts for roughly the first
                                   * 2 days, matching YR_FORECAST_BASE_POINTS */
    float wind_from_deg;        /* direction the wind blows FROM, degrees clockwise from north */
    float precipitation_mm;     /* best-effort 1h precipitation (see yr_client.c) */
    float precipitation_min_mm; /* low end of MET's forecast uncertainty range for the
                                  * same period; equal to precipitation_mm if MET didn't
                                  * report a range for this point */
    float precipitation_max_mm; /* high end of that same range */
    char symbol_code[48];       /* e.g. "partlycloudy_day" */
} yr_forecast_point_t;

/* One local day of the forecast, summed up (for the week screen). */
#define YR_DAYS 9
typedef struct {
    int64_t start;              /* epoch seconds of the day's local midnight */
    float temp_max_c, temp_min_c;
    float precip_mm;            /* the day's total */
    float precip_max_mm;        /* the high end of MET's range for it; at least precip_mm */
    float wind_max_ms;
    float gust_max_ms;          /* 0 where MET gives no gusts (after the first two days or so) */
    float uv_max;               /* the day's highest UV index with a clear sky; 0 if none given */
    char symbol_code[48];       /* the 6-hour symbol nearest midday */
} yr_day_t;

typedef struct {
    bool valid;
    char updated_time[32];         /* ISO8601 UTC timestamp of forecast issue time */
    char updated_hour_minute[6];   /* "HH:MM", Europe/Oslo local time, of the issue time */
    int point_count;               /* number of valid entries in points[] (<= YR_FORECAST_MAX_POINTS) */
    yr_forecast_point_t points[YR_FORECAST_MAX_POINTS];
    int day_count;                 /* entries in days[], from today on */
    yr_day_t days[YR_DAYS];
} yr_forecast_t;

typedef struct {
    char hour_minute[6];        /* "HH:MM", Europe/Oslo local time */
    bool is_first_of_day;
    int64_t epoch_utc;
    float precipitation_rate;   /* mm/h, radar nowcast (comparable unit to the hourly amounts) */
    float air_temperature_c;    /* only meaningful when has_instant_details (first step only) */
    float wind_speed_ms;        /* only meaningful when has_instant_details */
    float wind_speed_of_gust_ms; /* only meaningful when has_instant_details */
    float wind_from_deg;        /* only meaningful when has_instant_details */
    /* MET's "feels like" (apparent_air_temperature, Yr's "Føles som": the
     * wind chill when cold, the humidity's effect when warm), when given. */
    float apparent_c;
    bool has_apparent;
    bool has_instant_details;   /* true for the steps that carry temperature/wind (the first) */
    char symbol_code[48];       /* usually only the first step carries one; "" otherwise */
} yr_nowcast_point_t;

typedef struct {
    bool valid;
    bool radar_ok;                 /* properties.meta.radar_coverage == "ok" */
    char updated_hour_minute[6];   /* "HH:MM", Europe/Oslo local time, of the nowcast issue time */
    int point_count;
    yr_nowcast_point_t points[YR_NOWCAST_MAX_POINTS];
} yr_nowcast_t;

/**
 * What `air_c` feels like in a wind of `wind_ms` (10 m above ground), for
 * a nowcast without MET's own apparent temperature: the
 * wind chill index MET Norway and Environment Canada use, for 10 °C and
 * below in winds of at least 4.8 km/h; otherwise `air_c` itself. (The
 * warm side, the heat index, needs the humidity, which the nowcast hasn't.)
 */
float yr_feels_like_c(float air_c, float wind_ms);

/**
 * Set the contact email sent to api.met.no, making the User-Agent
 * "MultiDisplay/1.0 (<email>)". NULL or empty goes back to the compiled-in
 * CONFIG_MULTIDISPLAY_USER_AGENT. Call before any fetch.
 */
/* When the nowcast says precipitation starts or stops, seen from `now`. */
typedef enum {
    YR_RAIN_NONE,     /* dry all through the nowcast (or no radar) */
    YR_RAIN_STARTS,   /* dry now, precipitation from *at */
    YR_RAIN_STOPS,    /* precipitation now, dry from *at */
    YR_RAIN_ONGOING,  /* precipitation all through the nowcast */
} yr_rain_change_t;

/* Precipitation counts from YR_RAIN_MM_H on. */
#define YR_RAIN_MM_H 0.1f

yr_rain_change_t yr_rain_change(const yr_nowcast_t *nc, int64_t now, int64_t *at);

void yr_client_set_contact_email(const char *email);

/** The User-Agent to send with every api.met.no request. */
const char *yr_client_user_agent(void);

/**
 * Fetch up to YR_FORECAST_BASE_POINTS hourly forecast points for (lat, lon)
 * from the MET Norway (yr.no) Locationforecast API.
 *
 * lat/lon are formatted with at most 4 decimals as required by the API.
 */
/* With `cache` (see http_util.h), HTTP_NOT_MODIFIED if the forecast held for
 * that location is still current; `out` is then untouched. */
esp_err_t yr_client_fetch_forecast(double lat, double lon, yr_forecast_t *out, http_cache_t *cache, bool force);

/**
 * Fetch the MET Norway Nowcast (5-minute radar precipitation nowcast for the
 * next ~2 hours). Nordic coverage only; check out->radar_ok before trusting
 * the precipitation values.
 */
esp_err_t yr_client_fetch_nowcast(double lat, double lon, yr_nowcast_t *out, http_cache_t *cache, bool force);

#endif
