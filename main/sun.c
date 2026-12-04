/* The sun's position from the low-precision formulas of the Astronomical
 * Almanac (as used by NOAA and the US Naval Observatory): good to about
 * 0.01 degrees for decades around 2000. */

#include <math.h>

#include "sun.h"

#define RAD (M_PI / 180.0)
#define J2000_EPOCH 946728000.0 /* 2000-01-01 12:00 UTC */

/* Right ascension and declination (radians), and Greenwich mean sidereal
 * time (degrees), at `t`. */
static void sun_at(double t, double *ra, double *dec, double *gmst_deg)
{
    const double d = (t - J2000_EPOCH) / 86400.0;
    const double g = (357.529 + 0.98560028 * d) * RAD;   /* mean anomaly */
    const double q = 280.459 + 0.98564736 * d;           /* mean longitude */
    const double l = (q + 1.915 * sin(g) + 0.020 * sin(2 * g)) * RAD; /* ecliptic longitude */
    const double e = (23.439 - 0.00000036 * d) * RAD;    /* obliquity */
    *ra = atan2(cos(e) * sin(l), cos(l));
    *dec = asin(sin(e) * sin(l));
    *gmst_deg = fmod(280.46061837 + 360.98564736629 * d, 360.0);
}

void sun_subsolar(double t, double *lat, double *lon, double dir[3])
{
    double ra, dec, gmst_deg;
    sun_at(t, &ra, &dec, &gmst_deg);
    *lat = dec / RAD;
    *lon = remainder(ra / RAD - gmst_deg, 360.0);
    if (dir != NULL) {
        dir[0] = cos(dec) * cos(ra);
        dir[1] = cos(dec) * sin(ra);
        dir[2] = sin(dec);
    }
}

double sun_elevation_deg(double lat, double lon, time_t t)
{
    double ra, dec, gmst_deg;
    sun_at((double)t, &ra, &dec, &gmst_deg);
    const double ha = (gmst_deg + lon) * RAD - ra;       /* hour angle */
    const double phi = lat * RAD;
    return asin(sin(phi) * sin(dec) + cos(phi) * cos(dec) * cos(ha)) / RAD;
}

/* Between a and b (a on one side of the horizon, b on the other), to 30 s. */
static time_t crossing(double lat, double lon, time_t a, time_t b)
{
    const bool a_up = sun_elevation_deg(lat, lon, a) > SUN_DOWN_DEG;
    while (b - a > 30) {
        const time_t m = a + (b - a) / 2;
        if ((sun_elevation_deg(lat, lon, m) > SUN_DOWN_DEG) == a_up) {
            a = m;
        } else {
            b = m;
        }
    }
    return a + (b - a) / 2;
}

sun_day_t sun_times(double lat, double lon, time_t day, time_t *rise, time_t *set)
{
    struct tm lt;
    localtime_r(&day, &lt);
    lt.tm_hour = 0;
    lt.tm_min = 0;
    lt.tm_sec = 0;
    lt.tm_isdst = -1;
    const time_t start = mktime(&lt);
    *rise = *set = 0;

    /* Every 20 minutes through the day, and between two samples on either
     * side of the horizon, find the moment. */
    bool up = sun_elevation_deg(lat, lon, start) > SUN_DOWN_DEG;
    const bool up_at_start = up;
    bool crossed = false;
    for (time_t t = start + 1200; t <= start + 24 * 3600; t += 1200) {
        const bool now_up = sun_elevation_deg(lat, lon, t) > SUN_DOWN_DEG;
        if (now_up != up) {
            const time_t c = crossing(lat, lon, t - 1200, t);
            if (now_up && *rise == 0) {
                *rise = c;
            } else if (!now_up && *set == 0) {
                *set = c;
            }
            crossed = true;
            up = now_up;
        }
    }
    if (!crossed) {
        return up_at_start ? SUN_UP_ALL_DAY : SUN_DOWN_ALL_DAY;
    }
    return SUN_RISES_AND_SETS;
}

int sun_days_until_change(double lat, double lon, time_t now)
{
    time_t rise, set;
    const sun_day_t today = sun_times(lat, lon, now, &rise, &set);
    if (today == SUN_RISES_AND_SETS) {
        return 0;
    }
    /* One sun position a day, not sun_times' 73 (doubles are slow here):
     * the sun's highest, at solar noon, in the polar night; its lowest, at
     * the solar midnight starting the day, in the midnight sun. Solar noon
     * by the longitude: the equation of time's quarter hour hardly moves
     * the sun's height then. */
    struct tm lt;
    localtime_r(&now, &lt);
    struct tm d0 = { .tm_year = lt.tm_year, .tm_mon = lt.tm_mon, .tm_mday = lt.tm_mday, .tm_hour = 12, .tm_isdst = -1 };
    const time_t noon_local = mktime(&d0);
    const time_t noon_utc = (noon_local / 86400) * 86400 + 43200 - (time_t)(lon * 240.0);
    for (int k = 1; k <= 183; k++) {
        const time_t noon = noon_utc + (time_t)k * 86400;
        const time_t t = today == SUN_DOWN_ALL_DAY ? noon : noon - 12 * 3600;
        const bool up = sun_elevation_deg(lat, lon, t) > SUN_DOWN_DEG;
        if (up != (today == SUN_UP_ALL_DAY)) {
            return k;
        }
    }
    return -1;
}
