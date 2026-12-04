#ifndef _ROAD_CLIENT_H_
#define _ROAD_CLIENT_H_

/* Road traffic for the traffic screen (main/road.c), from the update site's
 * veg/ service (server/veg/veg.py), which holds the login to Statens
 * vegvesen's DATEX II data:
 *
 *  - a road camera (the one chosen, or the nearest) and its picture;
 *  - the road weather measured nearest the camera;
 *  - the traffic messages in force now within a radius, nearest first. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define ROAD_ID_MAX     33  /* a camera's id ("3000047_2"), and the NUL */
#define ROAD_NAME_MAX   64
#define ROAD_ROAD_MAX   16  /* "Fv. 1522" */
#define ROAD_KIND_MAX   40
#define ROAD_PLACE_MAX  208
#define ROAD_TEXT_MAX   416
#define ROAD_COND_MAX   32
#define ROAD_MSGS       8   /* messages kept; more than the screen has room for */
#define ROAD_TRAVEL     4   /* travel-time routes kept: two, both ways */

/* A route Vegvesen measures the travel time on ("Grefsen - Karihaugen"). */
typedef struct {
    char name[ROAD_NAME_MAX];
    int min, normal_min;        /* the travel time now, and at free flow */
    bool slow;                  /* Vegvesen calls it heavy, congested or impossible */
} road_travel_t;

typedef struct {
    char kind[ROAD_KIND_MAX];   /* "Stengt veg", "Vegarbeid" */
    char road[ROAD_ROAD_MAX];   /* "Rv. 162", "" if not given */
    char place[ROAD_PLACE_MAX]; /* where, as Vegvesen words it */
    char text[ROAD_TEXT_MAX];   /* what */
    float km;                   /* from the location */
    uint8_t severity;           /* 0 (none/unknown) .. 4 (highest) */
    bool closed;                /* the road is closed */
    int64_t until;              /* epoch seconds it ends, 0 = not given */
} road_msg_t;

typedef struct {
    /* The camera; has_cam false if none is known. */
    bool has_cam;
    char cam_id[ROAD_ID_MAX];
    char cam_name[ROAD_NAME_MAX];
    char cam_dir[ROAD_NAME_MAX]; /* which way it looks, "" if not given */
    char cam_road[ROAD_ROAD_MAX];
    float cam_km;
    int64_t taken; /* when its picture was taken, 0 = unknown */
    /* The road weather nearest it; NAN / -1 / "" for what isn't measured. */
    bool has_wx;
    char wx_name[ROAD_NAME_MAX];
    float wx_km;
    int64_t wx_time;
    float air, surface, wind, gust, precip, friction;
    int wind_dir, humidity, visibility;
    char condition[ROAD_COND_MAX]; /* "Våt veg" */
    /* The messages, nearest first, and how many there are in all. */
    int total;
    int count;
    road_msg_t msgs[ROAD_MSGS];
    /* Travel times on the routes nearest, nearest first (veg.py's
     * "reisetider"; only near the bigger towns). */
    int travel_count;
    road_travel_t travel[ROAD_TRAVEL];
} road_t;

/* Parse the service's /veg/sted reply into *out. False if it isn't one. */
bool road_parse(const char *json, road_t *out);

#define ROAD_TIMEOUT_MS 20000
#define ROAD_JSON_MAX   (32 * 1024) /* ~6 KB for twelve messages */
#define ROAD_IMAGE_MAX  (256 * 1024)

/* What follows veg/ to ask for what the screen shows for (lat, lon):
 * messages within `km`, camera `cam_id` ("" = the nearest), the travel
 * times of `routes` (ids by commas, "" = the nearest routes). False if it
 * doesn't fit. Asked signed (main/road.c, display_key_get). */
bool road_sted_path(double lat, double lon, int km, const char *cam_id, const char *routes, char *out, size_t len);

/* What follows veg/ for camera `cam_id`'s picture as a baseline JPEG of
 * exactly w x h. False for a camera id that isn't one. */
bool road_image_path(const char *cam_id, int w, int h, char *out, size_t len);

#endif
