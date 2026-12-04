#pragma once

#include <stdbool.h>
#include <time.h>

/* Where the sun is, worked out on the device (no fetch): accurate to about
 * a minute for sunrise and sunset, which is all the weather screen needs. */

/* The sun's elevation in degrees above the horizon at `t`, seen from
 * lat/lon (degrees, east positive). Below SUN_DOWN_DEG it has set. */
double sun_elevation_deg(double lat, double lon, time_t t);

/* Where the sun is overhead at epoch seconds `t` (degrees, east positive,
 * -180..180), and, if dir isn't NULL, the unit vector towards it in the
 * frame of the stars (x to the vernal equinox, z to the north pole). */
void sun_subsolar(double t, double *lat, double *lon, double dir[3]);

/* The upper rim on the horizon, with refraction: sunrise and sunset. */
#define SUN_DOWN_DEG (-0.833)

typedef enum { SUN_RISES_AND_SETS, SUN_UP_ALL_DAY, SUN_DOWN_ALL_DAY } sun_day_t;

/* The local day that `day` falls on: when the sun rises and sets (either
 * may be 0 if it only does one of them that day), or that it stays up or
 * down all day (midnight sun, polar night). */
sun_day_t sun_times(double lat, double lon, time_t day, time_t *rise, time_t *set);

/* In the polar night or the midnight sun (sun_times of `now`'s day is
 * SUN_DOWN_ALL_DAY or SUN_UP_ALL_DAY): the days till the first local day
 * that isn't, 1 = tomorrow ("Sola er tilbake om 42 dager"); 0 if today's
 * sun rises and sets, -1 if not within half a year. */
int sun_days_until_change(double lat, double lon, time_t now);
