#ifndef _ALARM_H_
#define _ALARM_H_

/* The alarms (see alarm.c): the page that sets them, ringing them, and the
 * screen that shows them. */

#include <stdbool.h>
#include <stdint.h>

#include "esp_lv_adapter.h"

/* Read the saved alarms, and what was under way before a restart. Before
 * the other tasks start. */
void alarm_init(void);
/* The page /alarmer. Once the web server runs. */
void alarm_add_handlers(void);

/* Start the task that rings them and talks to the speakers for the alarm
 * screen. Once connected. */
void alarm_start(void);
/* Whether an alarm rings, is snoozed, fades in or is being started: a
 * restart that can wait should. Any task. */
bool alarm_busy(void);

lv_obj_t *alarm_build(lv_obj_t *screen);
void alarm_enter(void);
/* Weather task: show the alarms again; the ms to the next poll. */
uint32_t alarm_poll(int for_view);
/* Whether an alarm's ring is on show with Slumre and Stopp (LVGL context):
 * the rotation and the night switch-off wait. */
bool alarm_ringing(void);
/* A touch at x, y (LVGL context): true if it was a button. */
bool alarm_tap(int x, int y);

#endif
