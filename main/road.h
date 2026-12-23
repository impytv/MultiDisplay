#pragma once

#include "esp_lv_adapter.h"

/* The traffic screen: road camera, road weather and traffic messages for a
 * location (see road.c). Adapter lock held. */
lv_obj_t *road_build(lv_obj_t *screen);

/* Show location `loc`'s traffic screen, with its last data if recent
 * (adapter lock held). */
void road_enter(int loc);

/* Fetch what is due for `loc` and show it if the screen is still `for_view`;
 * the wait in ms before the next poll. Weather task. */
uint32_t road_poll(int loc, int for_view);

/* Weather task: have `loc`'s messages ready before the rotation shows them,
 * and with `picture` the camera's too (not while another location's is on
 * show: there is one). */
void road_prefetch(int loc, bool picture);

/* Give back the picture's pixels while another screen shows. Weather task. */
void road_release(void);
