#ifndef _APP_CONFIG_H_
#define _APP_CONFIG_H_

#include "share_util.h"
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "own_events.h"
#include "alarm_sched.h"

/* Field sizes include room for the trailing NUL. WiFi SSID is 32 bytes,
 * password 64, per the 802.11 / WPA limits. */
#define APP_CONFIG_SSID_MAX  33
#define APP_CONFIG_PASS_MAX  65
#define APP_CONFIG_NAME_MAX  40
#define APP_CONFIG_COORD_MAX 16

/* How many forecast locations can be stored. The display shows one at a
 * time and cycles to the next when the screen is tapped. */
#define APP_CONFIG_MAX_LOCATIONS 5

/* What a location shows: bit flags in app_config_t.show[]. */
#define APP_SHOW_WEATHER 0x01
#define APP_SHOW_RADAR   0x02
#define APP_SHOW_SHIPS   0x04
#define APP_SHOW_RAIN    0x08
#define APP_SHOW_DEPARTURES 0x10
#define APP_SHOW_AIR     0x20 /* air quality and pollen */
#define APP_SHOW_WEEK    0x40 /* the week ahead */
#define APP_SHOW_TIDE    0x80 /* tides and water level */
#define APP_SHOW_SAT     0x100 /* the satellite image around it */
#define APP_SHOW_ROAD    0x200 /* road camera, road weather and traffic messages */
#define APP_SHOW_AURORA  0x400 /* the chances of northern lights */
#define APP_SHOW_ALL     (APP_SHOW_WEATHER | APP_SHOW_RADAR | APP_SHOW_SHIPS | APP_SHOW_RAIN | \
                          APP_SHOW_DEPARTURES | APP_SHOW_AIR | APP_SHOW_WEEK | APP_SHOW_TIDE | APP_SHOW_SAT | \
                          APP_SHOW_ROAD | APP_SHOW_AURORA)

/* The calendar screen (one for the display, not per location): up to this
 * many iCal addresses, merged. Secret, like a password: whoever has one can
 * read the calendar. */
#define APP_CONFIG_CAL_FEEDS   3
#define APP_CONFIG_CAL_URL_MAX 400

/* How much the satellite close-ups are blown up: 3 (about 2000 km across)
 * or 2 (about 3200 km, sharper). */
/* The temperature offset, in tenths of a degree. */
#define APP_CONFIG_TEMP_OFFSET_MAX 500
/* A thermometer's reading by the display, to work the offset out from: a
 * room's, in tenths of a degree. */
#define APP_CONFIG_TEMP_REF_MIN 0
#define APP_CONFIG_TEMP_REF_MAX 400
/* A Spotify client ID: 32 hex digits, and the NUL. */
#define APP_CONFIG_SPOTIFY_ID_MAX 33
/* A Sonos room's name, and the NUL. */
#define APP_CONFIG_SONOS_ROOM_MAX 48
/* The radio channels chosen for the Sonos picker: keys of sonos_radios(),
 * comma separated, at most APP_CONFIG_SONOS_RADIOS_SHOWN (its tiles). */
#define APP_CONFIG_SONOS_RADIOS_MAX   200
#define APP_CONFIG_SONOS_RADIOS_SHOWN 12
#define APP_CONFIG_SONOS_RADIOS_DEFAULT \
    "nrk_p1,nrk_p2,nrk_p3,nrk_mp3,nrk_nyheter,p4,radionorge,p5,p10,p7,nrj,radiorock"
#define APP_CONFIG_SAT_ZOOM_DEFAULT 3

/* Public transport departures: which stops and lines a location shows, as
 * the text entur_parse_selection() reads (see entur_client.h). */
#define APP_CONFIG_DEPARTURES_MAX 400

/* Aircraft radar: how far out (kilometres) it looks around a location. */
#define APP_CONFIG_RADAR_KM_DEFAULT 40
#define APP_CONFIG_RADAR_KM_MIN     10
#define APP_CONFIG_RADAR_KM_MAX     185

/* Ship traffic: how far out (kilometres) it looks around a location. */
#define APP_CONFIG_SHIP_KM_DEFAULT 20
#define APP_CONFIG_SHIP_KM_MIN     2
#define APP_CONFIG_SHIP_KM_MAX     100

/* Rain radar: how far out (kilometres) it looks around a location. */
#define APP_CONFIG_RAIN_KM_DEFAULT 50
#define APP_CONFIG_RAIN_KM_MIN     10
#define APP_CONFIG_RAIN_KM_MAX     250

/* Traffic: how far out (kilometres) traffic messages are listed, and the
 * road camera chosen (its Vegvesen id, "" = the nearest). */
#define APP_CONFIG_ROAD_KM_DEFAULT 15
#define APP_CONFIG_ROAD_KM_MIN     1
#define APP_CONFIG_ROAD_KM_MAX     100
#define APP_CONFIG_ROAD_CAM_MAX    33
/* A location's cameras at most, each a traffic screen of its own; those
 * after the first are kept apart, by commas. */
#define APP_CONFIG_ROAD_CAMS       10
#define APP_CONFIG_ROAD_MORE_MAX   ((APP_CONFIG_ROAD_CAMS - 1) * APP_CONFIG_ROAD_CAM_MAX)
/* The traffic screen's travel-time routes chosen: up to 4 ids, by commas. */
#define APP_CONFIG_ROAD_ROUTES_N   4
#define APP_CONFIG_ROAD_ROUTES_MAX 136

/* Ships shorter than this (metres) are not shown; 0 shows every ship. */
#define APP_CONFIG_SHIP_MIN_LEN_MAX 400

/* Ship traffic: an optional inner circle (kilometres, 0 = none) with its own
 * minimum ship length, e.g. small boats close by but only big ships further
 * out. */
#define APP_CONFIG_SHIP_NEAR_KM_MAX APP_CONFIG_SHIP_KM_MAX

/* BarentsWatch API client credentials (https://www.barentswatch.no/minside/). */
#define APP_CONFIG_AIS_CRED_MAX 128

/* Automatic rotation: after auto_idle_min minutes without a touch (0 = never)
 * the display moves on to the next screen picked for it every auto_dwell_s
 * seconds, until the next touch. */
#define APP_CONFIG_AUTO_IDLE_MIN_MAX   240
#define APP_CONFIG_AUTO_DWELL_S_DEFAULT 30
/* How long each picture stays on the picture screen: the setup page's
 * choices, in seconds. */
#define APP_CONFIG_PIC_SECS { 10, 30, 60, 120, 300, 900 }
#define APP_CONFIG_PIC_SECS_DEFAULT 30
#define APP_CONFIG_AUTO_DWELL_S_MIN    5
#define APP_CONFIG_AUTO_DWELL_S_MAX    3600

/* Contact email put in the User-Agent sent to api.met.no (yr). */
#define APP_CONFIG_EMAIL_MAX 64

/* The display's name on the network (app_config_t.device_name): its
 * <name>.local address and the host name the router sees. */
#define APP_CONFIG_DEVNAME_MAX     33
#define APP_CONFIG_DEVNAME_DEFAULT "multidisplay"

/* Firmware updates: the manifest URL the updater checks (see
 * main/updater.c). */
#define APP_CONFIG_OTA_URL_MAX 201
/* When to check for (and, if allowed, install) firmware updates: at
 * ota_at (local minutes after midnight), then every ota_every_h hours. */
#define APP_CONFIG_OTA_AT_DEFAULT      (3 * 60 + 30)
#define APP_CONFIG_OTA_EVERY_H_DEFAULT 24
#define APP_CONFIG_OTA_EVERY_H_MIN     1
#define APP_CONFIG_OTA_EVERY_H_MAX     168

/* Colour theme for every screen: app_config_t.theme. */
#define APP_THEME_LIGHT 0
#define APP_THEME_DARK  1

/* Christmas decorations on the screens (main/theme.c): never, always, or
 * from 1 December to 6 January. */
#define APP_XMAS_OFF    0
#define APP_XMAS_ON     1
#define APP_XMAS_SEASON 2

/* Night dimming (app_config_t.dim_*): the default window, in minutes after
 * local midnight. */
#define APP_CONFIG_DIM_START_DEFAULT (22 * 60)
#define APP_CONFIG_DIM_END_DEFAULT   (7 * 60)
/* How long a touch lights the screen switched off at night, in minutes:
 * one of these. */
#define APP_CONFIG_NIGHT_WAKE_DEFAULT 2
#define APP_CONFIG_NIGHT_WAKE_CHOICES {1, 2, 5, 10, 15, 30}

/* Fonts (app_config_t.title_* / text_*): pixel sizes of the two text
 * classes. The screens are laid out at fixed positions, so the ranges stop
 * where text would start to run into its neighbours. */
#define APP_CONFIG_TITLE_PX_DEFAULT 25
#define APP_CONFIG_TITLE_PX_MIN     18
#define APP_CONFIG_TITLE_PX_MAX     36
#define APP_CONFIG_TEXT_PX_DEFAULT  17
#define APP_CONFIG_TEXT_PX_MIN      12
#define APP_CONFIG_TEXT_PX_MAX      21

/* The kinds of screen a tap cycles through (see build_stops in main.c). Saved
 * by number (the last screen, app_rot_plan_t): never renumbered. */
typedef enum {
    STOP_OVERVIEW = 0, STOP_WEATHER = 1, STOP_RADAR = 2, STOP_SHIPS = 3, STOP_RAIN = 4, STOP_DEPARTURES = 5,
    STOP_AIR = 6, STOP_WEEK = 7, STOP_TIDE = 8, STOP_CALENDAR = 9, STOP_SAT_EUROPE = 10, STOP_SAT = 11,
    STOP_MONTH = 12, STOP_CLOCK = 13, STOP_SPOTIFY = 14, STOP_SONOS = 15, STOP_ISS = 16, STOP_PICTURES = 17,
    STOP_ROAD = 18, STOP_ALARM = 19, STOP_AURORA = 20 } stop_kind_t;
#define STOP_KINDS 21

/* Part of the day with a rotation of its own: from `from` to `to` (local
 * minutes after midnight; may wrap past it), every day or Monday to Friday
 * (by the day it begins), the rotation visits the screens shown that are of
 * the kinds in `kinds` (1 << stop_kind_t), whether they are ticked for the
 * usual one or not. */
#define APP_ROT_PLANS 2
typedef struct {
    uint8_t on;
    uint8_t workdays;
    uint16_t from, to;
    uint32_t kinds;
} app_rot_plan_t;

typedef struct {
    char name[APP_CONFIG_NAME_MAX];
    char lat[APP_CONFIG_COORD_MAX]; /* decimal degrees, as text (atof-ready) */
    char lon[APP_CONFIG_COORD_MAX];
} app_location_t;

typedef struct {
    char wifi_ssid[APP_CONFIG_SSID_MAX];
    char wifi_pass[APP_CONFIG_PASS_MAX];
    app_location_t locations[APP_CONFIG_MAX_LOCATIONS];
    uint8_t location_count; /* always in [1, APP_CONFIG_MAX_LOCATIONS] */
    /* Per location, kept out of app_location_t so the stored "locs" blob
     * layout doesn't change. show[i] is any non-empty mix of APP_SHOW_WEATHER,
     * APP_SHOW_RADAR, APP_SHOW_SHIPS, APP_SHOW_RAIN and APP_SHOW_DEPARTURES:
     * which screens location i gets, in that order. radar_km[i] / ship_km[i] / rain_km[i]
     * are the ranges of its aircraft radar, ship traffic and rain radar
     * screens; ship_min_len_m[i] hides its shorter ships (0 shows every
     * ship), except within ship_near_km[i] (0 = no inner circle), where
     * ship_near_min_len_m[i] applies instead. Bits from APP_SHOW_SAT up are
     * stored apart from the first eight (see app_config_load). */
    uint16_t show[APP_CONFIG_MAX_LOCATIONS];
    uint16_t radar_km[APP_CONFIG_MAX_LOCATIONS]; /* in [APP_CONFIG_RADAR_KM_MIN, APP_CONFIG_RADAR_KM_MAX] */
    uint16_t ship_km[APP_CONFIG_MAX_LOCATIONS];  /* in [APP_CONFIG_SHIP_KM_MIN, APP_CONFIG_SHIP_KM_MAX] */
    uint16_t ship_min_len_m[APP_CONFIG_MAX_LOCATIONS]; /* in [0, APP_CONFIG_SHIP_MIN_LEN_MAX] */
    uint16_t ship_near_km[APP_CONFIG_MAX_LOCATIONS];   /* in [0, APP_CONFIG_SHIP_NEAR_KM_MAX] */
    uint16_t ship_near_min_len_m[APP_CONFIG_MAX_LOCATIONS]; /* in [0, APP_CONFIG_SHIP_MIN_LEN_MAX] */
    uint16_t rain_km[APP_CONFIG_MAX_LOCATIONS];  /* in [APP_CONFIG_RAIN_KM_MIN, APP_CONFIG_RAIN_KM_MAX] */
    /* Where location i's ship traffic is centred, when not on the location
     * itself (e.g. out on the fjord rather than in town): a place name and
     * its coordinates, or all empty to use the location's own (see
     * app_config_ship_centre). */
    app_location_t ship_at[APP_CONFIG_MAX_LOCATIONS];
    /* Which of location i's screens the automatic rotation visits: APP_SHOW_*
     * bits, like show[i] (only screens that are shown count). */
    uint16_t auto_show[APP_CONFIG_MAX_LOCATIONS];
    /* Location i's traffic screen: the radius of its traffic messages and
     * its road camera ("" = the nearest; letters, digits, '_' and '-'). */
    uint16_t road_km[APP_CONFIG_MAX_LOCATIONS]; /* in [APP_CONFIG_ROAD_KM_MIN, APP_CONFIG_ROAD_KM_MAX] */
    char road_cam[APP_CONFIG_MAX_LOCATIONS][APP_CONFIG_ROAD_CAM_MAX];
    char road_more[APP_CONFIG_MAX_LOCATIONS][APP_CONFIG_ROAD_MORE_MAX]; /* the cameras after it, "" = none */
    char road_routes[APP_CONFIG_MAX_LOCATIONS][APP_CONFIG_ROAD_ROUTES_MAX]; /* "" = the nearest */
    /* The stops and lines of location i's departure board ("" = none). */
    char departures[APP_CONFIG_MAX_LOCATIONS][APP_CONFIG_DEPARTURES_MAX];
    uint8_t theme; /* APP_THEME_LIGHT or APP_THEME_DARK */
    uint8_t xmas;  /* APP_XMAS_*: the Christmas decorations, in either theme; the season's unless chosen */
    /* Dim the screen from dim_start to dim_end local time (minutes after
     * midnight, each < 24 * 60; the window may wrap past midnight) when
     * dim_enabled. */
    uint8_t dim_enabled;
    /* During that window: 0 = dim the screen, 1 = switch it off (a touch
     * lights it for night_wake_min minutes). */
    uint8_t night_off;
    uint8_t night_wake_min;
    uint16_t dim_start;
    uint16_t dim_end;
    /* Two font classes: title_* for the heading of each screen (the location
     * name, or the overview's title), text_* for everything else. *_px is the
     * size in pixels, within the APP_CONFIG_*_PX_MIN..MAX range; *_bold is 0
     * or 1. */
    uint8_t title_px;
    uint8_t title_bold;
    uint8_t text_px;
    uint8_t text_bold;
    /* Automatic rotation (see APP_CONFIG_AUTO_*): minutes without a touch
     * before it starts (0 = off), seconds per screen, whether the overview
     * is one of its screens, and whether it pauses while the screen is
     * dimmed for the night (on unless unticked on the setup page). */
    uint16_t auto_idle_min;
    uint16_t auto_dwell_s;
    uint8_t auto_overview;
    uint8_t ov_show; /* the overview is one of the screens (on unless unticked) */
    uint8_t auto_night_pause;
    app_rot_plan_t rot_plan[APP_ROT_PLANS];
    char ais_client_id[APP_CONFIG_AIS_CRED_MAX];
    char ais_client_secret[APP_CONFIG_AIS_CRED_MAX];
    /* Empty = use the compiled-in CONFIG_MULTIDISPLAY_USER_AGENT as is. */
    char yr_email[APP_CONFIG_EMAIL_MAX];
    /* The setup page's password; empty = none (see wifi_provision.c). */
    char web_pass[APP_CONFIG_PASS_MAX];
    /* Firmware updates: install new firmware from ota_url automatically
     * (off unless ticked on the setup page), at the scheduled checks: at
     * ota_at local time and every ota_every_h hours from then. ota_url is
     * also what "Check now" on the setup page checks. */
    uint8_t ota_auto;
    uint16_t ota_at;
    uint8_t ota_every_h;
    char ota_url[APP_CONFIG_OTA_URL_MAX];
    /* A valid host name (see app_config_hostname); per display, so not in
     * settings backups. */
    char device_name[APP_CONFIG_DEVNAME_MAX];
    /* Whether /screen may switch the screen on show, for screenshots of a
     * given screen (off unless ticked). Per display, so not in backups. */
    uint8_t screen_ctl;
    /* Whether the navigation page is served at / (on unless unticked). Per
     * display, so not in backups. */
    uint8_t nav_page;
    /* Whether a swipe up from the bottom edge of the display opens a menu
     * of the screens (on unless unticked). */
    uint8_t swipe_nav;
    /* On that menu: the display's IP address (off unless ticked), and a QR
     * code with the link to its page (on unless unticked). */
    uint8_t nav_ip;
    uint8_t nav_qr;
    /* The calendar screen: shown, in the rotation, and its calendars' iCal
     * addresses ("" = unused; see app_config_cal_url_valid). */
    uint8_t cal_show;
    uint8_t cal_rotate;
    char cal_url[APP_CONFIG_CAL_FEEDS][APP_CONFIG_CAL_URL_MAX];
    /* The satellite image of Europe: shown, and in the rotation. (The
     * close-ups around each location are APP_SHOW_SAT.) sat_zoom is how much
     * the close-ups are blown up (APP_CONFIG_SAT_ZOOM_*); with sat_visible
     * the visible-light image is shown instead of the infrared one while
     * it is light everywhere shown. */
    uint8_t sat_show;
    uint8_t sat_rotate;
    uint8_t sat_zoom;
    uint8_t sat_visible;
    /* The month calendar (five weeks with week numbers and holidays):
     * shown, and in the rotation. */
    uint8_t mon_show;
    uint8_t mon_rotate;
    /* On it: the moon's phases, and other astronomical events (equinoxes,
     * solstices, eclipses, supermoons, meteor showers); both on unless
     * unticked. */
    uint8_t mon_moon;
    uint8_t mon_astro;
    /* On it too: the events from the calendar screen's calendars (cal_url);
     * off unless ticked. */
    uint8_t mon_cal;
    /* The clock screen (time, date and the temperatures indoors and
     * outdoors): shown, and in the rotation. */
    uint8_t clk_show;
    uint8_t clk_rotate;
    /* Whether it shows the temperature indoors (from the chip's sensor,
     * which can be far off); shown unless unticked. */
    uint8_t clk_in;
    /* Whose outdoor temperature it shows: location clk_out - 1, or none
     * with 0. The first location if never saved. */
    uint8_t clk_out;
    /* Added to the chip's temperature sensor (components/chip_temp.c) to
     * get the room's, in tenths of a degree; measured against a
     * thermometer on the setup page. Per display, so not in backups. */
    int16_t temp_offset_dc;
    /* The Spotify screen (main/spotify.c): shown, and in the rotation, and
     * the client ID of the app registered at Spotify for it ("" = none
     * yet). The login itself is per display, kept by
     * components/spotify_client.c, not here. sp_start: the rotation may
     * start from the Spotify screen (otherwise it stays until a tap);
     * sp_dark: the screen dark whatever the theme. */
    uint8_t sp_show;
    uint8_t sp_rotate;
    uint8_t sp_start;
    uint8_t sp_dark;
    char sp_client_id[APP_CONFIG_SPOTIFY_ID_MAX];
    /* The Sonos screen (main/sonos.c): shown, in the rotation, the rotation
     * may start from it, dark whatever the theme - as for Spotify - and the
     * room it shows first ("" = the first that plays). so_radios: the
     * channels on the picker's radio page. */
    uint8_t so_show;
    uint8_t so_rotate;
    uint8_t so_start;
    uint8_t so_dark;
    char so_room[APP_CONFIG_SONOS_ROOM_MAX];
    char so_radios[APP_CONFIG_SONOS_RADIOS_MAX];
    /* The ISS screen (main/iss.c): shown, and in the rotation, and the
     * location marked on its map: location iss_loc - 1, or none with 0.
     * The first location if never saved. */
    uint8_t iss_show;
    uint8_t iss_rotate;
    uint8_t iss_loc;
    /* The alarm screen (main/alarm.c): shown, and in the rotation. The
     * alarms themselves are kept apart (components/alarm_sched.h) and ring
     * whether the screen is shown or not. */
    uint8_t al_show;
    uint8_t al_rotate;
    /* The picture screen (main/pictures.c): shown, in the rotation, and the
     * seconds each picture stays (one of APP_CONFIG_PIC_SECS). */
    uint8_t pic_show;
    uint8_t pic_rotate;
    uint16_t pic_secs;
    /* Pictures shared by other displays (main/share.c): downloaded onto the
     * card by itself, from the groups in share_groups ("familien,venner";
     * "" = all the display is a member of on the update site). share_nick
     * is shown with the pictures this display shares, on the others'
     * /bilder pages ("" = none, share_nick_clean's). */
    uint8_t share_dl;
    char share_groups[SHARE_GROUPS_MAX];
    char share_nick[SHARE_NICK_MAX];
} app_config_t;

/**
 * Load the runtime configuration. Fields saved through the setup portal come
 * from NVS; anything never saved falls back to the compiled-in Kconfig
 * default (CONFIG_MULTIDISPLAY_*). Always succeeds - a blank NVS just
 * yields the defaults (a single location from the Kconfig coordinates).
 */
esp_err_t app_config_load(app_config_t *out);

/* The settings in the log, once at start. The log goes with error reports,
 * so nothing that says who or where: no network name, coordinates, place
 * names, addresses or room names. */
void app_config_log(const app_config_t *cfg);

/* The kinds of screen (1 << stop_kind_t) the rotation is held to on weekday
 * `wday` (0 = Sunday, as tm_wday) at `min` minutes past midnight, by the
 * first of rot_plan[] that covers it; 0 = the usual rotation. */
uint32_t app_config_rot_kinds(const app_config_t *cfg, int wday, int min);

/**
 * Persist the configuration to NVS and mark the device as provisioned.
 * location_count is clamped into [1, APP_CONFIG_MAX_LOCATIONS].
 */
esp_err_t app_config_save(const app_config_t *cfg);

/**
 * True once app_config_save() has stored a WiFi SSID - i.e. the setup portal
 * has been completed at least once. False on a fresh device.
 */
bool app_config_is_provisioned(void);

/**
 * `in` made into a host name in `out`: lower case, æ/ø/å as ae/o/aa, spaces
 * and other separators as '-', anything else left out, no '-' at either
 * end, at most out_len - 1 characters. "" if nothing usable is left.
 */
void app_config_hostname(const char *in, char *out, size_t out_len);

/* The usage guide's address: the folder "bruk/" on the update site that
 * `ota_url` (an http:// or https:// manifest address) is on, next to the
 * manifest. "" for anything else. */
void app_config_guide_url(const char *ota_url, char *out, size_t out_len);

/* Where the display's error reports go (server/feil/feil.py): the folder
 * "feil/" on the update site, as app_config_guide_url. */
void app_config_report_url(const char *ota_url, char *out, size_t out_len);

/* Where pictures are shared between displays (server/deling/deling.py):
 * the folder "deling/" on the update site, as app_config_guide_url. */
void app_config_share_url(const char *ota_url, char *out, size_t out_len);

/* Road traffic for the traffic screen (server/veg/veg.py): the folder
 * "veg/" on the update site, as app_config_guide_url. */
void app_config_road_url(const char *ota_url, char *out, size_t out_len);

/* A radio logo's address: `file` in the folder "bruk/radio/" next to the
 * manifest (scripts/build_radio_logos.py), as for the guide. "" if
 * `ota_url` gives none or it doesn't fit. */
void app_config_radio_url(const char *ota_url, const char *file, char *out, size_t out_len);

/* Radio `key` (of sonos_radios()) from the update site, which Sonos can
 * pause (server/radio/): "radio/<key>.mp3" next to the manifest, if
 * `ota_url` is http:// - the site on the home network, where the speakers
 * can reach it. "" otherwise or if it doesn't fit. */
void app_config_radio_stream_url(const char *ota_url, const char *key, char *out, size_t out_len);

/* Where Spotify sends the browser back after a login (server/spotify/):
 * the folder "spotify/" next to the manifest, if `ota_url` is https://
 * (Spotify takes nothing else for a home network). "" otherwise. */
void app_config_spotify_redirect(const char *ota_url, char *out, size_t out_len);

/* Whether `url` may be the update address: "" (no updates), or http:// or
 * https:// and then only the characters an address may hold (RFC 3986),
 * nothing that could break out of the pages it is shown on. */
bool app_config_ota_url_valid(const char *url);

/* Whether `id` may be a road camera's id: "" (the nearest), or letters,
 * digits, '_' and '-' only. */
bool app_config_road_cam_valid(const char *id);

/* Whether `ids` may be a location's cameras after the first: "" (none), or
 * 1 to APP_CONFIG_ROAD_CAMS - 1 ids, by commas. */
bool app_config_road_more_valid(const char *ids);

/* How many cameras, and so traffic screens, location `loc` has (at least
 * one), and the id of number `n` (from 0; "" = the nearest). */
int app_config_road_cams(const app_config_t *cfg, int loc);
void app_config_road_cam_id(const app_config_t *cfg, int loc, int n, char id[APP_CONFIG_ROAD_CAM_MAX]);

/* Whether `ids` may be the travel-time routes chosen: "" (the nearest), or
 * 1 to APP_CONFIG_ROAD_ROUTES_N ids as app_config_road_cam_valid's, by
 * commas. */
bool app_config_road_routes_valid(const char *ids);

/* Whether `id` looks like a Spotify client ID (32 hex digits). */
bool app_config_spotify_id_valid(const char *id);

/* The offset (tenths) that makes the chip's reading `chip_dc` the
 * thermometer's `ref_dc`. False if `ref_dc` isn't a room's temperature or
 * the offset would be out of range. */
bool app_config_temp_offset_from(int ref_dc, int chip_dc, int16_t *out);

/**
 * Bring every setting into its allowed range (as app_config_load does).
 */
void app_config_sanitize(app_config_t *cfg);

/**
 * The settings as JSON, for a backup (caller frees). The WiFi network, its
 * password and the BarentsWatch secret are included only with `secrets`; the
 * setup password and the calendar addresses never are. With n_events >= 0,
 * the display's own events e[0..n_events-1] too. NULL if out of memory.
 */
char *app_config_to_json(const app_config_t *cfg, bool secrets, const own_event_t *events, int n_events);

/* The same, and with n_alarms >= 0 the alarms a[0..n_alarms-1] too. */
char *app_config_to_json_alarms(const app_config_t *cfg, bool secrets, const own_event_t *events, int n_events,
                                const alarm_t *alarms, int n_alarms);

/* The alarms of a backup into a[ALARM_MAX]: their count, -2 if it has none
 * (an older backup: keep those there are), -1 with a Norwegian reason in
 * err if they aren't whole. */
int app_config_alarms_from_json(const char *json, alarm_t *a, char *err, size_t err_len);

/**
 * Apply a backup made by app_config_to_json on top of `cfg` (normally the
 * current settings, whose WiFi and secrets are kept unless the backup has
 * them). Settings missing from the JSON keep their value. False, with a Norwegian reason in `err`,
 * if it isn't such a backup or a location or event is invalid; `cfg` is
 * then unchanged. With `events` (room for OWN_MAX), the backup's own events
 * go there and *n_events is how many, or -1 if it has none (an older
 * backup: keep those there are).
 */
bool app_config_from_json(const char *json, app_config_t *cfg, own_event_t *events, int *n_events, char *err,
                          size_t err_len);

/**
 * Validate a latitude / longitude string: must parse fully as a number and
 * lie within [-90, 90] / [-180, 180].
 */
bool app_config_coord_valid(const char *text, bool is_latitude);

/**
 * Where location `i`'s ship traffic is centred: its own place for ships
 * (ship_at[i]) if one is set, else the location itself.
 */
const app_location_t *app_config_ship_centre(const app_config_t *cfg, int i);

/**
 * An iCal address the calendar screen can fetch: http://, https:// or
 * webcal:// (fetched as https://), with nothing that isn't printable ASCII.
 */
bool app_config_cal_url_valid(const char *text);

/**
 * Loose check of a contact email for the api.met.no User-Agent: one '@' with
 * text on both sides, and nothing that would break the header - no spaces,
 * control characters or parentheses.
 */
bool app_config_email_valid(const char *text);

/* The screen on show, kept so that a restart of any kind comes back up
 * with it: its kind and, for a location's, where the location is - not its
 * number among the screens, which changes as screens are turned on and off
 * and locations moved. `loc` is NULL for the screens one for the display;
 * `cam` is a traffic screen's camera (from 0), 0 for the others. */
esp_err_t app_config_save_last_view(uint8_t kind, const app_location_t *loc, uint8_t cam);

/* Which of `n` screens that was: kinds[i] of location locs[i] (-1: none)
 * with camera cams[i]. If that very one is gone, the first of its kind; else 0. One saved by
 * 1.47 and before is a number, and is taken as such. */
int app_config_find_last_view(const app_config_t *cfg, const uint8_t *kinds, const int8_t *locs,
                              const uint8_t *cams, int n);

/* Only the setup password (web_pass), as kept (wifi_provision_pass_keep):
 * main.c hashes one saved as typed by 1.46 and before. */
esp_err_t app_config_save_web_pass(const char *kept);

/* Whether the screens were last built with the Christmas decorations (main/theme.c):
 * used at power-on, before the clock is set, so the season shows from the
 * start. 0 if never saved. */
esp_err_t app_config_save_xmas_now(uint8_t on);
uint8_t app_config_load_xmas_now(void);

#endif
