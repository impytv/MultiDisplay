#ifndef _WEATHER_H_
#define _WEATHER_H_

#include "aurora_client.h"
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "esp_lv_adapter.h"
#include "yr_client.h"

/* The per-location forecast and alert caches. Before building. */
void weather_init(void);

/* The detail screen and the overview table (adapter lock held). */
lv_obj_t *weather_build(lv_obj_t *screen);
lv_obj_t *overview_build(lv_obj_t *screen);

/* Show location `loc`'s weather screen - its last drawing if recent - or the
 * overview (adapter lock held). */
void weather_enter(int loc);
void overview_enter(void);

/* Refresh what's stale and show it if the screen is still `for_view` (the
 * overview, or location `sel`'s screen, its forecast refetched if
 * `refetch_sel`); the wait in ms before the next poll, 0 if the screen
 * changed. Weather task. */
uint32_t weather_poll(bool overview, int sel, bool refetch_sel, int for_view);

/* A forecast this old (s) is shown as old: "Sist oppdatert" in orange. */
#define WX_STALE_S (30 * 60)

/* Location `loc`'s forecast if one is held, else NULL; *fetched is when it
 * was fetched (0 if the clock wasn't set). Read it with the adapter lock
 * held. */
const yr_forecast_t *weather_forecast(int loc, time_t *fetched);

/* For the aurora screen: location `loc`'s aurora forecast into *out, if the
 * weather screen fetched it within the hour (so it isn't fetched twice);
 * *fetched when. Weather task. */
bool weather_aurora(int loc, aurora_t *out, time_t *fetched);

/* Refresh `loc`'s forecast and alerts if stale, or with `others` the other
 * locations' (for the week screen: its own first, drawn before the rest).
 * Weather task. */
void weather_refresh(int loc, bool others, int for_view);

#endif
