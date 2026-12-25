#include <stdlib.h>
#include "check.h"
#include "../../components/app_config.h"
#include "cJSON.h"
#include "nvs.h"

void test_config(void)
{
    test_nvs_clear();
    static app_config_t a, b;
    /* The season the screens were last built in, for a boot without the
     * clock (main/theme.c). */
    CHECK_INT(app_config_load_xmas_now(), 0);
    CHECK(app_config_save_xmas_now(1) == ESP_OK);
    CHECK_INT(app_config_load_xmas_now(), 1);
    CHECK(app_config_save_xmas_now(0) == ESP_OK);
    app_config_load(&a);                            /* the Kconfig defaults */
    CHECK_INT(a.location_count, 1);
    CHECK_STR(a.locations[0].name, "Oslo");
    CHECK_INT(a.ota_auto, 0);
    CHECK_STR(a.device_name, "multidisplay");
    CHECK_INT(a.ov_show, 1); /* the overview is shown unless unticked */
    CHECK_INT(a.nav_ip, 0);
    CHECK_INT(a.nav_qr, 1);
    CHECK_INT(a.ota_at, 3 * 60 + 30);
    CHECK_INT(a.ota_every_h, 24);
    CHECK_INT(a.screen_ctl, 0); /* off unless ticked */
    CHECK_INT(a.nav_page, 1);   /* on unless unticked */
    CHECK_INT(a.swipe_nav, 1);  /* on unless unticked */
    CHECK_INT(a.clk_in, 0);     /* indoors not until calibrated */
    CHECK_INT(a.night_wake_min, 2);
    a.night_wake_min = 7;       /* not a choice: the default */
    app_config_sanitize(&a);
    CHECK_INT(a.night_wake_min, 2);
    a.night_wake_min = 30;
    app_config_sanitize(&a);
    CHECK_INT(a.night_wake_min, 30);
    CHECK_INT(a.sp_start, 1);   /* the rotation may start from Spotify unless unticked */
    CHECK_INT(a.sp_dark, 0);    /* the theme's unless ticked */
    CHECK_INT(a.so_start, 1);   /* likewise for Sonos */
    CHECK_INT(a.so_show, 0);
    CHECK_STR(a.so_room, "");
    CHECK_STR(a.so_radios, APP_CONFIG_SONOS_RADIOS_DEFAULT);
    CHECK_INT(a.clk_out, 1);    /* outdoors at the first location */
    CHECK_INT(a.mon_cal, 0);    /* off unless ticked */
    CHECK_INT(a.theme, APP_THEME_LIGHT);
    CHECK_INT(a.xmas, APP_XMAS_SEASON); /* decorated through Christmas unless chosen otherwise */
    CHECK_INT(app_config_load_xmas_now(), 0);
    a.theme = 7;                /* not a theme: the light one */
    a.xmas = 5;
    app_config_sanitize(&a);
    CHECK_INT(a.theme, APP_THEME_LIGHT);
    CHECK_INT(a.xmas, APP_XMAS_SEASON); /* not a choice: the default */
    a.xmas = APP_XMAS_OFF;
    app_config_sanitize(&a);
    CHECK_INT(a.xmas, APP_XMAS_OFF); /* turned off stays off */
    CHECK(app_config_ship_centre(&a, 0) == &a.locations[0]); /* ships around the location itself */

    /* Save and load again: everything comes back. */
    snprintf(a.wifi_ssid, sizeof(a.wifi_ssid), "home");
    snprintf(a.wifi_pass, sizeof(a.wifi_pass), "secret1");
    snprintf(a.web_pass, sizeof(a.web_pass), "secret2");
    snprintf(a.ais_client_secret, sizeof(a.ais_client_secret), "secret3");
    snprintf(a.ais_client_id, sizeof(a.ais_client_id), "me@example.com:client");
    a.location_count = 2;
    snprintf(a.locations[1].name, sizeof(a.locations[1].name), "Kval\xC3\xB8ysletta");
    snprintf(a.locations[1].lat, sizeof(a.locations[1].lat), "69.6957");
    snprintf(a.locations[1].lon, sizeof(a.locations[1].lon), "18.8837");
    a.show[1] = APP_SHOW_WEATHER | APP_SHOW_SHIPS | APP_SHOW_SAT; /* a bit past the first byte */
    a.auto_show[1] = APP_SHOW_SAT;
    a.ship_km[1] = 30;
    snprintf(a.ship_at[1].name, sizeof(a.ship_at[1].name), "Troms\xC3\xB8ysundet");
    snprintf(a.ship_at[1].lat, sizeof(a.ship_at[1].lat), "69.6650");
    snprintf(a.ship_at[1].lon, sizeof(a.ship_at[1].lon), "18.9950");
    snprintf(a.departures[1], sizeof(a.departures[1]), "58858=VYG:Line:R31/v502");
    a.night_off = 1;
    a.night_wake_min = 10;
    a.dim_start = 22 * 60 + 23;
    a.ota_auto = 1;
    a.ota_at = 13 * 60 + 5;
    a.ota_every_h = 6;
    a.screen_ctl = 1;
    a.nav_page = 0;
    a.swipe_nav = 0;
    a.show[0] = APP_SHOW_WEATHER | APP_SHOW_TIDE | APP_SHOW_ROAD;
    a.road_km[0] = 25;
    snprintf(a.road_cam[0], sizeof(a.road_cam[0]), "3000047_2");
    snprintf(a.road_more[0], sizeof(a.road_more[0]), "0329003_1,1229052_2");
    snprintf(a.road_routes[0], sizeof(a.road_routes[0]), "100141,100142");
    a.cal_show = 1;
    a.ov_show = 0;
    a.nav_ip = 1;
    a.nav_qr = 0;
    a.cal_rotate = 1;
    a.sat_show = 1;
    a.sat_zoom = 2;
    a.sat_visible = 1;
    a.mon_show = 1;
    a.mon_moon = 1;
    a.mon_astro = 0;
    a.mon_cal = 1;
    a.clk_show = 1;
    a.iss_show = 1;
    a.iss_loc = 2;
    a.pic_show = 1;
    a.pic_rotate = 1;
    a.pic_secs = 300;
    snprintf(a.share_nick, sizeof(a.share_nick), "Mormor p\xc3\xa5 Hytta");
    a.clk_rotate = 1;
    a.clk_out = 2;
    a.clk_in = 0;
    a.sp_show = 1;
    a.sp_start = 0;
    a.sp_dark = 1;
    a.so_show = 1;
    a.so_start = 0;
    snprintf(a.so_room, sizeof(a.so_room), "Stua + Kj\xC3\xB8kken");
    snprintf(a.so_radios, sizeof(a.so_radios), "p4,nrk_p3");
    snprintf(a.sp_client_id, sizeof(a.sp_client_id), "0123456789abcdef0123456789abcdef");
    a.temp_offset_dc = -183;
    a.theme = APP_THEME_DARK;
    a.xmas = APP_XMAS_ON;
    snprintf(a.cal_url[0], sizeof(a.cal_url[0]), "https://calendar.google.com/calendar/ical/x/private-secret4/basic.ics");
    snprintf(a.cal_url[2], sizeof(a.cal_url[2]), "webcal://p01-caldav.icloud.com/published/2/secret5");
    CHECK(app_config_save(&a) == ESP_OK);
    CHECK(app_config_is_provisioned());
    app_config_load(&b);
    CHECK_INT(b.nav_ip, 1);
    CHECK_INT(b.nav_qr, 0);
    CHECK(memcmp(&a, &b, sizeof(a)) == 0);

    /* Every setting round-trips through a backup (with the secrets) but
     * those left out on purpose: a field added to one side and not the
     * other fails here, not on someone's restored display. */
    {
        static app_config_t d;
        char *full = app_config_to_json(&a, true, NULL, -1);
        CHECK(full != NULL);
        test_nvs_clear();
        app_config_load(&d); /* the defaults: nothing saved */
        CHECK(app_config_save(&a) == ESP_OK); /* back, for what follows */
        char why[96];
        CHECK(app_config_from_json(full, &d, NULL, NULL, why, sizeof(why)));
        /* This display's own: never in a backup. */
        memcpy(d.web_pass, a.web_pass, sizeof(d.web_pass));
        memcpy(d.cal_url, a.cal_url, sizeof(d.cal_url));
        memcpy(d.device_name, a.device_name, sizeof(d.device_name));
        d.temp_offset_dc = a.temp_offset_dc;
        d.screen_ctl = a.screen_ctl;
        d.nav_page = a.nav_page;
        d.clk_in = a.clk_in; /* only onto a calibrated board, tested below */
        CHECK(memcmp(&a, &d, sizeof(a)) == 0);
        cJSON_free(full);
    }

    /* The backup leaves out the WiFi and the secrets. */
    char *json = app_config_to_json(&a, false, NULL, -1);
    CHECK(json != NULL);
    CHECK(strstr(json, "secret") == NULL);
    CHECK(strstr(json, "\"home\"") == NULL);
    CHECK(strstr(json, "22:23") != NULL);

    /* Restored onto another display: its WiFi and secrets stay. */
    static app_config_t c;
    memset(&c, 0, sizeof(c));
    snprintf(c.wifi_ssid, sizeof(c.wifi_ssid), "other");
    snprintf(c.wifi_pass, sizeof(c.wifi_pass), "otherpass");
    snprintf(c.ais_client_id, sizeof(c.ais_client_id), "me@example.com:client");
    snprintf(c.ais_client_secret, sizeof(c.ais_client_secret), "kept");
    c.location_count = 1;
    c.nav_page = 1;
    c.swipe_nav = 1;
    c.temp_offset_dc = 25;
    c.clk_in = 1;
    c.sp_start = 1;
    c.sp_dark = 0;
    c.so_start = 1;
    char err[96];
    CHECK(app_config_from_json(json, &c, NULL, NULL, err, sizeof(err)));
    CHECK_STR(c.wifi_ssid, "other");
    CHECK_STR(c.wifi_pass, "otherpass");
    CHECK_STR(c.ais_client_secret, "kept");         /* same client id: the secret stays */
    CHECK_INT(c.location_count, 2);
    CHECK_STR(c.locations[1].name, "Kval\xC3\xB8ysletta");
    CHECK_INT(c.ship_km[1], 30);
    CHECK_STR(app_config_ship_centre(&c, 1)->lat, "69.6650");     /* the ships' own centre */
    CHECK_STR(c.ship_at[1].name, "Troms\xC3\xB8ysundet");
    CHECK(app_config_ship_centre(&c, 0) == &c.locations[0]);      /* none for the first */
    CHECK_STR(c.departures[1], "58858=VYG:Line:R31/v502");
    CHECK_INT(c.show[0], APP_SHOW_WEATHER | APP_SHOW_TIDE | APP_SHOW_ROAD);
    CHECK_INT(c.road_km[0], 25);
    CHECK_STR(c.road_cam[0], "3000047_2");
    CHECK_INT(c.road_km[1], APP_CONFIG_ROAD_KM_DEFAULT); /* not set: the default */
    CHECK_STR(c.road_cam[1], "");
    CHECK_STR(c.road_more[0], "0329003_1,1229052_2");
    CHECK_STR(c.road_more[1], "");
    CHECK_STR(c.road_routes[0], "100141,100142");
    CHECK_STR(c.road_routes[1], "");
    CHECK(c.cal_show && c.cal_rotate && c.cal_url[0][0] == '\0'); /* the calendar addresses aren't in it */
    CHECK_INT(c.ov_show, 0);
    CHECK_INT(c.nav_ip, 1);
    CHECK_INT(c.nav_qr, 0);
    CHECK_INT(c.theme, APP_THEME_DARK);
    CHECK_INT(c.xmas, APP_XMAS_ON);
    CHECK_INT(c.show[1], APP_SHOW_WEATHER | APP_SHOW_SHIPS | APP_SHOW_SAT);
    CHECK_INT(c.auto_show[1], APP_SHOW_SAT);
    CHECK(c.sat_show && !c.sat_rotate);
    CHECK_INT(c.sat_zoom, 2);
    CHECK_INT(c.sat_visible, 1);
    CHECK(c.mon_show && !c.mon_rotate && c.mon_moon && !c.mon_astro && c.mon_cal);
    CHECK(c.clk_show && c.clk_rotate);
    CHECK(c.iss_show && !c.iss_rotate);
    CHECK_INT(c.iss_loc, 2);
    CHECK(c.pic_show && c.pic_rotate);
    CHECK_INT(c.pic_secs, 300);
    CHECK_STR(c.share_nick, "Mormor p\xc3\xa5 Hytta");
    CHECK_INT(c.clk_out, 2);
    CHECK_INT(c.clk_in, 0);
    CHECK(c.sp_show && !c.sp_rotate);
    CHECK(!c.sp_start && c.sp_dark);
    CHECK(c.so_show && !c.so_rotate && !c.so_start && !c.so_dark);
    CHECK_STR(c.so_room, "Stua + Kj\xC3\xB8kken");
    CHECK_STR(c.so_radios, "p4,nrk_p3");
    CHECK_STR(c.sp_client_id, "0123456789abcdef0123456789abcdef");
    CHECK_INT(c.temp_offset_dc, 25);                /* this board's calibration stays */
    {
        /* Indoors from a backup only on a board that is calibrated. */
        static app_config_t src, dst;
        app_config_load(&src);
        src.clk_in = 1;
        char *bk = app_config_to_json(&src, false, NULL, -1);
        app_config_load(&dst);
        dst.temp_offset_dc = 0;
        CHECK(app_config_from_json(bk, &dst, NULL, NULL, err, sizeof(err)) && !dst.clk_in);
        dst.temp_offset_dc = -150;
        CHECK(app_config_from_json(bk, &dst, NULL, NULL, err, sizeof(err)) && dst.clk_in);
        /* The menu's address and QR code as 1.51-1.53 had them. */
        cJSON *was = cJSON_Parse(bk);
        cJSON_DeleteItemFromObjectCaseSensitive(was, "menu_ip");
        cJSON_DeleteItemFromObjectCaseSensitive(was, "menu_qr");
        cJSON *wov = cJSON_GetObjectItemCaseSensitive(was, "overview");
        cJSON_AddBoolToObject(wov, "ip", true);
        cJSON_AddBoolToObject(wov, "qr", false);
        char *old = cJSON_PrintUnformatted(was);
        dst.nav_ip = 0;
        dst.nav_qr = 1;
        CHECK(app_config_from_json(old, &dst, NULL, NULL, err, sizeof(err)) && dst.nav_ip == 1 && dst.nav_qr == 0);
        cJSON_free(old);
        cJSON_Delete(was);
        free(bk);
    }

    CHECK(app_config_cal_url_valid("https://outlook.office365.com/owa/calendar/a/b/calendar.ics"));
    CHECK(app_config_cal_url_valid("webcal://x.example/cal.ics"));
    CHECK(!app_config_cal_url_valid("ftp://x.example/cal.ics"));
    CHECK(!app_config_cal_url_valid("https://x.example/a b.ics"));
    CHECK(!app_config_cal_url_valid(""));
    CHECK_INT(c.night_off, 1);
    CHECK_INT(c.night_wake_min, 10);
    CHECK_INT(c.dim_start, 22 * 60 + 23);
    CHECK_INT(c.ota_auto, 1);
    CHECK_INT(c.ota_at, 13 * 60 + 5);
    CHECK_INT(c.ota_every_h, 6);
    CHECK_INT(c.screen_ctl, 0);                     /* this display's own setting stays */
    CHECK_INT(c.nav_page, 1);                       /* off in the backup's, on here */
    CHECK_INT(c.swipe_nav, 0);                      /* in the backup */

    /* An outdoor temperature for a location the list no longer has: the first's. */
    c.clk_out = 3;
    app_config_sanitize(&c);
    CHECK_INT(c.clk_out, 1);
    c.clk_out = 0;                                  /* none */
    app_config_sanitize(&c);
    CHECK_INT(c.clk_out, 0);

    /* A picture time the setup page doesn't offer: the default. */
    c.pic_secs = 45;
    app_config_sanitize(&c);
    CHECK_INT(c.pic_secs, APP_CONFIG_PIC_SECS_DEFAULT);
    c.pic_secs = 900;
    app_config_sanitize(&c);
    CHECK_INT(c.pic_secs, 900);

    /* A nickname from an old backup or NVS kept as the setup page keeps it. */
    snprintf(c.share_nick, sizeof(c.share_nick), " Mormor\n\tog  Morfar ");
    app_config_sanitize(&c);
    CHECK_STR(c.share_nick, "Mormor og Morfar");

    /* A different client id drops the secret, which belonged to the old one. */
    snprintf(c.ais_client_id, sizeof(c.ais_client_id), "someone-else");
    CHECK(app_config_from_json(json, &c, NULL, NULL, err, sizeof(err)));
    CHECK_STR(c.ais_client_secret, "");
    /* Events asked for but no count to put it in: no crash. */
    {
        static own_event_t ev[OWN_MAX];
        ev[0] = (own_event_t){ .kind = OWN_BIRTHDAY, .day = 5, .month = 11, .year = 1990, .show = OWN_ON_ALL };
        snprintf(ev[0].text, sizeof(ev[0].text), "Kari");
        char *with = app_config_to_json(&c, false, ev, 1);
        CHECK(with != NULL && strstr(with, "Kari") != NULL);
        CHECK(app_config_from_json(with, &c, ev, NULL, err, sizeof(err)));
        cJSON_free(with);
    }
    cJSON_free(json);

    /* Asked for, the backup has the WiFi and the BarentsWatch secret - but
     * still not the setup password or the calendar addresses - and they
     * are restored. */
    json = app_config_to_json(&a, true, NULL, -1);
    CHECK(json != NULL);
    CHECK(strstr(json, "\"home\"") != NULL);
    CHECK(strstr(json, "secret1") != NULL && strstr(json, "secret3") != NULL);
    CHECK(strstr(json, "secret2") == NULL && strstr(json, "secret4") == NULL && strstr(json, "secret5") == NULL);
    CHECK(app_config_from_json(json, &c, NULL, NULL, err, sizeof(err)));
    CHECK_STR(c.wifi_ssid, "home");
    CHECK_STR(c.wifi_pass, "secret1");
    CHECK_STR(c.ais_client_id, "me@example.com:client");
    CHECK_STR(c.ais_client_secret, "secret3");
    cJSON_free(json);

    /* A network without a password given is an open one. */
    CHECK(app_config_from_json("{\"format\":\"multidisplay-innstillinger\",\"version\":1,"
                               "\"wifi\":{\"ssid\":\"cafe\"}}", &c, NULL, NULL, err, sizeof(err)));
    CHECK_STR(c.wifi_ssid, "cafe");
    CHECK_STR(c.wifi_pass, "");

    /* Refused, and nothing changed. */
    static app_config_t before;
    before = c;
    CHECK(!app_config_from_json("{\"format\":\"other\"}", &c, NULL, NULL, err, sizeof(err)));
    CHECK(!app_config_from_json("not json", &c, NULL, NULL, err, sizeof(err)));
    CHECK(!app_config_from_json("{\"format\":\"multidisplay-innstillinger\",\"version\":99}", &c, NULL, NULL, err, sizeof(err)));
    CHECK(!app_config_from_json("{\"format\":\"multidisplay-innstillinger\",\"version\":1,\"theme\":1,"
                                "\"locations\":[{\"name\":\"X\",\"lat\":\"95\",\"lon\":\"10\"}]}",
                                &c, NULL, NULL, err, sizeof(err)));
    CHECK(strstr(err, "Sted 1") != NULL);
    CHECK(!app_config_from_json("{\"format\":\"multidisplay-innstillinger\",\"version\":1,\"locations\":[]}",
                                &c, NULL, NULL, err, sizeof(err)));
    CHECK(memcmp(&before, &c, sizeof(c)) == 0);

    /* Display names become host names. */
    char host[APP_CONFIG_DEVNAME_MAX];
    /* The usage guide, next to the manifest on the update site. */
    char guide[APP_CONFIG_OTA_URL_MAX + 8];
    app_config_guide_url("http://192.168.0.119:8070/manifest.json", guide, sizeof(guide));
    CHECK_STR(guide, "http://192.168.0.119:8070/bruk/");
    app_config_guide_url("https://oppdatering.example.no/manifest-test.json", guide, sizeof(guide));
    CHECK_STR(guide, "https://oppdatering.example.no/bruk/");
    app_config_guide_url("https://example.no/md/manifest.json?x=/y", guide, sizeof(guide));
    CHECK_STR(guide, "https://example.no/md/bruk/");
    app_config_guide_url("http://example.no", guide, sizeof(guide));
    CHECK_STR(guide, "http://example.no/bruk/");
    app_config_guide_url("http://example.no?a/b", guide, sizeof(guide));
    CHECK_STR(guide, "http://example.no/bruk/");
    app_config_guide_url("ftp://example.no/manifest.json", guide, sizeof(guide));
    CHECK_STR(guide, "");
    app_config_guide_url("http:///manifest.json", guide, sizeof(guide));
    CHECK_STR(guide, "");
    /* Error reports, likewise; the longest site address still fits. */
    app_config_report_url("https://example.no/md/manifest.json", guide, sizeof(guide));
    CHECK_STR(guide, "https://example.no/md/feil/");
    app_config_report_url("ftp://example.no/manifest.json", guide, sizeof(guide));
    CHECK_STR(guide, "");
    char longest[APP_CONFIG_OTA_URL_MAX];
    memset(longest, 'a', sizeof(longest) - 1);
    memcpy(longest, "https://", 8);
    longest[sizeof(longest) - 1] = '\0';
    app_config_report_url(longest, guide, sizeof(guide));
    CHECK(strlen(guide) == sizeof(longest) - 1 + strlen("/feil/"));
    /* Shared pictures, likewise. */
    app_config_share_url("http://192.168.0.119:8070/manifest.json", guide, sizeof(guide));
    CHECK_STR(guide, "http://192.168.0.119:8070/deling/");
    app_config_share_url("", guide, sizeof(guide));
    CHECK_STR(guide, "");
    /* Road traffic, likewise. */
    app_config_road_url("http://192.168.0.119:8070/manifest.json", guide, sizeof(guide));
    CHECK_STR(guide, "http://192.168.0.119:8070/veg/");
    app_config_road_url("https://oppdatering.example.no/manifest-test.json", guide, sizeof(guide));
    CHECK_STR(guide, "https://oppdatering.example.no/veg/");
    CHECK(app_config_road_cam_valid("") && app_config_road_cam_valid("0329003_1"));
    CHECK(!app_config_road_cam_valid("a&b") && !app_config_road_cam_valid("a\"b"));
    CHECK(app_config_road_routes_valid("") && app_config_road_routes_valid("100141"));
    CHECK(app_config_road_routes_valid("1,2,3,4") && !app_config_road_routes_valid("1,2,3,4,5"));
    CHECK(!app_config_road_routes_valid("1,") && !app_config_road_routes_valid(",1") &&
          !app_config_road_routes_valid("1,,2") && !app_config_road_routes_valid("1,a&b"));
    CHECK(!app_config_road_routes_valid("012345678901234567890123456789012")); /* one id too long */
    /* The radio logos, beside the guide. */
    char logo[96];
    app_config_radio_url("https://example.no/md/manifest.json", "p4.jpg", logo, sizeof(logo));
    CHECK_STR(logo, "https://example.no/md/bruk/radio/p4.jpg");
    app_config_radio_url("ftp://example.no/manifest.json", "p4.jpg", logo, sizeof(logo));
    CHECK_STR(logo, "");
    app_config_radio_url("https://example.no/manifest.json", "p4.jpg", logo, 36); /* just too short */
    CHECK_STR(logo, "");
    app_config_radio_url("https://example.no/manifest.json", "p4.jpg", logo, 37);
    CHECK_STR(logo, "https://example.no/bruk/radio/p4.jpg");
    /* A radio Sonos can pause: on the update site at home (http) only. */
    app_config_radio_stream_url("http://192.168.0.119:8070/manifest.json", "nrk_p1", logo, sizeof(logo));
    CHECK_STR(logo, "http://192.168.0.119:8070/radio/nrk_p1.mp3");
    app_config_radio_stream_url("https://example.no/manifest.json", "nrk_p1", logo, sizeof(logo));
    CHECK_STR(logo, "");
    app_config_radio_stream_url("http://h/manifest.json", "p4", logo, 21); /* just too short */
    CHECK_STR(logo, "");
    app_config_radio_stream_url("http://h/manifest.json", "p4", logo, 22);
    CHECK_STR(logo, "http://h/radio/p4.mp3");
    /* Spotify's return page: https only. */
    app_config_spotify_redirect("https://multidisplay.example.no/manifest.json", guide, sizeof(guide));
    CHECK_STR(guide, "https://multidisplay.example.no/spotify/");
    app_config_spotify_redirect("http://192.168.0.119:8070/manifest.json", guide, sizeof(guide));
    CHECK_STR(guide, "");
    CHECK(app_config_spotify_id_valid("0123456789abcdefABCDEF0123456789"));
    CHECK(app_config_spotify_id_valid(""));
    CHECK(!app_config_spotify_id_valid("0123456789abcdefABCDEF012345678"));
    CHECK(!app_config_spotify_id_valid("0123456789abcdefABCDEF012345678g"));
    /* The offset from a thermometer's reading: only a room's temperature. */
    int16_t off = 7;
    CHECK(app_config_temp_offset_from(215, 365, &off) && off == -150);
    CHECK(app_config_temp_offset_from(0, 100, &off) && off == -100);
    CHECK(app_config_temp_offset_from(400, 400, &off) && off == 0);
    CHECK(!app_config_temp_offset_from(-5, 365, &off) && off == 0);
    CHECK(!app_config_temp_offset_from(401, 365, &off));
    CHECK(!app_config_temp_offset_from(100, 601, &off) && off == 0); /* -50.1 */
    CHECK(app_config_temp_offset_from(100, 600, &off) && off == -500);
    app_config_guide_url("", guide, sizeof(guide));
    CHECK_STR(guide, "");
    char tiny[16];
    app_config_guide_url("http://example.no/manifest.json", tiny, sizeof(tiny));
    CHECK_STR(tiny, "");                            /* doesn't fit: none rather than cut */

    app_config_hostname("Kj\xC3\xB8kken", host, sizeof(host));
    CHECK_STR(host, "kjokken");
    app_config_hostname("  Stua 2. etg ", host, sizeof(host));
    CHECK_STR(host, "stua-2-etg");
    app_config_hostname("\xC3\x86rfugl_\xC3\x85sen!", host, sizeof(host));
    CHECK_STR(host, "aerfugl-aasen");
    app_config_hostname("--", host, sizeof(host));
    CHECK_STR(host, "");
    char small[6];
    app_config_hostname("abcd-efgh", small, sizeof(small));
    CHECK_STR(small, "abcd");                       /* no '-' left at the end */

    /* The name is saved, but stays out of a backup and isn't restored. */
    snprintf(c.device_name, sizeof(c.device_name), "kjokken");
    CHECK(app_config_save(&c) == ESP_OK);
    static app_config_t d;
    app_config_load(&d);
    CHECK_STR(d.device_name, "kjokken");
    char *j2 = app_config_to_json(&d, false, NULL, -1);
    CHECK(j2 != NULL && strstr(j2, "kjokken") == NULL);
    snprintf(d.device_name, sizeof(d.device_name), "stua");
    CHECK(app_config_from_json(j2, &d, NULL, NULL, err, sizeof(err)));
    CHECK_STR(d.device_name, "stua");
    cJSON_free(j2);
    snprintf(d.device_name, sizeof(d.device_name), "Bad Name!");
    app_config_sanitize(&d);
    CHECK_STR(d.device_name, "bad-name");

    /* Out-of-range values are brought back in range; routes chosen before
     * aren't kept by a backup without them (one from 1.45). */
    snprintf(c.road_routes[0], sizeof(c.road_routes[0]), "100141");
    CHECK(app_config_from_json("{\"format\":\"multidisplay-innstillinger\",\"version\":1,"
                               "\"fonts\":{\"title_px\":200},\"locations\":[{\"name\":\"X\",\"lat\":\"60\","
                               "\"lon\":\"10\",\"aircraft_km\":5000,\"show\":0}],\"satellite\":{\"zoom\":5}}", &c, NULL,
                               NULL, err, sizeof(err)));
    CHECK_INT(c.title_px, APP_CONFIG_TITLE_PX_DEFAULT);
    CHECK_STR(c.road_routes[0], "");
    CHECK_INT(c.radar_km[0], APP_CONFIG_RADAR_KM_DEFAULT);
    CHECK_INT(c.show[0], APP_SHOW_WEATHER);
    CHECK_INT(c.sat_zoom, APP_CONFIG_SAT_ZOOM_DEFAULT);
    CHECK_INT(c.location_count, 1);
    CHECK(c.ship_at[0].lat[0] == '\0');                            /* not in it: none */
    CHECK_INT(c.road_km[0], APP_CONFIG_ROAD_KM_DEFAULT);
    CHECK_STR(c.road_cam[0], "");

    /* A traffic radius out of range and a camera id that could break out of
     * an address: the default and the nearest. */
    CHECK(app_config_from_json("{\"format\":\"multidisplay-innstillinger\",\"version\":1,\"locations\":"
                               "[{\"name\":\"X\",\"lat\":\"60\",\"lon\":\"10\",\"traffic_km\":500,"
                               "\"traffic_camera\":\"x&y=1\",\"traffic_cameras_more\":\"1,2,3,4,5,6,7,8,9,10\",\"traffic_routes\":\"1,x&y\"}]}", &c, NULL, NULL,
                               err, sizeof(err)));
    CHECK_INT(c.road_km[0], APP_CONFIG_ROAD_KM_DEFAULT);
    CHECK_STR(c.road_cam[0], "");
    CHECK_STR(c.road_more[0], "");                                 /* one too many */
    CHECK_STR(c.road_routes[0], "");

    /* A ship centre with bad coordinates is dropped: ships around the location. */
    CHECK(app_config_from_json("{\"format\":\"multidisplay-innstillinger\",\"version\":1,\"locations\":"
                               "[{\"name\":\"X\",\"lat\":\"60\",\"lon\":\"10\",\"ship_centre\":"
                               "{\"name\":\"Y\",\"lat\":\"91\",\"lon\":\"10\"}}]}", &c, NULL, NULL, err, sizeof(err)));
    CHECK(app_config_ship_centre(&c, 0) == &c.locations[0]);
    CHECK_STR(c.ship_at[0].name, "");

    /* A departures blob of another size is not read: no departure boards. */
    static char odd_deps[APP_CONFIG_MAX_LOCATIONS][APP_CONFIG_DEPARTURES_MAX / 2];
    memset(odd_deps, 0, sizeof(odd_deps));
    snprintf(odd_deps[0], sizeof(odd_deps[0]), "6505");
    nvs_handle_t h;
    nvs_open("cfg", NVS_READWRITE, &h);
    nvs_set_blob(h, "deps", odd_deps, sizeof(odd_deps));
    app_config_load(&c);
    CHECK_STR(c.departures[0], "");

    /* Indoors never ticked or unticked: shown if calibrated, as it was by
     * default before it needed a calibration. */
    test_nvs_clear();
    nvs_open("cfg", NVS_READWRITE, &h);
    nvs_set_u16(h, "tempoff", (uint16_t)-142);
    app_config_load(&c);
    CHECK(c.clk_in && c.temp_offset_dc == -142);
    nvs_set_u8(h, "clkin", 0);
    app_config_load(&c);
    CHECK(!c.clk_in);
    test_nvs_clear();
    app_config_load(&c);
    CHECK(!c.clk_in);

    /* The rotation's periods: weekday mornings, and over midnight. */
    app_config_t r = { .rot_plan = { { 1, 1, 6 * 60, 9 * 60, 1u << STOP_ROAD },
                                     { 1, 1, 22 * 60, 60, 1u << STOP_CLOCK } } };
    CHECK_INT(app_config_rot_kinds(&r, 1, 6 * 60), 1 << STOP_ROAD);
    CHECK_INT(app_config_rot_kinds(&r, 1, 9 * 60), 0);
    CHECK_INT(app_config_rot_kinds(&r, 0, 7 * 60), 0); /* Sunday */
    CHECK_INT(app_config_rot_kinds(&r, 5, 23 * 60), 1 << STOP_CLOCK);
    CHECK_INT(app_config_rot_kinds(&r, 6, 30), 1 << STOP_CLOCK); /* Friday's */
    CHECK_INT(app_config_rot_kinds(&r, 1, 30), 0);               /* Sunday's */
    CHECK_INT(app_config_rot_kinds(&r, 6, 60), 0);
    r.rot_plan[0].on = 0;
    CHECK_INT(app_config_rot_kinds(&r, 1, 6 * 60), 0);

    /* Saved and loaded, and in the backup. */
    test_nvs_clear();
    app_config_load(&a);
    CHECK(!a.rot_plan[0].on && a.rot_plan[0].from == 6 * 60);
    a.rot_plan[1] = (app_rot_plan_t){ 1, 0, 1300, 1350, 1u << STOP_AURORA | 1 };
    CHECK(app_config_save(&a) == ESP_OK);
    app_config_load(&b);
    CHECK(memcmp(a.rot_plan, b.rot_plan, sizeof(a.rot_plan)) == 0);
    char jerr[96];
    char *js = app_config_to_json(&a, false, NULL, 0);
    memset(b.rot_plan, 0, sizeof(b.rot_plan));
    CHECK(app_config_from_json(js, &b, NULL, NULL, jerr, sizeof(jerr)));
    CHECK(memcmp(a.rot_plan, b.rot_plan, sizeof(a.rot_plan)) == 0);
    cJSON_free(js);

    /* The screen last on show, found again when the screens have changed. */
    snprintf(a.locations[0].lat, sizeof(a.locations[0].lat), "59.9");
    snprintf(a.locations[0].lon, sizeof(a.locations[0].lon), "10.7");
    a.locations[1] = a.locations[0];
    snprintf(a.locations[1].lat, sizeof(a.locations[1].lat), "60.4");
    const uint8_t kinds[] = { STOP_OVERVIEW, STOP_WEATHER, STOP_ROAD, STOP_WEATHER, STOP_ROAD, STOP_ROAD };
    const int8_t locs[] = { -1, 0, 0, 1, 1, 1 };
    const uint8_t cams[] = { 0, 0, 0, 0, 0, 1 };
    nvs_handle_t vh;
    test_nvs_clear();
    CHECK_INT(app_config_find_last_view(&a, kinds, locs, cams, 5), 0);
    CHECK(nvs_open("multidisplay", NVS_READWRITE, &vh) == ESP_OK);
    CHECK(nvs_set_u8(vh, "view", 3) == ESP_OK); /* a number: 1.47 */
    CHECK_INT(app_config_find_last_view(&a, kinds, locs, cams, 5), 3);
    CHECK_INT(app_config_find_last_view(&a, kinds, locs, cams, 3), 0);
    CHECK(app_config_save_last_view(STOP_ROAD, &a.locations[1], 0) == ESP_OK);
    CHECK_INT(app_config_find_last_view(&a, kinds, locs, cams, 5), 4);
    CHECK_INT(app_config_find_last_view(&a, kinds, locs, cams, 4), 2);     /* that place gone: the first road */
    CHECK_INT(app_config_find_last_view(&a, kinds, locs, cams, 2), 0);
    CHECK(app_config_save_last_view(STOP_ROAD, &a.locations[1], 1) == ESP_OK);
    CHECK_INT(app_config_find_last_view(&a, kinds, locs, cams, 6), 5);
    CHECK_INT(app_config_find_last_view(&a, kinds, locs, cams, 5), 2); /* that camera gone */
    CHECK(app_config_save_last_view(STOP_OVERVIEW, NULL, 0) == ESP_OK);
    CHECK_INT(app_config_find_last_view(&a, kinds, locs, cams, 5), 0);

    /* A location's cameras: the first (or the nearest), and those after. */
    char id[APP_CONFIG_ROAD_CAM_MAX];
    memset(a.road_cam, 0, sizeof(a.road_cam));
    memset(a.road_more, 0, sizeof(a.road_more));
    CHECK_INT(app_config_road_cams(&a, 1), 1);
    app_config_road_cam_id(&a, 1, 0, id);
    CHECK_STR(id, "");
    snprintf(a.road_more[1], sizeof(a.road_more[1]), "11_1,22_2,33_3");
    CHECK_INT(app_config_road_cams(&a, 1), 4);
    app_config_road_cam_id(&a, 1, 0, id);
    CHECK_STR(id, "");
    app_config_road_cam_id(&a, 1, 1, id);
    CHECK_STR(id, "11_1");
    app_config_road_cam_id(&a, 1, 3, id);
    CHECK_STR(id, "33_3");
    app_config_road_cam_id(&a, 1, 4, id);
    CHECK_STR(id, "");
    CHECK(app_config_road_more_valid("") && app_config_road_more_valid("1,2,3,4,5,6,7,8,9"));
    CHECK(!app_config_road_more_valid("1,2,3,4,5,6,7,8,9,10") && !app_config_road_more_valid("1,,2") &&
          !app_config_road_more_valid(",1") && !app_config_road_more_valid("1,x&y"));
    /* Nine ids as long as they may be just fit. */
    char longest_ids[APP_CONFIG_ROAD_MORE_MAX + 1];
    memset(longest_ids, 'a', sizeof(longest_ids));
    for (int k = 32; k < APP_CONFIG_ROAD_MORE_MAX - 1; k += 33) {
        longest_ids[k] = ',';
    }
    longest_ids[APP_CONFIG_ROAD_MORE_MAX - 1] = '\0';
    CHECK(app_config_road_more_valid(longest_ids));
    longest_ids[APP_CONFIG_ROAD_MORE_MAX - 1] = 'a';
    longest_ids[APP_CONFIG_ROAD_MORE_MAX] = '\0';
    CHECK(!app_config_road_more_valid(longest_ids));

    /* Saved only as far as they go, and gone again when removed. */
    size_t len = 0;
    test_nvs_clear();
    CHECK(app_config_save(&a) == ESP_OK);
    app_config_load(&b);
    CHECK(memcmp(a.road_more, b.road_more, sizeof(a.road_more)) == 0);
    CHECK(nvs_get_str(vh, "roadmorex", NULL, &len) == ESP_OK && len == strlen(";11_1,22_2,33_3") + 1);
    /* Every location's full. */
    b = a;
    longest_ids[APP_CONFIG_ROAD_MORE_MAX - 1] = '\0';
    for (int k = 0; k < APP_CONFIG_MAX_LOCATIONS; k++) {
        memcpy(b.road_more[k], longest_ids, sizeof(b.road_more[k]));
    }
    CHECK(app_config_save(&b) == ESP_OK);
    memset(b.road_more, 0, sizeof(b.road_more));
    app_config_load(&b);
    CHECK_STR(b.road_more[0], longest_ids);
    CHECK_STR(b.road_more[4], longest_ids);
    /* As 1.49 saved them; the next save moves them. */
    CHECK(app_config_save(&a) == ESP_OK);
    char was[2][99] = { "", "44_4,55_5" };
    CHECK(nvs_set_blob(vh, "roadmore", was, sizeof(was)) == ESP_OK);
    app_config_load(&b);
    CHECK_STR(b.road_more[0], "");
    CHECK_STR(b.road_more[1], "44_4,55_5");
    CHECK(app_config_save(&b) == ESP_OK);
    CHECK(nvs_get_blob(vh, "roadmore", NULL, &len) == ESP_ERR_NVS_NOT_FOUND);
    app_config_load(&b);
    CHECK_STR(b.road_more[1], "44_4,55_5");
    /* The first camera changed by firmware that doesn't know of the others. */
    char other[sizeof(a.road_cam)] = "";
    snprintf(other + APP_CONFIG_ROAD_CAM_MAX, APP_CONFIG_ROAD_CAM_MAX, "99_9");
    CHECK(nvs_set_blob(vh, "roadcams", other, sizeof(other)) == ESP_OK);
    app_config_load(&b);
    CHECK_STR(b.road_cam[1], "99_9");
    CHECK_INT(app_config_road_cams(&b, 1), 1);
    a.road_more[1][0] = '\0';
    CHECK(app_config_save(&a) == ESP_OK);
    CHECK(nvs_get_str(vh, "roadmorex", NULL, &len) == ESP_ERR_NVS_NOT_FOUND);
    app_config_load(&b);
    CHECK_INT(app_config_road_cams(&b, 1), 1);
}
