/* Settings backup (app_config_to_json / app_config_from_json): the setup
 * page's "Sikkerhetskopi". A versioned JSON file, readable and editable by
 * hand. The WiFi network, its password and the BarentsWatch secret are in it
 * only when asked for; the setup password and the calendar addresses never.
 * The display's own events (components/own_events.c) are a list of their
 * own, "events". */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#include "app_config.h"
#include "form_util.h"
#include "own_events.h"

#define BACKUP_FORMAT  "multidisplay-innstillinger"
#define BACKUP_VERSION 1

static void add_hhmm(cJSON *o, const char *key, uint16_t min)
{
    char t[8];
    snprintf(t, sizeof(t), "%02u:%02u", (unsigned)(min / 60 % 24), (unsigned)(min % 60));
    cJSON_AddStringToObject(o, key, t);
}

char *app_config_to_json(const app_config_t *c, bool secrets, const own_event_t *events, int n_events)
{
    return app_config_to_json_alarms(c, secrets, events, n_events, NULL, -1);
}

int app_config_alarms_from_json(const char *json, alarm_t *a, char *err, size_t err_len)
{
    cJSON *root = cJSON_Parse(json);
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(root, "alarms");
    const int n = list == NULL ? -2 : alarm_from_json(list, a, err, err_len);
    cJSON_Delete(root);
    return n;
}

char *app_config_to_json_alarms(const app_config_t *c, bool secrets, const own_event_t *events, int n_events,
                                const alarm_t *alarms, int n_alarms)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    cJSON_AddStringToObject(root, "format", BACKUP_FORMAT);
    cJSON_AddNumberToObject(root, "version", BACKUP_VERSION);
    cJSON_AddNumberToObject(root, "theme", c->theme);
    cJSON_AddNumberToObject(root, "christmas", c->xmas);

    cJSON *night = cJSON_AddObjectToObject(root, "night");
    cJSON_AddBoolToObject(night, "enabled", c->dim_enabled);
    add_hhmm(night, "from", c->dim_start);
    add_hhmm(night, "to", c->dim_end);
    cJSON_AddBoolToObject(night, "screen_off", c->night_off);
    cJSON_AddNumberToObject(night, "wake_minutes", c->night_wake_min);

    cJSON *fonts = cJSON_AddObjectToObject(root, "fonts");
    cJSON_AddNumberToObject(fonts, "title_px", c->title_px);
    cJSON_AddBoolToObject(fonts, "title_bold", c->title_bold);
    cJSON_AddNumberToObject(fonts, "text_px", c->text_px);
    cJSON_AddBoolToObject(fonts, "text_bold", c->text_bold);

    cJSON *ov = cJSON_AddObjectToObject(root, "overview");
    cJSON_AddBoolToObject(ov, "show", c->ov_show);

    cJSON *rot = cJSON_AddObjectToObject(root, "rotation");
    cJSON_AddNumberToObject(rot, "idle_min", c->auto_idle_min);
    cJSON_AddNumberToObject(rot, "per_screen_s", c->auto_dwell_s);
    cJSON_AddBoolToObject(rot, "overview", c->auto_overview);
    cJSON_AddBoolToObject(rot, "pause_at_night", c->auto_night_pause);
    cJSON *plans = cJSON_AddArrayToObject(rot, "periods");
    for (int i = 0; i < APP_ROT_PLANS; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "enabled", c->rot_plan[i].on);
        cJSON_AddBoolToObject(o, "weekdays_only", c->rot_plan[i].workdays);
        add_hhmm(o, "from", c->rot_plan[i].from);
        add_hhmm(o, "to", c->rot_plan[i].to);
        cJSON_AddNumberToObject(o, "screens", c->rot_plan[i].kinds); /* 1 << stop_kind_t */
        cJSON_AddItemToArray(plans, o);
    }
    cJSON_AddBoolToObject(root, "swipe_menu", c->swipe_nav);
    cJSON_AddBoolToObject(root, "menu_ip", c->nav_ip);
    cJSON_AddBoolToObject(root, "menu_qr", c->nav_qr);

    cJSON_AddStringToObject(root, "yr_email", c->yr_email);
    cJSON_AddStringToObject(root, "barentswatch_client_id", c->ais_client_id);
    if (secrets) {
        cJSON_AddStringToObject(root, "barentswatch_client_secret", c->ais_client_secret);
        cJSON *wifi = cJSON_AddObjectToObject(root, "wifi");
        cJSON_AddStringToObject(wifi, "ssid", c->wifi_ssid);
        cJSON_AddStringToObject(wifi, "password", c->wifi_pass);
    }

    cJSON *upd = cJSON_AddObjectToObject(root, "updates");
    cJSON_AddBoolToObject(upd, "automatic", c->ota_auto);
    add_hhmm(upd, "at", c->ota_at);
    cJSON_AddNumberToObject(upd, "every_hours", c->ota_every_h);
    cJSON_AddStringToObject(upd, "url", c->ota_url);

    /* The calendar's addresses are secrets, so not here. */
    cJSON *cal = cJSON_AddObjectToObject(root, "calendar");
    cJSON_AddBoolToObject(cal, "show", c->cal_show);
    cJSON_AddBoolToObject(cal, "rotate", c->cal_rotate);

    cJSON *sat = cJSON_AddObjectToObject(root, "satellite");
    cJSON_AddBoolToObject(sat, "show", c->sat_show);
    cJSON_AddBoolToObject(sat, "rotate", c->sat_rotate);
    cJSON_AddNumberToObject(sat, "zoom", c->sat_zoom);
    cJSON_AddBoolToObject(sat, "visible_by_day", c->sat_visible);

    cJSON *mon = cJSON_AddObjectToObject(root, "month");
    cJSON_AddBoolToObject(mon, "show", c->mon_show);
    cJSON_AddBoolToObject(mon, "rotate", c->mon_rotate);
    cJSON_AddBoolToObject(mon, "moon_phases", c->mon_moon);
    cJSON_AddBoolToObject(mon, "astronomy", c->mon_astro);
    cJSON_AddBoolToObject(mon, "calendar_events", c->mon_cal);

    /* The temperature offset belongs to this board's sensor: not backed up. */
    cJSON *clk = cJSON_AddObjectToObject(root, "clock");
    cJSON_AddBoolToObject(clk, "show", c->clk_show);
    cJSON_AddBoolToObject(clk, "rotate", c->clk_rotate);
    cJSON_AddBoolToObject(clk, "indoor", c->clk_in);
    cJSON_AddNumberToObject(clk, "outdoor_location", c->clk_out); /* 1 = the first, 0 = none */

    cJSON *sp = cJSON_AddObjectToObject(root, "spotify"); /* the login is the display's own: not backed up */
    cJSON_AddBoolToObject(sp, "show", c->sp_show);
    cJSON_AddBoolToObject(sp, "rotate", c->sp_rotate);
    cJSON_AddBoolToObject(sp, "start_rotation", c->sp_start);
    cJSON_AddBoolToObject(sp, "dark", c->sp_dark);
    cJSON_AddStringToObject(sp, "client_id", c->sp_client_id);

    cJSON *so = cJSON_AddObjectToObject(root, "sonos");
    cJSON_AddBoolToObject(so, "show", c->so_show);
    cJSON_AddBoolToObject(so, "rotate", c->so_rotate);
    cJSON_AddBoolToObject(so, "start_rotation", c->so_start);
    cJSON_AddBoolToObject(so, "dark", c->so_dark);
    cJSON_AddStringToObject(so, "room", c->so_room);
    cJSON_AddStringToObject(so, "radios", c->so_radios);

    cJSON *iss = cJSON_AddObjectToObject(root, "iss");
    cJSON_AddBoolToObject(iss, "show", c->iss_show);
    cJSON_AddBoolToObject(iss, "rotate", c->iss_rotate);
    cJSON_AddNumberToObject(iss, "location", c->iss_loc); /* 1 = the first, 0 = none */

    cJSON *al = cJSON_AddObjectToObject(root, "alarm_screen");
    cJSON_AddBoolToObject(al, "show", c->al_show);
    cJSON_AddBoolToObject(al, "rotate", c->al_rotate);

    cJSON *pic = cJSON_AddObjectToObject(root, "pictures");
    cJSON_AddBoolToObject(pic, "show", c->pic_show);
    cJSON_AddBoolToObject(pic, "rotate", c->pic_rotate);
    cJSON_AddNumberToObject(pic, "seconds", c->pic_secs);
    cJSON_AddBoolToObject(pic, "share_download", c->share_dl);
    cJSON_AddStringToObject(pic, "share_groups", c->share_groups);
    cJSON_AddStringToObject(pic, "share_nickname", c->share_nick);

    cJSON *locs = cJSON_AddArrayToObject(root, "locations");
    for (int i = 0; i < c->location_count && i < APP_CONFIG_MAX_LOCATIONS; i++) {
        cJSON *l = cJSON_CreateObject();
        cJSON_AddStringToObject(l, "name", c->locations[i].name);
        cJSON_AddStringToObject(l, "lat", c->locations[i].lat);
        cJSON_AddStringToObject(l, "lon", c->locations[i].lon);
        cJSON_AddNumberToObject(l, "show", c->show[i]);
        cJSON_AddNumberToObject(l, "rotate", c->auto_show[i]);
        cJSON_AddNumberToObject(l, "aircraft_km", c->radar_km[i]);
        cJSON_AddNumberToObject(l, "ship_km", c->ship_km[i]);
        cJSON_AddNumberToObject(l, "ship_min_m", c->ship_min_len_m[i]);
        cJSON_AddNumberToObject(l, "ship_inner_km", c->ship_near_km[i]);
        cJSON_AddNumberToObject(l, "ship_inner_min_m", c->ship_near_min_len_m[i]);
        if (c->ship_at[i].lat[0] != '\0') {
            cJSON *sa = cJSON_AddObjectToObject(l, "ship_centre");
            cJSON_AddStringToObject(sa, "name", c->ship_at[i].name);
            cJSON_AddStringToObject(sa, "lat", c->ship_at[i].lat);
            cJSON_AddStringToObject(sa, "lon", c->ship_at[i].lon);
        }
        cJSON_AddNumberToObject(l, "rain_km", c->rain_km[i]);
        cJSON_AddStringToObject(l, "departures", c->departures[i]);
        cJSON_AddNumberToObject(l, "traffic_km", c->road_km[i]);
        cJSON_AddStringToObject(l, "traffic_camera", c->road_cam[i]);
        if (c->road_more[i][0] != '\0') {
            cJSON_AddStringToObject(l, "traffic_cameras_more", c->road_more[i]);
        }
        cJSON_AddStringToObject(l, "traffic_routes", c->road_routes[i]);
        cJSON_AddItemToArray(locs, l);
    }
    if (n_events >= 0) {
        cJSON *ev = own_to_json(events, n_events);
        if (ev == NULL) {
            cJSON_Delete(root);
            return NULL;
        }
        cJSON_AddItemToObject(root, "events", ev);
    }
    if (n_alarms >= 0) {
        cJSON *al = alarm_to_json(alarms, n_alarms);
        if (al == NULL) {
            cJSON_Delete(root);
            return NULL;
        }
        cJSON_AddItemToObject(root, "alarms", al);
    }
    char *text = cJSON_Print(root);
    cJSON_Delete(root);
    return text;
}

/* Setters that leave the field alone when the key is missing or of the
 * wrong type. */
static void get_u8(const cJSON *o, const char *k, uint8_t *dst)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    if (cJSON_IsNumber(v) && v->valuedouble >= 0 && v->valuedouble <= 255) {
        *dst = (uint8_t)v->valuedouble;
    }
}

static void get_u16(const cJSON *o, const char *k, uint16_t *dst)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    if (cJSON_IsNumber(v) && v->valuedouble >= 0 && v->valuedouble <= 65535) {
        *dst = (uint16_t)v->valuedouble;
    }
}

static void get_bool(const cJSON *o, const char *k, uint8_t *dst)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    if (cJSON_IsBool(v)) {
        *dst = cJSON_IsTrue(v) ? 1 : 0;
    }
}

/* A string that must fit; false if present but too long. */
static bool get_str(const cJSON *o, const char *k, char *dst, size_t len)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    if (!cJSON_IsString(v)) {
        return true;
    }
    if (strlen(v->valuestring) >= len) {
        return false;
    }
    snprintf(dst, len, "%s", v->valuestring);
    return true;
}

static void get_hhmm(const cJSON *o, const char *k, uint16_t *dst)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    const int m = cJSON_IsString(v) ? form_hhmm(v->valuestring) : -1; /* as typed on the setup page */
    if (m >= 0) {
        *dst = (uint16_t)m;
    }
}

bool app_config_from_json(const char *json, app_config_t *cfg, own_event_t *events, int *n_events, char *err,
                          size_t err_len)
{
    cJSON *root = cJSON_Parse(json);
    const cJSON *fmt = cJSON_GetObjectItemCaseSensitive(root, "format");
    const cJSON *ver = cJSON_GetObjectItemCaseSensitive(root, "version");
    if (root == NULL || !cJSON_IsString(fmt) || strcmp(fmt->valuestring, BACKUP_FORMAT) != 0) {
        snprintf(err, err_len, "Filen er ikke en sikkerhetskopi av innstillingene.");
        cJSON_Delete(root);
        return false;
    }
    if (!cJSON_IsNumber(ver) || ver->valuedouble > BACKUP_VERSION) {
        snprintf(err, err_len, "Sikkerhetskopien er fra en nyere programvare.");
        cJSON_Delete(root);
        return false;
    }

    /* Work on a copy: nothing changes unless all of it is good. */
    app_config_t *c = malloc(sizeof(*c));
    if (c == NULL) {
        snprintf(err, err_len, "Ikke nok minne.");
        cJSON_Delete(root);
        return false;
    }
    *c = *cfg;
    bool ok = true;

    get_u8(root, "theme", &c->theme);
    get_u8(root, "christmas", &c->xmas);
    const cJSON *night = cJSON_GetObjectItemCaseSensitive(root, "night");
    get_bool(night, "enabled", &c->dim_enabled);
    get_hhmm(night, "from", &c->dim_start);
    get_hhmm(night, "to", &c->dim_end);
    get_bool(night, "screen_off", &c->night_off);
    get_u8(night, "wake_minutes", &c->night_wake_min);
    const cJSON *fonts = cJSON_GetObjectItemCaseSensitive(root, "fonts");
    get_u8(fonts, "title_px", &c->title_px);
    get_bool(fonts, "title_bold", &c->title_bold);
    get_u8(fonts, "text_px", &c->text_px);
    get_bool(fonts, "text_bold", &c->text_bold);
    const cJSON *ov = cJSON_GetObjectItemCaseSensitive(root, "overview");
    get_bool(ov, "show", &c->ov_show);
    get_bool(ov, "ip", &c->nav_ip); /* where 1.51-1.53 had them; now menu_ip and menu_qr */
    get_bool(ov, "qr", &c->nav_qr);
    const cJSON *rot = cJSON_GetObjectItemCaseSensitive(root, "rotation");
    get_u16(rot, "idle_min", &c->auto_idle_min);
    get_u16(rot, "per_screen_s", &c->auto_dwell_s);
    get_bool(rot, "overview", &c->auto_overview);
    get_bool(rot, "pause_at_night", &c->auto_night_pause);
    const cJSON *plans = cJSON_GetObjectItemCaseSensitive(rot, "periods");
    for (int i = 0; cJSON_IsArray(plans) && i < APP_ROT_PLANS && i < cJSON_GetArraySize(plans); i++) {
        const cJSON *o = cJSON_GetArrayItem(plans, i);
        const cJSON *k = cJSON_GetObjectItemCaseSensitive(o, "screens");
        get_bool(o, "enabled", &c->rot_plan[i].on);
        get_bool(o, "weekdays_only", &c->rot_plan[i].workdays);
        get_hhmm(o, "from", &c->rot_plan[i].from);
        get_hhmm(o, "to", &c->rot_plan[i].to);
        if (cJSON_IsNumber(k) && k->valuedouble >= 0 && k->valuedouble < (double)(1u << STOP_KINDS)) {
            c->rot_plan[i].kinds = (uint32_t)k->valuedouble;
        }
    }
    get_bool(root, "swipe_menu", &c->swipe_nav);
    get_bool(root, "menu_ip", &c->nav_ip);
    get_bool(root, "menu_qr", &c->nav_qr);
    ok &= get_str(root, "yr_email", c->yr_email, sizeof(c->yr_email));
    if (!app_config_email_valid(c->yr_email)) {
        c->yr_email[0] = '\0';
    }
    char old_id[sizeof(c->ais_client_id)];
    snprintf(old_id, sizeof(old_id), "%s", c->ais_client_id);
    ok &= get_str(root, "barentswatch_client_id", c->ais_client_id, sizeof(c->ais_client_id));
    if (strcmp(old_id, c->ais_client_id) != 0) {
        c->ais_client_secret[0] = '\0'; /* the secret went with the old client */
    }
    ok &= get_str(root, "barentswatch_client_secret", c->ais_client_secret, sizeof(c->ais_client_secret));
    /* The WiFi, if the backup has it: a network without a password given is
     * taken as an open one. */
    const cJSON *wifi = cJSON_GetObjectItemCaseSensitive(root, "wifi");
    const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(wifi, "ssid");
    if (cJSON_IsString(ssid) && ssid->valuestring[0] != '\0') {
        ok &= get_str(wifi, "ssid", c->wifi_ssid, sizeof(c->wifi_ssid));
        c->wifi_pass[0] = '\0';
        ok &= get_str(wifi, "password", c->wifi_pass, sizeof(c->wifi_pass));
    }
    const cJSON *upd = cJSON_GetObjectItemCaseSensitive(root, "updates");
    get_bool(upd, "automatic", &c->ota_auto);
    get_hhmm(upd, "at", &c->ota_at);
    get_u8(upd, "every_hours", &c->ota_every_h);
    ok &= get_str(upd, "url", c->ota_url, sizeof(c->ota_url));
    if (!app_config_ota_url_valid(c->ota_url)) {
        snprintf(c->ota_url, sizeof(c->ota_url), "%s", cfg->ota_url);
    }
    const cJSON *cal = cJSON_GetObjectItemCaseSensitive(root, "calendar");
    get_bool(cal, "show", &c->cal_show);
    get_bool(cal, "rotate", &c->cal_rotate);
    const cJSON *sat = cJSON_GetObjectItemCaseSensitive(root, "satellite");
    get_bool(sat, "show", &c->sat_show);
    get_bool(sat, "rotate", &c->sat_rotate);
    get_u8(sat, "zoom", &c->sat_zoom);
    get_bool(sat, "visible_by_day", &c->sat_visible);
    const cJSON *mon = cJSON_GetObjectItemCaseSensitive(root, "month");
    get_bool(mon, "show", &c->mon_show);
    get_bool(mon, "rotate", &c->mon_rotate);
    get_bool(mon, "moon_phases", &c->mon_moon);
    get_bool(mon, "astronomy", &c->mon_astro);
    get_bool(mon, "calendar_events", &c->mon_cal);
    const cJSON *clk = cJSON_GetObjectItemCaseSensitive(root, "clock");
    get_bool(clk, "show", &c->clk_show);
    get_bool(clk, "rotate", &c->clk_rotate);
    get_bool(clk, "indoor", &c->clk_in);
    if (!c->temp_offset_dc) {
        c->clk_in = 0; /* the offset isn't in backups: not until this board is calibrated */
    }
    get_u8(clk, "outdoor_location", &c->clk_out);
    const cJSON *sp = cJSON_GetObjectItemCaseSensitive(root, "spotify");
    get_bool(sp, "show", &c->sp_show);
    get_bool(sp, "rotate", &c->sp_rotate);
    get_bool(sp, "start_rotation", &c->sp_start);
    get_bool(sp, "dark", &c->sp_dark);
    ok &= get_str(sp, "client_id", c->sp_client_id, sizeof(c->sp_client_id));
    const cJSON *so = cJSON_GetObjectItemCaseSensitive(root, "sonos");
    get_bool(so, "show", &c->so_show);
    get_bool(so, "rotate", &c->so_rotate);
    get_bool(so, "start_rotation", &c->so_start);
    get_bool(so, "dark", &c->so_dark);
    ok &= get_str(so, "room", c->so_room, sizeof(c->so_room));
    ok &= get_str(so, "radios", c->so_radios, sizeof(c->so_radios));
    const cJSON *iss = cJSON_GetObjectItemCaseSensitive(root, "iss");
    get_bool(iss, "show", &c->iss_show);
    get_bool(iss, "rotate", &c->iss_rotate);
    get_u8(iss, "location", &c->iss_loc);
    const cJSON *al = cJSON_GetObjectItemCaseSensitive(root, "alarm_screen");
    get_bool(al, "show", &c->al_show);
    get_bool(al, "rotate", &c->al_rotate);
    const cJSON *pic = cJSON_GetObjectItemCaseSensitive(root, "pictures");
    get_bool(pic, "show", &c->pic_show);
    get_bool(pic, "rotate", &c->pic_rotate);
    get_u16(pic, "seconds", &c->pic_secs);
    get_bool(pic, "share_download", &c->share_dl);
    ok &= get_str(pic, "share_groups", c->share_groups, sizeof(c->share_groups));
    ok &= get_str(pic, "share_nickname", c->share_nick, sizeof(c->share_nick));
    if (!ok) {
        snprintf(err, err_len, "En tekst i sikkerhetskopien er for lang.");
    }

    const cJSON *locs = cJSON_GetObjectItemCaseSensitive(root, "locations");
    if (ok && locs != NULL) {
        const int n = cJSON_GetArraySize(locs);
        if (!cJSON_IsArray(locs) || n < 1 || n > APP_CONFIG_MAX_LOCATIONS) {
            snprintf(err, err_len, "Sikkerhetskopien m\xC3\xA5 ha fra 1 til %d steder.", APP_CONFIG_MAX_LOCATIONS);
            ok = false;
        }
        for (int i = 0; ok && i < n; i++) {
            const cJSON *l = cJSON_GetArrayItem(locs, i);
            app_location_t loc = { 0 };
            ok = get_str(l, "name", loc.name, sizeof(loc.name)) && get_str(l, "lat", loc.lat, sizeof(loc.lat)) &&
                 get_str(l, "lon", loc.lon, sizeof(loc.lon));
            if (!ok || !app_config_coord_valid(loc.lat, true) || !app_config_coord_valid(loc.lon, false)) {
                snprintf(err, err_len, "Sted %d har ugyldig navn, breddegrad eller lengdegrad.", i + 1);
                ok = false;
                break;
            }
            c->locations[i] = loc;
            c->show[i] = APP_SHOW_WEATHER;
            c->auto_show[i] = 0;
            c->radar_km[i] = APP_CONFIG_RADAR_KM_DEFAULT;
            c->ship_km[i] = APP_CONFIG_SHIP_KM_DEFAULT;
            c->rain_km[i] = APP_CONFIG_RAIN_KM_DEFAULT;
            c->ship_min_len_m[i] = c->ship_near_km[i] = c->ship_near_min_len_m[i] = 0;
            c->departures[i][0] = '\0';
            c->road_km[i] = APP_CONFIG_ROAD_KM_DEFAULT;
            c->road_cam[i][0] = '\0';
            c->road_more[i][0] = '\0';
            c->road_routes[i][0] = '\0';
            memset(&c->ship_at[i], 0, sizeof(c->ship_at[i]));
            const cJSON *sa = cJSON_GetObjectItemCaseSensitive(l, "ship_centre");
            if (sa != NULL && !(get_str(sa, "name", c->ship_at[i].name, sizeof(c->ship_at[i].name)) &&
                                get_str(sa, "lat", c->ship_at[i].lat, sizeof(c->ship_at[i].lat)) &&
                                get_str(sa, "lon", c->ship_at[i].lon, sizeof(c->ship_at[i].lon)))) {
                memset(&c->ship_at[i], 0, sizeof(c->ship_at[i])); /* unusable: ships around the location */
            }
            get_u16(l, "show", &c->show[i]);
            get_u16(l, "rotate", &c->auto_show[i]);
            get_u16(l, "aircraft_km", &c->radar_km[i]);
            get_u16(l, "ship_km", &c->ship_km[i]);
            get_u16(l, "ship_min_m", &c->ship_min_len_m[i]);
            get_u16(l, "ship_inner_km", &c->ship_near_km[i]);
            get_u16(l, "ship_inner_min_m", &c->ship_near_min_len_m[i]);
            get_u16(l, "rain_km", &c->rain_km[i]);
            get_u16(l, "traffic_km", &c->road_km[i]);
            if (!get_str(l, "traffic_camera", c->road_cam[i], sizeof(c->road_cam[i]))) {
                c->road_cam[i][0] = '\0'; /* unusable: the nearest */
            }
            if (!get_str(l, "traffic_cameras_more", c->road_more[i], sizeof(c->road_more[i]))) {
                c->road_more[i][0] = '\0'; /* unusable: just the first */
            }
            if (!get_str(l, "traffic_routes", c->road_routes[i], sizeof(c->road_routes[i]))) {
                c->road_routes[i][0] = '\0'; /* unusable: the nearest */
            }
            if (!get_str(l, "departures", c->departures[i], sizeof(c->departures[i]))) {
                snprintf(err, err_len, "Avgangene for sted %d er for lange.", i + 1);
                ok = false;
            }
        }
        if (ok) {
            c->location_count = (uint8_t)n;
        }
    }
    if (n_events != NULL) {
        *n_events = -1;
    }
    const cJSON *ev = cJSON_GetObjectItemCaseSensitive(root, "events");
    if (ok && ev != NULL && events != NULL && n_events != NULL) {
        const int n = own_from_json(ev, events, err, err_len);
        ok = n >= 0;
        if (ok) {
            *n_events = n;
        }
    }
    cJSON_Delete(root);
    if (ok) {
        app_config_sanitize(c);
        *cfg = *c;
    }
    free(c);
    return ok;
}
