/* Sonos speakers on the display (see sonos_client.h): finding them, and
 * their UPnP control on port 1400. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "http_util.h"
#include "sd_cache.h"
#include "sonos_client.h"
#include "yr_client.h"

static const char *TAG = "sonos";

#define SO_TIMEOUT_MS   5000
#define SO_REPLY_MAX    (96 * 1024)  /* the favourites (~1.5 KB each) or the rooms */
#define SO_FAVS_ASKED   "30"         /* favourites asked for: some can't be started (Sonos Radio's) */
#define SO_IMAGE_MAX    (256 * 1024) /* a speaker's 640 px cover is ~90 KB */
#define SO_SSDP_MS      1500
/* Spotify as a Sonos service: 2311 in most places, 3079 in some. */
static const int SPOTIFY_SERVICES[] = { 2311, 3079 };

/* The state below is shared by the weather task (the Sonos screen) and the
 * alarm task: each function that touches it holds s_use for all of its
 * requests (USE()), as they come in twos and threes that belong together. */
static SemaphoreHandle_t s_use;

static bool use_begin(void)
{
    return xSemaphoreTakeRecursive(s_use, portMAX_DELAY) == pdTRUE;
}

static void use_end(const bool *held)
{
    if (*held) {
        xSemaphoreGiveRecursive(s_use);
    }
}
#define USE() __attribute__((cleanup(use_end), unused)) const bool in_use = use_begin()

static http_buf_t s_resp = { .max = SO_REPLY_MAX };
static int s_fault;              /* the last reply's UPnP error, 0 = none */
static char s_last_ip[16];       /* a speaker that answered */
static int s_spotify_service;    /* the one Sonos took, 0 = not known yet */

/* The rooms found last, for the setup page (under s_mu). */
static SemaphoreHandle_t s_mu;
static char s_known[SONOS_ROOMS_MAX][48];
static int s_known_count;

void sonos_client_init(void)
{
    s_use = xSemaphoreCreateRecursiveMutex();
    s_mu = xSemaphoreCreateMutex();
    assert(s_use != NULL && s_mu != NULL);
}

static esp_err_t on_event(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_DATA) {
        return http_buf_append(&s_resp, evt->data, evt->data_len, TAG);
    }
    return ESP_OK;
}

/* One action of `service` on the speaker at `ip`, with `args` (XML, already
 * escaped): ESP_OK on HTTP 200, the reply in s_resp; a fault's code in
 * s_fault. */
static esp_err_t soap(const char *ip, const char *service, const char *action, const char *args)
{
    static const struct {
        const char *service, *path;
    } PATHS[] = {
        { "AVTransport", "/MediaRenderer/AVTransport/Control" },
        { "RenderingControl", "/MediaRenderer/RenderingControl/Control" },
        { "GroupRenderingControl", "/MediaRenderer/GroupRenderingControl/Control" },
        { "ContentDirectory", "/MediaServer/ContentDirectory/Control" },
        { "ZoneGroupTopology", "/ZoneGroupTopology/Control" },
    };
    const char *path = NULL;
    for (size_t i = 0; i < sizeof(PATHS) / sizeof(PATHS[0]); i++) {
        if (strcmp(PATHS[i].service, service) == 0) {
            path = PATHS[i].path;
        }
    }
    if (path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t cap = strlen(args) + 512;
    char *body = malloc(cap);
    if (body == NULL) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(body, cap,
             "<?xml version=\"1.0\" encoding=\"utf-8\"?><s:Envelope "
             "xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
             "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
             "<u:%s xmlns:u=\"urn:schemas-upnp-org:service:%s:1\">%s</u:%s></s:Body></s:Envelope>",
             action, service, args, action);
    char url[80], soap_action[96];
    snprintf(url, sizeof(url), "http://%s:1400%s", ip, path);
    snprintf(soap_action, sizeof(soap_action), "\"urn:schemas-upnp-org:service:%s:1#%s\"", service, action);
    http_buf_reset(&s_resp);
    s_fault = 0;
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .event_handler = on_event,
        .timeout_ms = SO_TIMEOUT_MS,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (c == NULL) {
        free(body);
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_header(c, "Content-Type", "text/xml; charset=\"utf-8\"");
    esp_http_client_set_header(c, "SOAPACTION", soap_action);
    esp_http_client_set_post_field(c, body, (int)strlen(body));
    esp_err_t err = esp_http_client_perform(c);
    const int status = err == ESP_OK ? esp_http_client_get_status_code(c) : -1;
    esp_http_client_cleanup(c);
    free(body);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s at %s: %s", action, ip, esp_err_to_name(err));
        return err;
    }
    if (status != 200) {
        s_fault = sonos_parse_fault(s_resp.buf);
        ESP_LOGW(TAG, "%s at %s: HTTP %d, error %d", action, ip, status, s_fault);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* s_resp's body copied (each SOAP call reuses s_resp); NULL if none. */
static char *take_reply(void)
{
    return s_resp.buf ? strdup(s_resp.buf) : NULL;
}

/* --------------------------------------------------------------------------
 * Finding them
 * ------------------------------------------------------------------------ */

/* The home's household (sonos_ssdp_household), once a speaker of it has
 * answered: later searches take only its speakers, so a device posing as
 * one can't take over the screen. "" until then. */
static char s_household[64];

/* The first speaker to answer an SSDP search, into ip - of the household
 * found before, if one was. */
static bool ssdp_find(char *ip, size_t ip_len)
{
    const int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) {
        return false;
    }
    const struct timeval tv = { .tv_sec = 0, .tv_usec = 300 * 1000 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    static const char MSG[] = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\n"
                              "MX: 1\r\nST: urn:schemas-upnp-org:device:ZonePlayer:1\r\n\r\n";
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(1900) };
    inet_aton("239.255.255.250", &to.sin_addr);
    bool found = false;
    char buf[512];
    for (int tries = 0; tries < SO_SSDP_MS / 300 && !found; tries++) {
        if (tries % 2 == 0) {
            sendto(s, MSG, sizeof(MSG) - 1, 0, (struct sockaddr *)&to, sizeof(to));
        }
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        const int n = recvfrom(s, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &fl);
        if (n > 0) {
            buf[n] = '\0';
            char hh[sizeof(s_household)] = "";
            sonos_ssdp_household(buf, hh, sizeof(hh));
            if ((strstr(buf, "ZonePlayer") || strstr(buf, "Sonos")) &&
                (s_household[0] == '\0' || strcmp(hh, s_household) == 0)) {
                inet_ntoa_r(from.sin_addr, ip, ip_len);
                if (s_household[0] == '\0' && hh[0] != '\0') {
                    snprintf(s_household, sizeof(s_household), "%s", hh);
                    ESP_LOGI(TAG, "Sonos household known");
                }
                found = true;
            }
        }
    }
    close(s);
    return found;
}

static esp_err_t rooms_from(const char *ip, sonos_room_t *out, int max, int *count)
{
    esp_err_t err = soap(ip, "ZoneGroupTopology", "GetZoneGroupState", "");
    if (err != ESP_OK) {
        return err;
    }
    const int n = sonos_parse_rooms(s_resp.buf, out, max);
    if (n < 0) {
        ESP_LOGW(TAG, "Rooms: not a reply from %s", ip);
        return ESP_FAIL;
    }
    *count = n;
    return ESP_OK;
}

esp_err_t sonos_get_rooms(sonos_room_t *out, int max, int *count)
{
    USE();
    *count = 0;
    esp_err_t err = ESP_FAIL;
    if (s_last_ip[0]) {
        err = rooms_from(s_last_ip, out, max, count);
    }
    if (err != ESP_OK) {
        char ip[16];
        if (!ssdp_find(ip, sizeof(ip))) {
            ESP_LOGW(TAG, "No speaker answered");
            return ESP_ERR_NOT_FOUND;
        }
        if ((err = rooms_from(ip, out, max, count)) != ESP_OK) {
            return err;
        }
        if (strcmp(ip, s_last_ip) != 0) {
            ESP_LOGI(TAG, "Found %d rooms through %s", *count, ip);
        }
        snprintf(s_last_ip, sizeof(s_last_ip), "%s", ip);
    }
    if (s_mu != NULL && xSemaphoreTake(s_mu, portMAX_DELAY)) {
        s_known_count = *count;
        for (int i = 0; i < *count; i++) {
            snprintf(s_known[i], sizeof(s_known[i]), "%.47s", out[i].name);
        }
        xSemaphoreGive(s_mu);
    }
    return ESP_OK;
}

int sonos_known_rooms(char (*names)[48], int max)
{
    int n = 0;
    if (s_mu != NULL && xSemaphoreTake(s_mu, portMAX_DELAY)) {
        for (; n < s_known_count && n < max; n++) {
            snprintf(names[n], 48, "%.47s", s_known[n]);
        }
        xSemaphoreGive(s_mu);
    }
    return n;
}

/* --------------------------------------------------------------------------
 * Playing
 * ------------------------------------------------------------------------ */

#define INSTANCE "<InstanceID>0</InstanceID>"

/* The queue's play mode, asked of the room at most every SO_MODE_US (it
 * seldom changes, and the screen asks what plays every few seconds), or
 * as soon as the room or a mode set here (s_mode_us = 0) changes it. The
 * weather task's. */
#define SO_MODE_US (30 * 1000000LL)
static char s_mode_ip[16];
static bool s_mode_shuffle;
static int s_mode_repeat;
static int64_t s_mode_us; /* when asked; 0 = ask */

static bool play_mode(const sonos_room_t *room, bool *shuffle, int *repeat)
{
    const int64_t now = esp_timer_get_time();
    if (s_mode_us == 0 || now - s_mode_us > SO_MODE_US || strcmp(s_mode_ip, room->ip) != 0) {
        if (soap(room->ip, "AVTransport", "GetTransportSettings", INSTANCE) != ESP_OK ||
            !sonos_parse_play_mode(s_resp.buf, &s_mode_shuffle, &s_mode_repeat)) {
            s_mode_us = 0;
            return false;
        }
        snprintf(s_mode_ip, sizeof(s_mode_ip), "%s", room->ip);
        s_mode_us = now;
    }
    *shuffle = s_mode_shuffle;
    *repeat = s_mode_repeat;
    return true;
}

esp_err_t sonos_get_now(const sonos_room_t *room, sonos_now_t *out)
{
    USE();
    static const char *const ACTIONS[] = { "GetTransportInfo", "GetPositionInfo", "GetMediaInfo",
                                           "GetCurrentTransportActions" };
    char *r[4] = { 0 };
    esp_err_t err = ESP_OK;
    for (int i = 0; i < 4 && err == ESP_OK; i++) {
        if ((err = soap(room->ip, "AVTransport", ACTIONS[i], INSTANCE)) == ESP_OK && (r[i] = take_reply()) == NULL) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK) {
        out->volume = soap(room->ip, "GroupRenderingControl", "GetGroupVolume", INSTANCE) == ESP_OK
                          ? sonos_parse_volume(s_resp.buf)
                          : -1;
        if (!sonos_parse_now(r[0], r[1], r[2], r[3], room->ip, out)) {
            ESP_LOGW(TAG, "%s: not a reply", room->ip);
            err = ESP_FAIL;
        } else if (out->queue && !play_mode(room, &out->shuffle, &out->repeat)) {
            out->queue = false; /* no buttons for a mode not known */
        }
    }
    for (int i = 0; i < 4; i++) {
        free(r[i]);
    }
    return err;
}

esp_err_t sonos_get_state(const sonos_room_t *room, sonos_state_t *out)
{
    USE();
    const esp_err_t err = soap(room->ip, "AVTransport", "GetTransportInfo", INSTANCE);
    if (err != ESP_OK) {
        return err;
    }
    return sonos_parse_state(s_resp.buf, out) ? ESP_OK : ESP_FAIL;
}

esp_err_t sonos_join(const sonos_room_t *room, const char *coord_uuid)
{
    USE();
    ESP_LOGI(TAG, "%s joins a group", room->ip);
    char args[160];
    snprintf(args, sizeof(args), INSTANCE "<CurrentURI>x-rincon:%.31s</CurrentURI><CurrentURIMetaData>"
                                 "</CurrentURIMetaData>", coord_uuid);
    return soap(room->ip, "AVTransport", "SetAVTransportURI", args);
}

esp_err_t sonos_leave(const sonos_room_t *room)
{
    USE();
    ESP_LOGI(TAG, "%s leaves its group", room->ip);
    return soap(room->ip, "AVTransport", "BecomeCoordinatorOfStandaloneGroup", INSTANCE);
}

esp_err_t sonos_command(const sonos_room_t *room, sonos_cmd_t cmd, int value)
{
    USE();
    switch (cmd) {
    case SONOS_PLAY:
        return soap(room->ip, "AVTransport", "Play", INSTANCE "<Speed>1</Speed>");
    case SONOS_PAUSE:
        return soap(room->ip, "AVTransport", "Pause", INSTANCE);
    case SONOS_STOP:
        return soap(room->ip, "AVTransport", "Stop", INSTANCE);
    case SONOS_NEXT:
        return soap(room->ip, "AVTransport", "Next", INSTANCE);
    case SONOS_PREVIOUS:
        return soap(room->ip, "AVTransport", "Previous", INSTANCE);
    case SONOS_VOLUME: {
        /* The snapshot keeps the speakers' volumes relative to each other. */
        soap(room->ip, "GroupRenderingControl", "SnapshotGroupVolume", INSTANCE);
        char args[80];
        snprintf(args, sizeof(args), INSTANCE "<DesiredVolume>%d</DesiredVolume>",
                 value < 0 ? 0 : value > 100 ? 100 : value);
        return soap(room->ip, "GroupRenderingControl", "SetGroupVolume", args);
    }
    case SONOS_SEEK: {
        const int t = value < 0 ? 0 : value;
        char args[96];
        snprintf(args, sizeof(args), INSTANCE "<Unit>REL_TIME</Unit><Target>%d:%02d:%02d</Target>", t / 3600,
                 t / 60 % 60, t % 60);
        return soap(room->ip, "AVTransport", "Seek", args);
    }
    case SONOS_MODE: {
        char args[96];
        snprintf(args, sizeof(args), INSTANCE "<NewPlayMode>%s</NewPlayMode>", sonos_play_mode(value & 1, value >> 1));
        s_mode_us = 0; /* asked again with what plays next */
        return soap(room->ip, "AVTransport", "SetPlayMode", args);
    }
    }
    return ESP_ERR_INVALID_ARG;
}

esp_err_t sonos_get_favorites(const sonos_room_t *room, sonos_fav_t *out, int max, int *count)
{
    USE();
    *count = 0;
    const esp_err_t err = soap(room->ip, "ContentDirectory", "Browse",
                               "<ObjectID>FV:2</ObjectID><BrowseFlag>BrowseDirectChildren</BrowseFlag>"
                               "<Filter>*</Filter><StartingIndex>0</StartingIndex>"
                               "<RequestedCount>" SO_FAVS_ASKED "</RequestedCount><SortCriteria></SortCriteria>");
    if (err != ESP_OK) {
        return err;
    }
    const int n = sonos_parse_favorites(s_resp.buf, room->ip, out, max);
    if (n < 0) {
        return ESP_FAIL;
    }
    *count = n;
    return ESP_OK;
}

esp_err_t sonos_get_queue(const sonos_room_t *room, int start, sonos_track_t *out, int max, int *count,
                          int *total)
{
    USE();
    *count = *total = 0;
    char args[320];
    snprintf(args, sizeof(args),
             "<ObjectID>Q:0</ObjectID><BrowseFlag>BrowseDirectChildren</BrowseFlag>"
             "<Filter>dc:title,dc:creator</Filter><StartingIndex>%d</StartingIndex>"
             "<RequestedCount>%d</RequestedCount><SortCriteria></SortCriteria>",
             start > 1 ? start - 1 : 0, max);
    const esp_err_t err = soap(room->ip, "ContentDirectory", "Browse", args);
    if (err != ESP_OK) {
        return err;
    }
    int first = 1;
    const int n = sonos_parse_queue(s_resp.buf, out, max, &first, total);
    if (n < 0) {
        return ESP_FAIL;
    }
    *count = n;
    return ESP_OK;
}

esp_err_t sonos_play_track(const sonos_room_t *room, int n)
{
    USE();
    ESP_LOGI(TAG, "Playing the queue's track %d on %s", n, room->ip);
    char args[192];
    /* The queue as what plays (it may play the radio), then the track. */
    snprintf(args, sizeof(args), INSTANCE "<CurrentURI>x-rincon-queue:%s#0</CurrentURI><CurrentURIMetaData>"
                                 "</CurrentURIMetaData>", room->uuid);
    esp_err_t err = soap(room->ip, "AVTransport", "SetAVTransportURI", args);
    if (err == ESP_OK) {
        snprintf(args, sizeof(args), INSTANCE "<Unit>TRACK_NR</Unit><Target>%d</Target>", n > 0 ? n : 1);
        err = soap(room->ip, "AVTransport", "Seek", args);
    }
    return err == ESP_OK ? soap(room->ip, "AVTransport", "Play", INSTANCE "<Speed>1</Speed>") : err;
}

/* `uri` with `meta` (neither escaped yet) as an action's arguments:
 * "<uri_tag>..</uri_tag><meta_tag>..</meta_tag>", after `before`, before
 * `after`. NULL without memory. */
static char *uri_args(const char *before, const char *uri_tag, const char *uri, const char *meta_tag,
                      const char *meta, const char *after)
{
    const size_t ul = 6 * strlen(uri) + 1, ml = 6 * strlen(meta) + 1;
    const size_t cap = strlen(before) + ul + ml + strlen(after) + 128;
    char *args = malloc(cap), *eu = malloc(ul), *em = malloc(ml);
    if (args && eu && em && sonos_xml_escape(uri, eu, ul) && sonos_xml_escape(meta, em, ml)) {
        snprintf(args, cap, "%s<%s>%s</%s><%s>%s</%s>%s", before, uri_tag, eu, uri_tag, meta_tag, em, meta_tag,
                 after);
    } else {
        free(args);
        args = NULL;
    }
    free(eu);
    free(em);
    return args;
}

/* The room's queue replaced by `uri` (a container or a track), played. */
static esp_err_t play_queued(const sonos_room_t *room, const char *uri, const char *meta)
{
    char *args = uri_args(INSTANCE, "EnqueuedURI", uri, "EnqueuedURIMetaData", meta,
                          "<DesiredFirstTrackNumberEnqueued>0</DesiredFirstTrackNumberEnqueued>"
                          "<EnqueueAsNext>0</EnqueueAsNext>");
    if (args == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = soap(room->ip, "AVTransport", "RemoveAllTracksFromQueue", INSTANCE);
    if (err == ESP_OK) {
        err = soap(room->ip, "AVTransport", "AddURIToQueue", args);
    }
    free(args);
    if (err != ESP_OK) {
        return err;
    }
    char queue[192];
    snprintf(queue, sizeof(queue), INSTANCE "<CurrentURI>x-rincon-queue:%s#0</CurrentURI><CurrentURIMetaData>"
                                   "</CurrentURIMetaData>", room->uuid);
    if ((err = soap(room->ip, "AVTransport", "SetAVTransportURI", queue)) != ESP_OK) {
        return err;
    }
    return soap(room->ip, "AVTransport", "Play", INSTANCE "<Speed>1</Speed>");
}

/* `uri` (a stream, not queued) played in the room. */
static esp_err_t play_uri(const sonos_room_t *room, const char *uri, const char *meta)
{
    char *args = uri_args(INSTANCE, "CurrentURI", uri, "CurrentURIMetaData", meta, "");
    if (args == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = soap(room->ip, "AVTransport", "SetAVTransportURI", args);
    free(args);
    if (err == ESP_OK) {
        err = soap(room->ip, "AVTransport", "Play", INSTANCE "<Speed>1</Speed>");
    }
    return err;
}

esp_err_t sonos_play_favorite(const sonos_room_t *room, const sonos_fav_t *fav)
{
    USE();
    ESP_LOGI(TAG, "Playing a favourite on %s", room->ip);
    if (strncmp(fav->uri, "x-rincon-cpcontainer:", 21) == 0) {
        return play_queued(room, fav->uri, fav->meta); /* a playlist or album */
    }
    return play_uri(room, fav->uri, fav->meta);
}

esp_err_t sonos_play_radio(const sonos_room_t *room, const sonos_radio_t *radio, const char *art,
                           const char *pausable)
{
    USE();
    ESP_LOGI(TAG, "Playing %s on %s", radio->name, room->ip);
    char uri[160];
    char *meta = malloc(1024);
    if (meta == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t err = sonos_radio_share(radio, art, pausable, uri, sizeof(uri), meta, 1024)
                              ? play_uri(room, uri, meta)
                              : ESP_ERR_INVALID_ARG;
    free(meta);
    return err;
}

esp_err_t sonos_radio_status(const sonos_room_t *room, const char *uri, int skip, sonos_radio_status_t *out)
{
    char url[256];
    if (!sonos_radio_status_url(uri, room->ip, skip, url, sizeof(url))) {
        return ESP_ERR_INVALID_ARG;
    }
    char *body = NULL;
    esp_err_t err = http_get_body(url, yr_client_user_agent(), SO_TIMEOUT_MS, 2048, &body, TAG);
    if (err == ESP_OK && !sonos_parse_radio_status(body, uri, out)) {
        err = ESP_ERR_NOT_FOUND;
    }
    free(body);
    return err;
}

esp_err_t sonos_play_spotify(const sonos_room_t *room, const char *spotify_uri)
{
    USE();
    ESP_LOGI(TAG, "Playing from Spotify on %s", room->ip);
    char uri[160];
    char *meta = malloc(1024);
    if (meta == NULL) {
        return ESP_ERR_NO_MEM;
    }
    /* The one that worked before first. */
    int order[2] = { SPOTIFY_SERVICES[0], SPOTIFY_SERVICES[1] };
    if (s_spotify_service == SPOTIFY_SERVICES[1]) {
        order[0] = SPOTIFY_SERVICES[1];
        order[1] = SPOTIFY_SERVICES[0];
    }
    esp_err_t err = ESP_ERR_INVALID_ARG;
    for (int i = 0; i < 2; i++) {
        const int svc = order[i];
        if (!sonos_spotify_share(spotify_uri, svc, uri, sizeof(uri), meta, 1024)) {
            break;
        }
        err = play_queued(room, uri, meta);
        if (err == ESP_OK) {
            s_spotify_service = svc;
            break;
        }
        if (s_fault == 0) {
            break; /* not refused: the network */
        }
        err = SONOS_ERR_NO_SPOTIFY;
    }
    free(meta);
    return err;
}

/* --------------------------------------------------------------------------
 * Covers
 * ------------------------------------------------------------------------ */

esp_err_t sonos_get_image(const char *url, uint32_t keep_s, unsigned char **data, size_t *len)
{
    http_buf_t b = { .max = SO_IMAGE_MAX };
    const bool https = strncmp(url, "https://", 8) == 0;
    const esp_err_t err =
        keep_s ? sd_cache_http_get(SD_CACHE_COVER, url, keep_s, yr_client_user_agent(), SO_TIMEOUT_MS, https, &b,
                                   TAG, NULL)
             : http_get_buf(url, yr_client_user_agent(), SO_TIMEOUT_MS, https, &b, TAG);
    if (err != ESP_OK || b.buf == NULL) {
        http_buf_free(&b);
        return err != ESP_OK ? err : ESP_FAIL;
    }
    *data = (unsigned char *)b.buf;
    *len = b.len;
    return ESP_OK;
}

void sonos_client_release(void)
{
    USE();
    http_buf_free(&s_resp);
}

/* --------------------------------------------------------------------------
 * Events
 * ------------------------------------------------------------------------ */

typedef struct {
    char sid[SONOS_SID_MAX];
    int timeout_s;
} gena_reply_t;

static esp_err_t on_gena(esp_http_client_event_t *evt)
{
    gena_reply_t *r = evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_HEADER) {
        if (strcasecmp(evt->header_key, "SID") == 0) {
            snprintf(r->sid, sizeof(r->sid), "%s", evt->header_value);
        } else if (strcasecmp(evt->header_key, "TIMEOUT") == 0 &&
                   strncasecmp(evt->header_value, "Second-", 7) == 0) {
            r->timeout_s = atoi(evt->header_value + 7);
        }
    }
    return ESP_OK;
}

static const char *event_path(const char *service)
{
    return strcmp(service, "AVTransport") == 0             ? "/MediaRenderer/AVTransport/Event"
         : strcmp(service, "GroupRenderingControl") == 0   ? "/MediaRenderer/GroupRenderingControl/Event"
         : strcmp(service, "RenderingControl") == 0        ? "/MediaRenderer/RenderingControl/Event"
                                                           : NULL;
}

/* SUBSCRIBE (renewing if sid is set) or UNSUBSCRIBE: the HTTP status, or
 * -1 if there was no answer. */
static int gena(esp_http_client_method_t method, const char *ip, const char *service, const char *callback,
                const char *sid, int timeout_s, gena_reply_t *reply)
{
    const char *path = event_path(service);
    if (path == NULL) {
        return -1;
    }
    char url[96], header[160];
    snprintf(url, sizeof(url), "http://%s:1400%s", ip, path);
    esp_http_client_config_t cfg = {
        .url = url,
        .method = method,
        .event_handler = on_gena,
        .user_data = reply,
        .timeout_ms = SO_TIMEOUT_MS,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (c == NULL) {
        return -1;
    }
    if (sid != NULL && sid[0]) {
        esp_http_client_set_header(c, "SID", sid);
    } else if (callback != NULL) {
        snprintf(header, sizeof(header), "<%s>", callback);
        esp_http_client_set_header(c, "CALLBACK", header);
        esp_http_client_set_header(c, "NT", "upnp:event");
    }
    if (method == HTTP_METHOD_SUBSCRIBE) {
        snprintf(header, sizeof(header), "Second-%d", timeout_s);
        esp_http_client_set_header(c, "TIMEOUT", header);
    }
    /* The answer has no body and no Content-Length, only "Connection:
     * close", which the client calls incomplete: the headers are what
     * count. */
    const esp_err_t err = esp_http_client_perform(c);
    const bool answered = err == ESP_OK || err == ESP_ERR_HTTP_INCOMPLETE_DATA;
    const int status = answered ? esp_http_client_get_status_code(c) : -1;
    esp_http_client_cleanup(c);
    if (!answered) {
        ESP_LOGW(TAG, "%s %s at %s: %s", method == HTTP_METHOD_SUBSCRIBE ? "Subscribe" : "Unsubscribe", service,
                 ip, esp_err_to_name(err));
    }
    return status;
}

esp_err_t sonos_subscribe(const char *ip, const char *service, const char *callback, char *sid, size_t sid_len,
                          int *timeout_s)
{
    gena_reply_t r = { .timeout_s = 0 };
    const bool renew = sid[0] != '\0';
    const int status = gena(HTTP_METHOD_SUBSCRIBE, ip, service, callback, sid, *timeout_s, &r);
    if (status != 200) {
        if (status > 0) {
            ESP_LOGW(TAG, "%s %s at %s: HTTP %d", renew ? "Renewing" : "Subscribing to", service, ip, status);
        }
        return status == 412 ? ESP_ERR_NOT_FOUND : ESP_FAIL; /* 412: the speaker no longer has it */
    }
    if (!renew) {
        if (r.sid[0] == '\0') {
            return ESP_FAIL;
        }
        snprintf(sid, sid_len, "%s", r.sid);
    }
    if (r.timeout_s > 0) {
        *timeout_s = r.timeout_s;
    }
    return ESP_OK;
}

esp_err_t sonos_unsubscribe(const char *ip, const char *service, const char *sid)
{
    gena_reply_t r = { .timeout_s = 0 };
    return gena(HTTP_METHOD_UNSUBSCRIBE, ip, service, NULL, sid, 0, &r) == 200 ? ESP_OK : ESP_FAIL;
}
