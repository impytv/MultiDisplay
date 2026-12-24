#pragma once

#include "esp_lv_adapter.h"

/* The traffic screen: road camera, road weather and traffic messages for a
 * location (see road.c). Adapter lock held. */
lv_obj_t *road_build(lv_obj_t *screen);

/* Show location `loc`'s traffic screen for its camera `cam` (from 0, see
 * app_config_road_cams), with its last data if recent (adapter lock held). */
void road_enter(int loc, int cam);

/* Fetch what is due for that screen and show it if the screen is still `for_view`;
 * the wait in ms before the next poll. Weather task. */
uint32_t road_poll(int loc, int cam, int for_view);

/* Weather task: have its messages ready before the rotation shows them,
 * and with `picture` the camera's too (not while another traffic screen's
 * is on show: there is room for one). */
void road_prefetch(int loc, int cam, bool picture);

/* Give back the picture's pixels while another screen shows. Weather task. */
void road_release(void);
