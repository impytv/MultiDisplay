#include <math.h>
#include <stdlib.h>
#include "check.h"
#include "../../main/sun.c"

/* Local "HH:MM" of `t`, in Norway's time zone. */
static const char *hhmm(time_t t)
{
    static char s[8];
    struct tm lt;
    localtime_r(&t, &lt);
    strftime(s, sizeof(s), "%H:%M", &lt);
    return s;
}

static time_t noon(int y, int m, int d)
{
    struct tm tm = { .tm_year = y - 1900, .tm_mon = m - 1, .tm_mday = d, .tm_hour = 12, .tm_isdst = -1 };
    return mktime(&tm);
}

void test_sun(void)
{
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();
    time_t r, s;
    /* Published times (timeanddate.com), to the minute or one off. */
    CHECK(sun_times(59.91, 10.75, noon(2026, 9, 28), &r, &s) == SUN_RISES_AND_SETS);
    CHECK_STR(hhmm(r), "07:15");
    CHECK_STR(hhmm(s), "18:58");
    CHECK(sun_times(59.91, 10.75, noon(2026, 12, 21), &r, &s) == SUN_RISES_AND_SETS);
    CHECK_STR(hhmm(s), "15:12");
    CHECK(sun_times(69.68, 18.94, noon(2026, 12, 21), &r, &s) == SUN_DOWN_ALL_DAY);  /* Tromsø: mørketid */
    CHECK(sun_times(69.68, 18.94, noon(2026, 6, 21), &r, &s) == SUN_UP_ALL_DAY);     /* midnattssol */
    /* Tromsø's polar night 27 November - 14 January (timeanddate.com).
     * Its midnight sun ends 22 July there, by the sun's centre; by the
     * upper rim with refraction (SUN_DOWN_DEG), as sun_times and the
     * screen's "Midnattssol", the sun first dips under on 27 July. */
    CHECK_INT(sun_days_until_change(69.68, 18.94, noon(2026, 12, 4)), 42); /* the sun back 15 January */
    CHECK_INT(sun_days_until_change(69.68, 18.94, noon(2027, 1, 14)), 1);
    CHECK_INT(sun_days_until_change(69.68, 18.94, noon(2027, 1, 15)), 0);
    CHECK_INT(sun_days_until_change(69.68, 18.94, noon(2027, 7, 1)), 26);
    CHECK_INT(sun_days_until_change(59.91, 10.75, noon(2026, 12, 4)), 0);
    CHECK(sun_elevation_deg(59.91, 10.75, noon(2026, 6, 21)) > 50);
    CHECK(sun_elevation_deg(59.91, 10.75, noon(2026, 6, 21) + 12 * 3600) < 0);

    /* Overhead: at the solstice (2026-06-21 08:24 UTC) on the Tropic of
     * Cancer, east of Greenwich by the hours before noon; at the equinox
     * (2026-03-20 14:46 UTC) on the equator, west of it. */
    double lat, lon, dir[3];
    sun_subsolar(1782030240.0, &lat, &lon, dir);
    CHECK(fabs(lat - 23.44) < 0.02);
    CHECK(fabs(lon - 54.4) < 0.5); /* (12:01.5 - 08:24) x 15: noon at Greenwich then is 12:01.5 UTC */
    CHECK(fabs(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2] - 1.0) < 1e-9);
    CHECK(fabs(dir[0]) < 0.01 && dir[1] > 0.9); /* towards 6 h of right ascension */
    sun_subsolar(1774017960.0, &lat, &lon, NULL);
    CHECK(fabs(lat) < 0.02);
    CHECK(fabs(lon + 39.6) < 0.5); /* (12:07.5 - 14:46) x 15 */
}
