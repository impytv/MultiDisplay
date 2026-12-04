#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "road_client.h"


/* `name`'s text into dst, cut at a whole UTF-8 character; "" if absent. */
static void get_str(const cJSON *o, const char *name, char *dst, size_t len)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, name);
    dst[0] = '\0';
    if (!cJSON_IsString(v) || v->valuestring == NULL) {
        return;
    }
    size_t n = strlen(v->valuestring);
    if (n >= len) {
        n = len - 1;
        while (n > 0 && ((unsigned char)v->valuestring[n] & 0xC0) == 0x80) {
            n--; /* not inside a character */
        }
    }
    memcpy(dst, v->valuestring, n);
    dst[n] = '\0';
}

static double get_num(const cJSON *o, const char *name, double absent)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, name);
    return cJSON_IsNumber(v) && isfinite(v->valuedouble) ? v->valuedouble : absent;
}

bool road_parse(const char *json, road_t *out)
{
    memset(out, 0, sizeof(*out));
    out->air = out->surface = out->wind = out->gust = out->precip = out->friction = NAN;
    out->wind_dir = out->humidity = out->visibility = -1;
    cJSON *root = cJSON_Parse(json);
    if (!cJSON_IsObject(root) || !cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(root, "meldinger"))) {
        cJSON_Delete(root);
        return false;
    }
    const cJSON *cam = cJSON_GetObjectItemCaseSensitive(root, "kamera");
    if (cJSON_IsObject(cam)) {
        get_str(cam, "id", out->cam_id, sizeof(out->cam_id));
        out->has_cam = out->cam_id[0] != '\0';
        get_str(cam, "navn", out->cam_name, sizeof(out->cam_name));
        get_str(cam, "retning", out->cam_dir, sizeof(out->cam_dir));
        get_str(cam, "veg", out->cam_road, sizeof(out->cam_road));
        out->cam_km = (float)get_num(cam, "km", 0);
        out->taken = (int64_t)get_num(cam, "tatt", 0);
    }
    const cJSON *tr;
    cJSON_ArrayForEach(tr, cJSON_GetObjectItemCaseSensitive(root, "reisetider"))
    {
        road_travel_t *t = &out->travel[out->travel_count];
        if (out->travel_count == ROAD_TRAVEL || !cJSON_IsObject(tr)) {
            break;
        }
        get_str(tr, "navn", t->name, sizeof(t->name));
        t->min = (int)get_num(tr, "min", -1);
        t->normal_min = (int)get_num(tr, "normal_min", t->min);
        char status[24] = "";
        get_str(tr, "status", status, sizeof(status));
        t->slow = strcmp(status, "heavy") == 0 || strcmp(status, "congested") == 0 ||
                  strcmp(status, "impossible") == 0;
        if (t->name[0] && t->min >= 0 && t->min < 1000) {
            out->travel_count++;
        }
    }
    const cJSON *wx = cJSON_GetObjectItemCaseSensitive(root, "vaer");
    if (cJSON_IsObject(wx)) {
        out->has_wx = true;
        get_str(wx, "navn", out->wx_name, sizeof(out->wx_name));
        out->wx_km = (float)get_num(wx, "km", 0);
        out->wx_time = (int64_t)get_num(wx, "tid", 0);
        out->air = (float)get_num(wx, "luft", NAN);
        out->surface = (float)get_num(wx, "veg", NAN);
        out->wind = (float)get_num(wx, "vind", NAN);
        out->gust = (float)get_num(wx, "kast", NAN);
        out->precip = (float)get_num(wx, "nedbor", NAN);
        out->friction = (float)get_num(wx, "friksjon", NAN);
        out->wind_dir = (int)get_num(wx, "retning", -1);
        out->humidity = (int)get_num(wx, "fukt", -1);
        out->visibility = (int)get_num(wx, "sikt", -1);
        get_str(wx, "fore", out->condition, sizeof(out->condition));
    }
    const cJSON *msgs = cJSON_GetObjectItemCaseSensitive(root, "meldinger");
    const cJSON *m;
    cJSON_ArrayForEach(m, msgs)
    {
        if (out->count >= ROAD_MSGS) {
            break;
        }
        if (!cJSON_IsObject(m)) {
            continue;
        }
        road_msg_t *r = &out->msgs[out->count];
        get_str(m, "type", r->kind, sizeof(r->kind));
        get_str(m, "veg", r->road, sizeof(r->road));
        get_str(m, "sted", r->place, sizeof(r->place));
        get_str(m, "tekst", r->text, sizeof(r->text));
        r->km = (float)get_num(m, "km", 0);
        const double sev = get_num(m, "alvor", 0);
        r->severity = (uint8_t)(sev >= 0 && sev <= 4 ? sev : 0);
        r->closed = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "stengt"));
        r->until = (int64_t)get_num(m, "til", 0);
        if (r->kind[0] != '\0') {
            out->count++;
        }
    }
    out->total = (int)get_num(root, "antall", out->count);
    if (out->total < out->count) {
        out->total = out->count;
    }
    cJSON_Delete(root);
    return true;
}

/* A camera id as veg.py takes it: letters, digits, '_' and '-'. */
static bool id_ok(const char *id)
{
    if (id[0] == '\0' || strlen(id) >= ROAD_ID_MAX) {
        return false;
    }
    for (const char *p = id; *p; p++) {
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '_' ||
              *p == '-')) {
            return false;
        }
    }
    return true;
}

/* Whether `ids` is route ids by commas (each as id_ok's). */
static bool ids_ok(const char *ids)
{
    char one[ROAD_ID_MAX];
    for (const char *p = ids;;) {
        const char *comma = strchr(p, ',');
        const size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == 0 || len >= sizeof(one)) {
            return false;
        }
        memcpy(one, p, len);
        one[len] = '\0';
        if (!id_ok(one)) {
            return false;
        }
        if (comma == NULL) {
            return true;
        }
        p = comma + 1;
    }
}

bool road_sted_path(double lat, double lon, int km, const char *cam_id, const char *routes, char *out, size_t len)
{
    const bool chosen = routes != NULL && routes[0] != '\0' && ids_ok(routes);
    const int n = snprintf(out, len, "sted?lat=%.5f&lon=%.5f&km=%d&kamera=%s%s%s", lat, lon, km,
                           id_ok(cam_id) ? cam_id : "", chosen ? "&ruter=" : "", chosen ? routes : "");
    return n > 0 && (size_t)n < len;
}

bool road_image_path(const char *cam_id, int w, int h, char *out, size_t len)
{
    if (!id_ok(cam_id)) {
        return false;
    }
    const int n = snprintf(out, len, "bilde?id=%s&w=%d&h=%d", cam_id, w, h);
    return n > 0 && (size_t)n < len;
}
