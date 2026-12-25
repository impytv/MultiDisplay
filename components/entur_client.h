#ifndef _ENTUR_CLIENT_H_
#define _ENTUR_CLIENT_H_

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* Public transport departures from Entur's Journey Planner v3; its
 * estimatedCalls already carry the SIRI realtime data.
 *
 * Which stops and lines to show is one line of text (app_config_t.departures):
 * stops separated by ';', each a stop place ID, optionally followed by '='
 * and a comma-separated list of line IDs. A line ID may end in "/in" or
 * "/out" to keep only that direction, or - for lines without one, such as
 * Vy's trains - in "/v<stop>[+<stop>...]" to keep the departures that call
 * at one of those stop places (NSR:StopPlace:<stop>) later on. A bare number
 * is short for NSR:StopPlace:<number>, and a stop without lines shows every
 * line, e.g.
 *
 *     58366=RUT:Line:31/out,RUT:Line:25;6505;58858=VYG:Line:R31/v502
 *
 * "@<hours>" after a stop (6505@2=...) shows its departures from that long
 * from now on, not from now: for the way home from where one is going.
 *
 * The board can also gather lines from any of the stops under headings of
 * the user's own ("Til jobb"): an entry starting with '#' lists their names,
 * separated by '|', and a line ID (with its direction) followed by "#<n>"
 * goes under name n, counted from 1. The same line may then be listed once
 * per direction, each under its own heading, e.g.
 *
 *     #Til jobb|Til byen;58366=RUT:Line:31/out#1,RUT:Line:31/in#2;6505
 *
 * The setup page's departure picker (setup_departures.js) writes it. */

#define ENTUR_MAX_STOPS      4
#define ENTUR_MAX_LINES      16  /* entries per stop: 8 lines, each direction apart */
#define ENTUR_ID_MAX         64  /* Flybussen's are "NBU:Line:<uuid>", 45 */
#define ENTUR_MAX_GROUPS     24  /* line + direction rows over all stops */
#define ENTUR_PER_GROUP      2   /* departures kept per row */

#define ENTUR_MAX_VIA        3   /* stops naming a "/v" direction */
#define ENTUR_MAX_SECTIONS   6   /* the user's own headings */
#define ENTUR_SECTION_MAX    64  /* bytes per heading, with the '\0' */

#define ENTUR_START_MAX_H    12  /* the furthest ahead a stop's departures may start */

#define ENTUR_DIR_IN  0x01
#define ENTUR_DIR_OUT 0x02

typedef struct {
    char id[ENTUR_ID_MAX];
    uint8_t dirs;      /* ENTUR_DIR_* mask; 0 = both */
    uint8_t via_count; /* > 0: only departures calling at one of via[] later */
    uint32_t via[ENTUR_MAX_VIA]; /* NSR:StopPlace numbers */
    uint8_t section;   /* the heading it goes under, 1-based; 0 = its stop's */
} entur_line_sel_t;

typedef struct {
    char stop_id[ENTUR_ID_MAX];
    uint8_t start_h; /* departures from this many hours ahead; 0 = from now */
    int line_count; /* 0 = every line */
    entur_line_sel_t lines[ENTUR_MAX_LINES];
} entur_stop_sel_t;

typedef struct {
    int stop_count;
    entur_stop_sel_t stops[ENTUR_MAX_STOPS];
    int section_count;
    char section[ENTUR_MAX_SECTIONS][ENTUR_SECTION_MAX];
} entur_selection_t;

typedef struct {
    int64_t expected; /* epoch seconds */
    int64_t aimed;
    bool realtime;
    bool cancelled;
    bool replacement_bus; /* a bus in place of the train */
} entur_call_t;

typedef struct {
    uint8_t stop;          /* index into entur_departures_t.stop_name */
    uint8_t section;       /* under entur_departures_t.section[section - 1]; 0 = its stop */
    char code[8];          /* line publicCode, e.g. "31" */
    char mode[12];         /* transportMode, e.g. "bus" */
    char dest[40];         /* destinationDisplay.frontText of the first call */
    char quay[8];          /* quay publicCode of the first call but replacement buses ("" if none) */
    char notice[160];      /* a disruption notice for the row's departures, e.g.
                            * "Færre vogner: Denne avgangen kjører ..." ("" = none);
                            * "Buss for tog" first if a call is a replacement bus */
    bool has_colour;
    uint32_t colour;       /* line colour, 0xRRGGBB */
    uint32_t text_colour;
    int call_count;
    entur_call_t calls[ENTUR_PER_GROUP];
} entur_group_t;

typedef struct {
    bool valid;
    bool no_clock; /* fetched before the clock was set: what a stop with a start_h has is not from then */
    int stop_count;
    char stop_name[ENTUR_MAX_STOPS][48];
    uint8_t stop_start_h[ENTUR_MAX_STOPS]; /* entur_stop_sel_t.start_h */
    bool stop_rest[ENTUR_MAX_STOPS]; /* has lines under no heading of the user's (or shows every line) */
    int section_count;
    char section[ENTUR_MAX_SECTIONS][ENTUR_SECTION_MAX]; /* "" = no line goes under it */
    uint8_t section_start_h[ENTUR_MAX_SECTIONS]; /* its stops' start_h; 0 if they differ (see stop_start_h) */
    int group_count;       /* sorted by section (the stops' own last), stop, line, then first departure */
    entur_group_t groups[ENTUR_MAX_GROUPS];
} entur_departures_t;

/**
 * Parse the selection text described above. Returns false (with a reason in
 * the log) if it holds no usable stop; entries beyond the limits are dropped.
 */
bool entur_parse_selection(const char *text, entur_selection_t *out);

/**
 * Fetch the next departures for every stop in `sel`, grouped per line and
 * direction, into `out`.
 */
esp_err_t entur_client_fetch(const entur_selection_t *sel, entur_departures_t *out);

/** Drop the kept-alive HTTPS connection (and its TLS buffers). */
void entur_client_close(void);

#endif
