#ifndef _AURORA_SCREEN_H_
#define _AURORA_SCREEN_H_

/* The aurora screen: a location's chances of northern lights over the next
 * days (see aurora_screen.c). Adapter lock held, but for the poll. */

#include <stdint.h>

#include "esp_lv_adapter.h"

lv_obj_t *aurora_screen_build(lv_obj_t *screen);
/* Show location `loc`'s, with what is held for it. */
void aurora_screen_enter(int loc);
/* Weather task: fetch `loc`'s forecast when due, and show it; the ms to
 * the next poll. */
uint32_t aurora_screen_poll(int loc, int for_view);

#endif
