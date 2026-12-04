#ifndef _ALARM_H_
#define _ALARM_H_

/* The alarms (see alarm.c): the page that sets them, ringing them, and the
 * screen that shows them. */

#include <stdbool.h>
#include <stdint.h>

#include "esp_lv_adapter.h"

/* Read the saved alarms. Before the weather task starts. */
void alarm_init(void);
/* The page /alarmer. Once the web server runs. */
void alarm_add_handlers(void);

/* Weather task, every time round: start the alarms that are due (with the
 * screen dark too). `sonos_shown`: the Sonos screen is on show, and keeps
 * the speakers' reply buffer. */
void alarm_service(bool sonos_shown);
/* Weather task: the ms till alarm_service has something to do. */
uint32_t alarm_wait_ms(void);

lv_obj_t *alarm_build(lv_obj_t *screen);
void alarm_enter(void);
/* Weather task: send a button's test or stop, and show the alarms; the ms
 * to the next poll. */
uint32_t alarm_poll(int for_view);
/* Whether an alarm's ring is on show with Slumre and Stopp (LVGL context):
 * the rotation and the night switch-off wait. */
bool alarm_ringing(void);
/* A touch at x, y (LVGL context): true if it was a button. */
bool alarm_tap(int x, int y);

#endif
