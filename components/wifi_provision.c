#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "wifi_provision.h"
#include "sd_card.h"

#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "esp_image_format.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "mbedtls/base64.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/sha256.h"
#include "esp_random.h"
#include "nvs.h"
#include "ota_writer.h"
#include "own_events.h"
#include "form_util.h"
#include "astro.h"
#include "chip_temp.h"
#include "sonos_client.h"
#include "spotify_client.h"
#include "web_auth.h"
#include "cJSON.h"
#include "mdns.h"
#include "restart.h"

static const char *TAG = "wifi_provision";

#define BOOT_BUTTON_GPIO        GPIO_NUM_0
#define STA_CONNECT_TIMEOUT_MS  45000
#define PORTAL_AP_IP            "192.168.4.1"
#define PORTAL_MAX_SCAN         20

#define BIT_CONNECTED  BIT0
#define BIT_GAVE_UP    BIT1

/* Reconnect after a drop: first after RECONNECT_FIRST_MS, doubling up to
 * RECONNECT_MAX_MS (see wifi_event_handler). */
#define RECONNECT_FIRST_MS      300
#define RECONNECT_MAX_MS        10000

static EventGroupHandle_t s_events;
static esp_timer_handle_t s_reconnect_timer;
static int s_retries;
static bool s_stop_reconnect;
static httpd_handle_t s_httpd;
static wifi_provision_status_fn s_status;
static char s_ap_ssid[24];
static char s_sta_ip[16]; /* "" until the first IP_EVENT_STA_GOT_IP */
static volatile bool s_sta_up; /* has an IP right now */
/* The setup page's password ("" = none), and whether BOOT was held at
 * power-on, which opens the page without it - the way back in when the
 * password is forgotten. Set by wifi_provision_connect. */
static char s_web_pass[APP_CONFIG_PASS_MAX];
static char s_guide_url[APP_CONFIG_OTA_URL_MAX + 8]; /* the usage guide on the update site, or "" */
static char s_report_url[APP_CONFIG_OTA_URL_MAX + 8]; /* where error reports go, or "" */
static char s_hostname[APP_CONFIG_DEVNAME_MAX] = APP_CONFIG_DEVNAME_DEFAULT; /* <name>.local */
static esp_netif_t *s_sta_netif;
static bool s_auth_bypass;
/* The navigation page is at / (else the setup page is): on the home
 * network when ticked, never in the setup portal. */
static bool s_nav;
/* In the setup portal: then any Host is answered (captive-portal probes
 * ask for other sites' addresses). */
static bool s_portal;

static void status(const char *msg)
{
    if (s_status) {
        s_status(msg);
    }
}

/* --------------------------------------------------------------------------
 * Small text helpers
 * ------------------------------------------------------------------------ */

/* Append `src` to `dst` (bounded by dst_end), HTML-escaping " & < > '. */
static char *html_escape_append(char *dst, char *dst_end, const char *src)
{
    for (; *src && dst < dst_end - 6; src++) {
        switch (*src) {
        case '"': dst += sprintf(dst, "&quot;"); break;
        case '&': dst += sprintf(dst, "&amp;"); break;
        case '<': dst += sprintf(dst, "&lt;"); break;
        case '>': dst += sprintf(dst, "&gt;"); break;
        case '\'': dst += sprintf(dst, "&#39;"); break;
        default:  *dst++ = *src; break;
        }
    }
    *dst = '\0';
    return dst;
}

/* --------------------------------------------------------------------------
 * Config web page
 * ------------------------------------------------------------------------ */

/* The page's look and behaviour are files of their own (setup_page.css and
 * setup_page.js, embedded and served as /setup.css and /setup.js). */
static char *build_pictures(char *p, char *end, const app_config_t *cfg);

static const char PAGE_HEAD[] =
    "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<html lang=no><link rel=stylesheet href=/setup.css>";

static const char PAGE_LOC_INTRO[] =
    "<h2>Steder</h2><small>Skjermen viser ett sted om gangen; trykk p\xC3\xA5 h\xC3\xB8yre halvdel for neste, venst"
    "re for forrige. \xE2\x96\xB2/\xE2\x96\xBC flytter et sted. S\xC3\xB8kene etter steder og holdeplasser trenger "
    "internett, s\xC3\xA5 de virker ikke p\xC3\xA5 skjermens eget oppsettnett.</small>";

/* Maintenance (upload, backup, health), the save bar and the end of the form. */
static const char PAGE_MAINT[] =
    "<fieldset><legend>Last opp programvare</legend><small>build/multi_display.bin fra prosjektet, signert med pros"
    "jektets n\xC3\xB8kkel. Skjermen starter p\xC3\xA5 nytt med den nye programvaren, og g\xC3\xA5r tilbake til den"
    " forrige om den nye ikke starter som den skal. Eldre versjoner godtas ogs\xC3\xA5.</small><input type=file id="
    "fw accept=.bin style='margin-top:.6rem'><button type=button id=fwb class=lt2>Last opp og start p\xC3\xA5 nytt<"
    "/button><small id=fws></small></fieldset><fieldset><legend>Sikkerhetskopi</legend><small>Alle innstillingene u"
    "nntatt navn, passordet for oppsettsiden og kalenderadressene, som en fil, med bursdager og hendelser. WiFi-nett, WiFi-passord og BarentsWa"
    "tch-hemmeligheten blir bare med om du krysser av for det - pass da godt p\xC3\xA5 filen. Gjenoppretting beho"
    "lder det som ikke er i filen, og starter skjermen p\xC3\xA5 nytt.</small><div class=chk><label><input type=c"
    "heckbox id=cfgsec>Ta med WiFi og BarentsWatch-hemmelighet</label></div><p><a href=/config.json id=cfgdl downl"
    "oad>Last ned innstillingene</a></p><input type=file id=cfgf accept=.json><button type=button id=cfgb class=lt2>Gjenopprett</button><small id=cfgs></sm"
    "all></fieldset><fieldset><legend>Driftsstatus</legend><div id=diag><small>Henter...</small></div><p><small><a "
    "href=/log target=_blank>Logg</a> &middot; <a href=/screen.png target=_blank>Skjermbilde</a><span id=cdl hidden"
    "> &middot; <a href=/coredump>Krasjdump</a> &middot; <a href=# id=cde>slett den</a></span></small></p></fieldse"
    "t></details><div class=bar><span id=dirty></span><button type=submit>Lagre og start p\xC3\xA5 nytt</button></d"
    "iv></form>";

static const char PAGE_SCRIPTS[] = "<script src=/setup.js></script><script src=/dep.js></script>";

/* The screens a location can show, in their order: the "show" and "in the
 * rotation" checkbox names (with the location's index after them), the
 * label, the APP_SHOW_* bit, and a short name for the location's summary
 * line (setup_page.js). */
static const struct {
    const char *vis, *rot, *label;
    uint16_t bit;
    const char *brief;
} SCREENS[] = {
    { "wx", "aw", "V&aelig;r neste to dager", APP_SHOW_WEATHER, "v&aelig;r" },
    { "uk", "au", "V&aelig;r neste 7 dager", APP_SHOW_WEEK, "uke" },
    { "ac", "aa", "Fly", APP_SHOW_RADAR, "fly" },
    { "sh", "as", "Skip", APP_SHOW_SHIPS, "skip" },
    { "rn", "ar", "Nedb&oslash;r", APP_SHOW_RAIN, "nedb&oslash;r" },
    { "dp", "ad", "Avganger", APP_SHOW_DEPARTURES, "avganger" },
    { "lq", "al", "Luft", APP_SHOW_AIR, "luft" },
    { "td", "at", "Tidevann", APP_SHOW_TIDE, "tidevann" },
    { "sat", "asat", "Satellittbilde", APP_SHOW_SAT, "satellitt" },
    { "rd", "ard", "Trafikk", APP_SHOW_ROAD, "trafikk" },
    { "nl", "anl", "Nordlys", APP_SHOW_AURORA, "nordlys" },
};

/* A screen's own settings, right under its checkboxes; shown only while
 * the screen is ticked (data-need, see PAGE_SCRIPTS). */
static char *build_screen_settings(char *p, char *end, const app_config_t *cfg, int i, uint16_t bit)
{
    const bool filled = (i < cfg->location_count);
    switch (bit) {
    case APP_SHOW_RADAR:
        p = buf_append(p, end, "<div data-need=ac><label>Radius (km)</label>"
                      "<input name=radarkm%d type=number inputmode=numeric min=%d max=%d value=%d></div>",
                      i, APP_CONFIG_RADAR_KM_MIN, APP_CONFIG_RADAR_KM_MAX,
                      filled ? cfg->radar_km[i] : APP_CONFIG_RADAR_KM_DEFAULT);
        break;
    case APP_SHOW_RAIN:
        p = buf_append(p, end, "<div data-need=rn><label>Radius (km)</label>"
                      "<input name=rainkm%d type=number inputmode=numeric min=%d max=%d value=%d></div>",
                      i, APP_CONFIG_RAIN_KM_MIN, APP_CONFIG_RAIN_KM_MAX,
                      filled ? cfg->rain_km[i] : APP_CONFIG_RAIN_KM_DEFAULT);
        break;
    case APP_SHOW_SHIPS:
        p = buf_append(p, end,
                      "<div data-need=sh><div class=row><div><label>Radius (km)</label>"
                      "<input name=shipkm%d type=number inputmode=numeric min=%d max=%d value=%d></div>"
                      "<div><label>Korteste skip (m)</label>"
                      "<input name=shipminlen%d type=number inputmode=numeric min=0 max=%d value=%d></div></div>"
                      "<div class=row><div><label>Indre sone (km)</label>"
                      "<input name=shipnearkm%d type=number inputmode=numeric min=0 max=%d value=%d></div>"
                      "<div><label>Korteste innenfor (m)</label>"
                      "<input name=shipnearlen%d type=number inputmode=numeric min=0 max=%d value=%d></div></div>"
                      "<small>Kortere skip, og skip som ikke oppgir lengde, vises ikke (0 viser alle). "
                      "Innenfor den indre sonen (0 = ingen) gjelder en egen korteste lengde.</small>",
                      i, APP_CONFIG_SHIP_KM_MIN, APP_CONFIG_SHIP_KM_MAX,
                      filled ? cfg->ship_km[i] : APP_CONFIG_SHIP_KM_DEFAULT,
                      i, APP_CONFIG_SHIP_MIN_LEN_MAX, filled ? cfg->ship_min_len_m[i] : 0,
                      i, APP_CONFIG_SHIP_NEAR_KM_MAX, filled ? cfg->ship_near_km[i] : 0,
                      i, APP_CONFIG_SHIP_MIN_LEN_MAX, filled ? cfg->ship_near_min_len_m[i] : 0);
        /* Optionally centred somewhere else than the location (ship_at). */
        p = buf_append(p, end, "<label>Midtpunkt for skip (valgfritt)</label><input class=spq type=search "
                      "autocomplete=off placeholder='S&oslash;k etter sted, f.eks. Bygd&oslash;y'><div class=hits></div>"
                      "<label>Navn</label><input name=shipname%d value=\"", i);
        if (filled) {
            p = html_escape_append(p, end, cfg->ship_at[i].name);
        }
        p = buf_append(p, end, "\"><div class=row><div><label>Breddegrad</label>"
                      "<input name=shiplat%d inputmode=decimal value=\"", i);
        if (filled) {
            p = html_escape_append(p, end, cfg->ship_at[i].lat);
        }
        p = buf_append(p, end, "\"></div><div><label>Lengdegrad</label>"
                      "<input name=shiplon%d inputmode=decimal value=\"", i);
        if (filled) {
            p = html_escape_append(p, end, cfg->ship_at[i].lon);
        }
        p = buf_append(p, end, "\"></div></div><small>Tomt = rundt selve stedet. Velg f.eks. et sted ute p&aring; "
                      "sj&oslash;en hvis skjermen viser mye land.</small></div>");
        break;
    case APP_SHOW_ROAD: {
        /* The cameras: choices among the nearest, listed by the page's
         * script from the update site's veg/ service (data-veg); kept in
         * the hidden roadcam field, by commas (the first empty for the
         * nearest), which moves with the location. */
        char veg[APP_CONFIG_OTA_URL_MAX + 8];
        app_config_road_url(cfg->ota_url, veg, sizeof(veg));
        p = buf_append(p, end, "<div data-need=rd><label>Radius for trafikkmeldinger (km)</label>"
                      "<input name=roadkm%d type=number inputmode=numeric min=%d max=%d value=%d data-def=%d>"
                      "<label>Kamera</label><input name=roadcam%d type=hidden value=\"",
                      i, APP_CONFIG_ROAD_KM_MIN, APP_CONFIG_ROAD_KM_MAX,
                      filled ? cfg->road_km[i] : APP_CONFIG_ROAD_KM_DEFAULT, APP_CONFIG_ROAD_KM_DEFAULT, i);
        if (filled) {
            p = html_escape_append(p, end, cfg->road_cam[i]);
            if (cfg->road_more[i][0] != '\0') {
                p = buf_append(p, end, ",");
                p = html_escape_append(p, end, cfg->road_more[i]);
            }
        }
        p = buf_append(p, end, "\"><div class=rcs data-cams=%d data-veg=\"", APP_CONFIG_ROAD_CAMS);
        p = html_escape_append(p, end, veg);
        p = buf_append(p, end, "\"></div>"
                      "<small>Hvert kamera f&aring;r sin egen trafikkskjerm. "
                      "Bilde fra et av Statens vegvesens vegkameraer, v&aelig;ret m&aring;lt ved vegen "
                      "n&aelig;rmest kameraet, og trafikkmeldingene innenfor radiusen. Hentes gjennom "
                      "oppdateringssiden, som m&aring; ha brukernavn og passord til Vegvesenets DATEX-data.</small>"
                      "<label>Reisetider</label><input name=roadrts%d type=hidden value=\"", i);
        if (filled) {
            p = html_escape_append(p, end, cfg->road_routes[i]);
        }
        p = buf_append(p, end, "\"><div class=rrs data-veg=\"");
        p = html_escape_append(p, end, veg);
        p = buf_append(p, end, "\"></div><small>Velg opptil %d ruter (begge veier av en rute teller som to). "
                      "Ingen valgt: de n&aelig;rmeste.</small></div>", APP_CONFIG_ROAD_ROUTES_N);
        break;
    }
    case APP_SHOW_DEPARTURES:
        p = buf_append(p, end, "<div data-need=dp><input name=dep%d type=hidden data-max=%d value=\"",
                      i, APP_CONFIG_DEPARTURES_MAX - 1);
        if (filled) {
            p = html_escape_append(p, end, cfg->departures[i]);
        }
        p = buf_append(p, end, "\"></div>");
        break;
    default:
        break;
    }
    return p;
}

/* One location's block: collapsed, hidden when not in use (the page's "+ Legg
 * til sted" shows it). Each screen's settings follow its checkboxes. */
static char *build_location(char *p, char *end, const app_config_t *cfg, int i)
{
    const bool filled = (i < cfg->location_count);
    p = buf_append(p, end,
                  "<details class=loc%s><summary><span class=lt>Sted %d</span>"
                  "<button type=button class=mv data-d=-1 aria-label='Flytt opp'>&#9650;</button>"
                  "<button type=button class=mv data-d=1 aria-label='Flytt ned'>&#9660;</button>"
                  "</summary><fieldset data-loc=%d>"
                  "<label>Finn sted</label><input class=plq type=search autocomplete=off "
                  "placeholder='S&oslash;k etter sted, f.eks. Nittedal'><div class=hits></div>"
                  "<label>Navn</label><input name=name%d value=\"",
                  filled ? "" : " hidden", i + 1, i, i);
    if (filled) {
        p = html_escape_append(p, end, cfg->locations[i].name);
    }
    p = buf_append(p, end, "\"><div class=row><div><label>Breddegrad</label>"
                  "<input name=lat%d inputmode=decimal value=\"", i);
    if (filled) {
        p = html_escape_append(p, end, cfg->locations[i].lat);
    }
    p = buf_append(p, end, "\"></div><div><label>Lengdegrad</label>"
                  "<input name=lon%d inputmode=decimal value=\"", i);
    if (filled) {
        p = html_escape_append(p, end, cfg->locations[i].lon);
    }
    p = buf_append(p, end, "\"></div></div><label>Skjermer</label><div class=scr>");

    const int show = filled ? cfg->show[i] : APP_SHOW_WEATHER;
    const int auto_show = filled ? cfg->auto_show[i] : 0;
    for (size_t k = 0; k < sizeof(SCREENS) / sizeof(SCREENS[0]); k++) {
        p = buf_append(p, end,
                      "<div class=sg><div class=sr><label><input type=checkbox class=vis name=%s%d value=1%s data-s=\"%s\">%s</label>"
                      "<label class=rot><input type=checkbox name=%s%d value=1%s>i automatisk bytte</label></div>",
                      SCREENS[k].vis, i, (show & SCREENS[k].bit) ? " checked" : "",
                      SCREENS[k].brief, SCREENS[k].label,
                      SCREENS[k].rot, i, (auto_show & SCREENS[k].bit) ? " checked" : "");
        p = build_screen_settings(p, end, cfg, i, SCREENS[k].bit);
        p = buf_append(p, end, "</div>");
    }
    p = buf_append(p, end, "</div><button type=button class='rm lt2'>Fjern stedet</button>"
                  "</fieldset></details>");
    return p;
}

/* The calendar screen: one for the display. The addresses are secrets, so
 * never sent back: a blank field keeps the saved one (see save_form_into). */
/* Tenths of a degree as the setup page writes them: "-1,8". */
static void tenths_text(char *dst, size_t len, int dc)
{
    snprintf(dst, len, "%s%d,%d", dc < 0 ? "-" : "", abs(dc) / 10, abs(dc) % 10);
}

/* The clock screen, and the calibration of its temperature: the chip's
 * sensor reads well above the room, so an offset is added - typed in, or
 * worked out on saving from what a thermometer shows (tempref). */
static char *build_clock(char *p, char *end, const app_config_t *cfg)
{
    char off[16], now[192] = "Ingen m&aring;ling enn&aring;.", chip[24] = " data-chip=''";
    tenths_text(off, sizeof(off), cfg->temp_offset_dc);
    float raw;
    if (chip_temp_raw(&raw)) {
        snprintf(chip, sizeof(chip), " data-chip=%d", (int)lroundf(raw * 10.0f)); /* for the page's check; '' = none yet */
        char r[16], shown[16];
        tenths_text(r, sizeof(r), (int)lroundf(raw * 10.0f));
        tenths_text(shown, sizeof(shown), (int)lroundf(raw * 10.0f) + cfg->temp_offset_dc);
        snprintf(now, sizeof(now), "Brikken m&aring;ler n&aring; %s&nbsp;&deg;C, som blir %s&nbsp;&deg;C med justeringen "
                 "(klokken viser hele grader).", r,
                 shown);
    }
    p = buf_append(p, end,
                   "<details class=sec><summary>Klokke</summary>"
                   "<div class=chk><label><input type=checkbox name=clkshow value=1%s>"
                   "Vis klokken</label><label><input type=checkbox name=clkrot value=1%s>"
                   "i automatisk bytte</label></div>"
                   "<small>Klokkeslett, dato og temperaturen inne og ute, som en egen skjerm etter "
                   "m&aring;nedskalenderen.</small>"
                   "<div class=chk><label><input type=checkbox name=clkin value=1%s%s>"
                   "Vis temperaturen inne</label></div>"
                   "<small>M&aring;les i selve brikken og kan bomme mye, selv med justeringen nedenfor.</small>"
                   "<label>Temperatur ute for</label><select name=clkout id=clkout>"
                   "<option value=''%s>Ingen</option>",
                   cfg->clk_show ? " checked" : "", cfg->clk_rotate ? " checked" : "",
                   cfg->clk_in ? " checked" : "", cfg->clk_in && cfg->temp_offset_dc ? " data-was=1" : "", cfg->clk_out == 0 ? " selected" : "");
    /* The locations by their place in the form; the page's script keeps the
     * list in step as locations are renamed, moved, added or removed. */
    for (int i = 0; i < cfg->location_count; i++) {
        p = buf_append(p, end, "<option value=%d%s>", i, cfg->clk_out == i + 1 ? " selected" : "");
        p = html_escape_append(p, end, cfg->locations[i].name);
        p = buf_append(p, end, "</option>");
    }
    return buf_append(p, end,
                      "</select><small>Temperaturen n&aring; fra Meteorologisk institutt, hentet hvert "
                      "tiende minutt.</small>"
                      "<label>Riktig temperatur n&aring; (&deg;C)</label>"
                      "<input name=tempref inputmode=decimal placeholder='f.eks. 21,5'%s>"
                      "<small>%s Temperaturen kommer fra en sensor i selve brikken, som er varmere enn "
                      "rommet. Skriv inn hva et termometer ved skjermen viser n&aring;, s&aring; regnes "
                      "justeringen ut n&aring;r du lagrer. La skjermen st&aring; p&aring; en halvtime "
                      "f&oslash;rst, s&aring; brikken har f&aring;tt sin vanlige temperatur.</small>"
                      "<label>Justering (&deg;C)</label><input name=tempoff inputmode=decimal value='%s'>"
                      "<small>Legges til brikkens temperatur. Brukes n&aring;r feltet over er tomt. "
                      "Justeringen gjelder denne skjermen og er ikke med i sikkerhetskopier.</small>"
                      "</details>",
                      chip, now, off);
}

/* The Spotify screen, and the login for it (spotify_client.h). */
static char *build_spotify(char *p, char *end, const app_config_t *cfg)
{
    char redirect[160], redirect_html[400];
    app_config_spotify_redirect(cfg->ota_url, redirect, sizeof(redirect));
    /* Escaped like every other address on the page: it comes from the
     * update address, which a restored backup can set. */
    html_escape_append(redirect_html, redirect_html + sizeof(redirect_html),
                       redirect[0] ? redirect : "https://.../spotify/");
    p = buf_append(p, end,
                   "<details class=sec id=spotify><summary>Spotify</summary>"
                   "<div class=chk><label><input type=checkbox name=spshow value=1%s>"
                   "Vis Spotify</label><label><input type=checkbox name=sprot value=1%s>"
                   "i automatisk bytte</label></div>"
                   "<div class=chk><label><input type=checkbox name=spstart value=1%s>"
                   "Automatisk bytte kan starte herfra</label><label><input type=checkbox name=spdark "
                   "value=1%s>Alltid m&oslash;rkt</label></div>"
                   "<small>Uten haken ved <i>Automatisk bytte kan starte herfra</i> blir Spotify st&aring;ende "
                   "til noen trykker. Med <i>Alltid m&oslash;rkt</i> er dette skjermbildet m&oslash;rkt "
                   "ogs&aring; med lyst tema.</small>"
                   "<small>Hva som spilles p&aring; Spotify-kontoen til denne skjermen, med knapper for "
                   "forrige, spill/pause, neste og volum, og for &aring; starte avspillingen p&aring; en av "
                   "kontoens enheter. Skjermen spiller ikke selv, men styrer Spotify p&aring; telefonen, en "
                   "h&oslash;yttaler eller PC-en. &Aring; styre krever Spotify Premium.</small>"
                   "<label>Klient-ID</label><input name=spid maxlength=32 autocomplete=off spellcheck=false "
                   "value='%s'>"
                   "<small>Fra en app du lager p&aring; <a href='https://developer.spotify.com/dashboard' "
                   "target=_blank rel=noopener>developer.spotify.com/dashboard</a> (eieren m&aring; ha "
                   "Premium): kryss av for <i>Web API</i>, og legg inn <code>%s</code> som "
                   "<i>Redirect URI</i>. Under <i>User Management</i> legger du inn navnet og "
                   "e-postadressen til hver Spotify-konto som skal brukes, inntil fem. Samme app og "
                   "klient-ID kan brukes p&aring; alle skjermene.</small>",
                   cfg->sp_show ? " checked" : "", cfg->sp_rotate ? " checked" : "",
                   cfg->sp_start ? " checked" : "", cfg->sp_dark ? " checked" : "", cfg->sp_client_id,
                   redirect_html);
    char user[64];
    const spotify_login_t st = spotify_login_state(user, sizeof(user));
    if (redirect[0] == '\0') {
        p = buf_append(p, end, "<p>Innloggingen hos Spotify krever at oppdateringsadressen (under "
                               "<i>Vedlikehold</i>) begynner med https://.</p>");
    } else if (cfg->sp_client_id[0] == '\0') {
        p = buf_append(p, end, "<p>Lagre klient-ID-en, s&aring; kan du koble skjermen til Spotify her.</p>");
    } else if (st == SPOTIFY_CONNECTED) {
        p = buf_append(p, end, "<p>Koblet til Spotify som <b>");
        p = html_escape_append(p, end, user[0] ? user : "?");
        p = buf_append(p, end, "</b>. <a href='/spotify/login'>Logg inn med en annen konto</a></p>"
                               "<button type=submit class=lt2 formaction='/spotify/koble-fra' formmethod=post "
                               "formnovalidate>Koble fra Spotify</button>");
    } else if (st == SPOTIFY_CONNECTING) {
        p = buf_append(p, end, "<p>Kobler til Spotify... Last siden p&aring; nytt om litt.</p>");
    } else {
        p = buf_append(p, end,
                       "<p><a href='/spotify/login'><b>Koble til Spotify</b></a>%s</p>"
                       "<small>Logg inn med Spotify-kontoen denne skjermen skal styre. Innloggingen gjelder bare "
                       "denne skjermen og er ikke med i sikkerhetskopier.</small>",
                       st == SPOTIFY_LOGIN_FAILED ? " &ndash; forrige fors&oslash;k mislyktes." : "");
    }
    return buf_append(p, end, "</details>");
}

/* The Sonos screen (main/sonos.c), and the room it shows first: one of
 * those found when the screen last looked, or any name. */
static char *build_sonos(char *p, char *end, const app_config_t *cfg)
{
    p = buf_append(p, end,
                   "<details class=sec id=sonos><summary>Sonos</summary>"
                   "<div class=chk><label><input type=checkbox name=soshow value=1%s>"
                   "Vis Sonos</label><label><input type=checkbox name=sorot value=1%s>"
                   "i automatisk bytte</label></div>"
                   "<div class=chk><label><input type=checkbox name=sostart value=1%s>"
                   "Automatisk bytte kan starte herfra</label><label><input type=checkbox name=sodark "
                   "value=1%s>Alltid m&oslash;rkt</label></div>"
                   "<small>Hva som spilles p&aring; Sonos-h&oslash;yttalerne i huset, rom for rom, med knapper "
                   "for forrige, spill/pause, neste og volum. <i>Velg musikk</i> viser favorittene fra "
                   "Sonos-appen og det Spotify-kontoen til skjermen har spilt nylig, og starter det du trykker "
                   "p&aring; i rommet. H&oslash;yttalerne m&aring; v&aelig;re p&aring; samme nettverk som "
                   "skjermen; ingen innlogging trengs.</small>"
                   "<small><i>Nylig spilt</i> krever at skjermen er koblet til Spotify (over), og at Spotify er "
                   "lagt til i Sonos-appen. Favoritter fra Sonos Radio kan bare "
                   "startes fra Sonos-appen og vises ikke.</small>"
                   "<label>Rom som vises f&oslash;rst</label><input name=soroom list=sorooms maxlength=47 "
                   "autocomplete=off value='",
                   cfg->so_show ? " checked" : "", cfg->so_rotate ? " checked" : "",
                   cfg->so_start ? " checked" : "", cfg->so_dark ? " checked" : "");
    p = html_escape_append(p, end, cfg->so_room);
    p = buf_append(p, end, "'><datalist id=sorooms>");
    char rooms[SONOS_ROOMS_MAX][48];
    const int n = sonos_known_rooms(rooms, SONOS_ROOMS_MAX);
    for (int i = 0; i < n; i++) {
        p = buf_append(p, end, "<option value='");
        p = html_escape_append(p, end, rooms[i]);
        p = buf_append(p, end, "'>");
    }
    p = buf_append(p, end,
                   "</datalist><small>Tomt: det f&oslash;rste rommet som spiller. Rommene foresl&aring;s "
                   "n&aring;r Sonos-skjermen har vist seg &eacute;n gang.</small>"
                   "<label>Radiokanaler i <i>Velg musikk</i> (<span id=sorn></span> av %d valgt)</label>"
                   "<input type=hidden name=sorads value=1><div data-max=%d data-count=sorn>",
                   APP_CONFIG_SONOS_RADIOS_SHOWN, APP_CONFIG_SONOS_RADIOS_SHOWN);
    int count = 0;
    const sonos_radio_t *radios = sonos_radios(&count);
    for (int nrk = 1; nrk >= 0; nrk--) {
        p = buf_append(p, end, "<small>%s</small><div class=chk>", nrk ? "NRK" : "Andre");
        for (int i = 0; i < count; i++) {
            if (radios[i].nrk != (nrk == 1)) {
                continue;
            }
            p = buf_append(p, end, "<label><input type=checkbox name=sr_%s value=1%s>", radios[i].key,
                           sonos_radio_chosen(cfg->so_radios, radios[i].key) ? " checked" : "");
            p = html_escape_append(p, end, radios[i].name);
            p = buf_append(p, end, "</label>");
        }
        p = buf_append(p, end, "</div>");
    }
    return buf_append(p, end,
                      "</div><small>Kanalene som vises under <i>Radio</i> i <i>Velg musikk</i>, med logoen "
                      "sin, i den rekkef&oslash;lgen de st&aring;r her. Opptil %d f&aring;r plass.</small>"
                      "</details>",
                      APP_CONFIG_SONOS_RADIOS_SHOWN);
}

static char *build_calendar(char *p, char *end, const app_config_t *cfg)
{
    static const char *const COLOUR[APP_CONFIG_CAL_FEEDS] = { "#2e86de", "#e67e22", "#27ae60" };
    p = buf_append(p, end,
                  "<details class=sec><summary>Kalender</summary>"
                  "<div class=chk><label><input type=checkbox name=calshow value=1%s>"
                  "Vis kalenderen</label><label><input type=checkbox name=calrot value=1%s>"
                  "i automatisk bytte</label></div>"
                  "<small>De neste to ukene fra opptil tre kalendere, hver i sin farge, som en egen "
                  "skjerm etter oversikten. Bruk kalenderens hemmelige iCal-adresse: i Google Kalender "
                  "under innstillingene for kalenderen, <i>Hemmelig adresse i iCal-format</i>; i Outlook "
                  "under <i>Delte kalendere</i>, <i>Publiser en kalender</i> (ICS-lenken).</small>",
                  cfg->cal_show ? " checked" : "", cfg->cal_rotate ? " checked" : "");
    for (int i = 0; i < APP_CONFIG_CAL_FEEDS; i++) {
        const bool set = cfg->cal_url[i][0] != '\0';
        p = buf_append(p, end,
                      "<label><span style='display:inline-block;width:.7em;height:.7em;border-radius:50%%;"
                      "background:%s;margin-right:.4em'></span>Kalender %d</label>"
                      "<input name=calurl%d autocomplete=off inputmode=url maxlength=%d placeholder=\"%s\">",
                      COLOUR[i], i + 1, i, APP_CONFIG_CAL_URL_MAX - 1,
                      set ? "Lagret - la st&aring; tomt for &aring; beholde" : "https://...ics");
        if (set) {
            p = buf_append(p, end, "<div class=chk><label><input type=checkbox name=caloff%d value=1>"
                                      "Fjern kalenderen</label></div>", i);
        }
    }
    p = buf_append(p, end, "</details>");
    return p;
}

/* Build the full page into a heap buffer (caller frees). The locations come
 * first; everything else is in collapsed sections. */
/* The screens one for the display, as SCREENS has a location's: which are
 * shown, for the rotation's periods. */
static bool kind_shown(const app_config_t *c, int kind)
{
    switch (kind) {
    case STOP_OVERVIEW:   return c->ov_show;
    case STOP_CALENDAR:   return c->cal_show;
    case STOP_MONTH:      return c->mon_show;
    case STOP_CLOCK:      return c->clk_show;
    case STOP_SPOTIFY:    return c->sp_show;
    case STOP_SONOS:      return c->so_show;
    case STOP_SAT_EUROPE: return c->sat_show;
    case STOP_ISS:        return c->iss_show;
    case STOP_PICTURES:   return c->pic_show;
    case STOP_ALARM:      return c->al_show;
    default:              break;
    }
    static const uint16_t BIT[STOP_KINDS] = {
        [STOP_WEATHER] = APP_SHOW_WEATHER, [STOP_WEEK] = APP_SHOW_WEEK, [STOP_RADAR] = APP_SHOW_RADAR,
        [STOP_SHIPS] = APP_SHOW_SHIPS, [STOP_RAIN] = APP_SHOW_RAIN, [STOP_DEPARTURES] = APP_SHOW_DEPARTURES,
        [STOP_AIR] = APP_SHOW_AIR, [STOP_TIDE] = APP_SHOW_TIDE, [STOP_SAT] = APP_SHOW_SAT,
        [STOP_ROAD] = APP_SHOW_ROAD, [STOP_AURORA] = APP_SHOW_AURORA,
    };
    for (int i = 0; i < c->location_count; i++) {
        if (c->show[i] & BIT[kind]) {
            return true;
        }
    }
    return false;
}

/* The rotation's periods (app_rot_plan_t): the times, the days and the
 * kinds of screen, those shown now or ticked before. */
static char *build_plans(char *p, char *end, const app_config_t *cfg)
{
    static const struct {
        uint8_t kind;
        const char *label;
    } KIND[] = {
        { STOP_OVERVIEW, "Oversikt" }, { STOP_CALENDAR, "Kalender" }, { STOP_MONTH, "M&aring;nedskalender" },
        { STOP_CLOCK, "Klokke" }, { STOP_SPOTIFY, "Spotify" }, { STOP_SONOS, "Sonos" },
        { STOP_SAT_EUROPE, "Europa" }, { STOP_ISS, "ISS" }, { STOP_PICTURES, "Bilder" }, { STOP_ALARM, "Alarmer" },
        { STOP_WEATHER, "V&aelig;r neste to dager" }, { STOP_WEEK, "V&aelig;r neste 7 dager" },
        { STOP_RADAR, "Fly" }, { STOP_SHIPS, "Skip" }, { STOP_RAIN, "Nedb&oslash;r" },
        { STOP_DEPARTURES, "Avganger" }, { STOP_AIR, "Luft" }, { STOP_TIDE, "Tidevann" },
        { STOP_SAT, "Satellittbilde" }, { STOP_ROAD, "Trafikk" }, { STOP_AURORA, "Nordlys" },
    };
    _Static_assert(sizeof(KIND) / sizeof(KIND[0]) == STOP_KINDS, "every kind of screen");
    for (int i = 0; i < APP_ROT_PLANS; i++) {
        const app_rot_plan_t *r = &cfg->rot_plan[i];
        p = buf_append(p, end,
                       "<fieldset><legend>Egne skjermer %s</legend>"
                       "<div class=chk><label><input type=checkbox name=rp%don value=1%s>Bruk</label>"
                       "<label><input type=checkbox name=rp%dwd value=1%s>Bare mandag til fredag</label></div>"
                       "<div class=row><div><label>Fra</label><input name=rp%dfrom inputmode=numeric maxlength=5 "
                       "value=%02u:%02u></div><div><label>Til</label><input name=rp%dto inputmode=numeric maxlength=5 "
                       "value=%02u:%02u></div></div><div class=chk>",
                       i == 0 ? "i en del av d&oslash;gnet" : "i en annen del", i, r->on ? " checked" : "", i,
                       r->workdays ? " checked" : "", i, r->from / 60, r->from % 60, i, r->to / 60, r->to % 60);
        for (size_t k = 0; k < sizeof(KIND) / sizeof(KIND[0]); k++) {
            const bool on = r->kinds & (1u << KIND[k].kind);
            if (on || kind_shown(cfg, KIND[k].kind)) {
                p = buf_append(p, end, "<label><input type=checkbox name=rp%dk%u value=1%s>%s</label>", i,
                               KIND[k].kind, on ? " checked" : "", KIND[k].label);
            }
        }
        p = buf_append(p, end, "</div></fieldset>");
    }
    return buf_append(p, end,
                      "<small>I tidsrommet g&aring;r det automatiske byttet bare mellom skjermene som er krysset av "
                      "her, for eksempel avganger og trafikk om morgenen og kalender og bilder om kvelden, ogs&aring; "
                      "de som ellers ikke er med. Skjermer for et sted vises for alle stedene som har dem. Resten av "
                      "d&oslash;gnet gjelder de vanlige valgene. En skjerm du nettopp har sl&aring;tt p&aring;, kommer "
                      "med i listen n&aring;r du har lagret.</small>");
}

static char *build_page(const app_config_t *cfg)
{
    const size_t cap = 80 * 1024; /* PSRAM (over CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL); the page is ~56 KB */
    char *buf = malloc(cap);
    if (!buf) {
        return NULL;
    }
    char *p = buf;
    char *end = buf + cap;

    p = buf_append(p, end, "%s<title>", PAGE_HEAD);
    p = html_escape_append(p, end, cfg->device_name);
    p = buf_append(p, end, " - V&aelig;rtavla</title><h1>V&aelig;rtavla oppsett: ");
    p = html_escape_append(p, end, cfg->device_name);
    p = buf_append(p, end, "</h1><p>%s%s</p><form method=post action=/save id=cf novalidate>",
                  s_nav ? "<a href=/>&larr; Navigasjon</a> &middot; " : "",
                  s_portal ? "" : "<a href=/hendelser>Bursdager og hendelser</a>");
    if (!s_portal && cfg->web_pass[0] == '\0') {
        p = buf_append(p, end, "<div class=warn><b>Oppsettsiden har ikke passord.</b> Alle p&aring; hjemmenettet kan "
                               "endre innstillingene og hente WiFi-passordet i en sikkerhetskopi. Sett et passord "
                               "under <a href=#tilgang>Tilgang og passord</a>.</div>");
    }

    /* Locations. */
    p = buf_append(p, end, "%s", PAGE_LOC_INTRO);
    for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
        p = build_location(p, end, cfg, i);
    }
    p = buf_append(p, end, "<button type=button id=addloc class=lt2>+ Legg til sted</button>");
    p = buf_append(p, end,
                  "<h2>Andre skjermer</h2>"
                  "<details class=sec><summary>Oversikt</summary>"
                  "<div class=chk><label><input type=checkbox name=ovshow value=1%s>"
                  "Vis oversikten</label><label><input type=checkbox name=autoov value=1%s>"
                  "i automatisk bytte</label></div>"
                  "<small>Tabellen med v&aelig;ret for alle stedene, f&oslash;rst av skjermene. Uten den "
                  "begynner skjermene p&aring; kalenderen eller det f&oslash;rste stedet.</small></details>",
                  cfg->ov_show ? " checked" : "", cfg->auto_overview ? " checked" : "");
    p = build_calendar(p, end, cfg);
    p = buf_append(p, end,
                  "<details class=sec><summary>M&aring;nedskalender</summary>"
                  "<div class=chk><label><input type=checkbox name=monshow value=1%s>"
                  "Vis m&aring;nedskalenderen</label><label><input type=checkbox name=monrot value=1%s>"
                  "i automatisk bytte</label></div>"
                  "<small>Fem uker fra og med denne uken, med ukenummer, som en egen skjerm etter "
                  "kalenderen. S&oslash;ndager og helligdager har r&oslash;d dato.</small>"
                  "<div class=chk><label><input type=checkbox name=monmoon value=1%s>M&aring;nefaser</label>"
                  "<label><input type=checkbox name=monastro value=1%s>Andre hendelser p&aring; himmelen"
                  "</label></div>"
                  "<small>Nym&aring;ne, halvm&aring;ne og fullm&aring;ne som symboler ved datoen. Andre "
                  "hendelser er jevnd&oslash;gn, solverv, superm&aring;ner, toppen av de store "
                  "stjerneskuddsvermene og sol- og m&aring;neform&oslash;rkelser som kan ses fra det "
                  "f&oslash;rste stedet (for solform&oslash;rkelser hvor mye av sola som dekkes). "
                  "Lagt inn til og med %d.</small>"
                  "<div class=chk><label><input type=checkbox name=moncal value=1%s>Avtaler fra kalenderne"
                  "</label></div>"
                  "<small>Avtalene fra kalenderne under <i>Kalender</i>, i kalenderens farge, under "
                  "datoen. Hentes hvert kvarter, og n&aring;r du blar til andre uker.</small></details>",
                  cfg->mon_show ? " checked" : "", cfg->mon_rotate ? " checked" : "",
                  cfg->mon_moon ? " checked" : "", cfg->mon_astro ? " checked" : "", astro_last_year(),
                  cfg->mon_cal ? " checked" : "");
    p = build_clock(p, end, cfg);
    p = build_spotify(p, end, cfg);
    p = build_sonos(p, end, cfg);
    p = buf_append(p, end,
                  "<details class=sec><summary>Satellittbilde</summary>"
                  "<div class=chk><label><input type=checkbox name=satshow value=1%s>"
                  "Vis Europa</label><label><input type=checkbox name=satrot value=1%s>"
                  "i automatisk bytte</label></div>"
                  "<small>Det siste infrar&oslash;de bildet fra Meteosat over Europa, fra Meteorologisk "
                  "institutt, som en egen skjerm etter kalenderen. Det kommer et nytt hvert kvarter. "
                  "Et n&aelig;rbilde rundt hvert sted velges med <i>Satellitt</i> under stedet.</small>"
                  "<label>Forst&oslash;rrelse i n&aelig;rbildene</label><select name=satzoom>"
                  "<option value=3%s>3 ganger (omtrent 2000 km bredt)</option>"
                  "<option value=2%s>2 ganger (omtrent 3200 km bredt, skarpere)</option></select>"
                  "<div class=chk><label><input type=checkbox name=satvis value=1%s>"
                  "Synlig lys n&aring;r det er lyst</label></div>"
                  "<small>Bildet i synlig lys viser skyene slik de ser ut, men er svart om natten. "
                  "Det brukes n&aring;r sola st&aring;r minst 5&deg; over horisonten over hele Europa "
                  "(for Europa-bildet) og ved hvert sted med n&aelig;rbilde, ellers det "
                  "infrar&oslash;de.</small></details>",
                  cfg->sat_show ? " checked" : "", cfg->sat_rotate ? " checked" : "",
                  cfg->sat_zoom == 3 ? " selected" : "", cfg->sat_zoom == 2 ? " selected" : "",
                  cfg->sat_visible ? " checked" : "");
    p = buf_append(p, end,
                  "<details class=sec><summary>Romstasjonen ISS</summary>"
                  "<div class=chk><label><input type=checkbox name=issshow value=1%s>"
                  "Vis romstasjonen</label><label><input type=checkbox name=issrot value=1%s>"
                  "i automatisk bytte</label></div>"
                  "<small>Hvor Den internasjonale romstasjonen er over jorda n&aring;, med forrige runde "
                  "som en strek og neste som prikker, omr&aring;det den kan ses fra, og dag og natt p&aring; "
                  "kartet. Som en egen skjerm etter satellittbildet. Banen hentes fra Celestrak hver "
                  "sjette time.</small>"
                  "<label>Sted p&aring; kartet</label><select name=issloc id=issloc>"
                  "<option value=''%s>Ingen</option>",
                  cfg->iss_show ? " checked" : "", cfg->iss_rotate ? " checked" : "", cfg->iss_loc == 0 ? " selected" : "");
    /* As for the clock's outdoor temperature: by place in the form. */
    for (int i = 0; i < cfg->location_count; i++) {
        p = buf_append(p, end, "<option value=%d%s>", i, cfg->iss_loc == i + 1 ? " selected" : "");
        p = html_escape_append(p, end, cfg->locations[i].name);
        p = buf_append(p, end, "</option>");
    }
    p = buf_append(p, end, "</select><small>Stedet vises som en hvit prikk med navnet.</small></details>");
    p = build_pictures(p, end, cfg);
    p = buf_append(p, end,
                  "<details class=sec><summary>Alarmer</summary>"
                  "<div class=chk><label><input type=checkbox name=alshow value=1%s>"
                  "Vis alarmene</label><label><input type=checkbox name=alrot value=1%s>"
                  "i automatisk bytte</label></div>"
                  "<small>Opptil tre alarmer som starter en radiokanal p&aring; en Sonos-h&oslash;yttaler, "
                  "som en egen skjerm etter bildene, med en knapp for &aring; pr&oslash;ve kanalen og volumet. "
                  "Alarmene stilles inn p&aring; <a href=/alarmer>Alarmer</a>, og ringer ogs&aring; n&aring;r "
                  "skjermen ikke vises.</small></details>",
                  cfg->al_show ? " checked" : "", cfg->al_rotate ? " checked" : "");
    p = buf_append(p, end, "<h2>Innstillinger</h2>");

    /* Look: theme, night, text sizes. Times as plain 24-hour text - a time
     * input follows the browser's language and may show AM/PM. */
    p = buf_append(p, end,
                  "<details class=sec><summary>Visning</summary>"
                  "<label>Tema</label><select name=theme>"
                  "<option value=0%s>Lyst</option><option value=1%s>M&oslash;rkt</option></select>"
                  "<label>Julepynt</label><select name=xmas>"
                  "<option value=0%s>Av</option><option value=1%s>Alltid</option>"
                  "<option value=2%s>Fra 1. desember til 6. januar</option></select>"
                  "<label>Natt</label><div class=chk>"
                  "<label><input type=checkbox name=dimon value=1%s>Nattmodus</label></div>"
                  "<div class=row><div><label>Fra</label>"
                  "<input name=dimstart inputmode=numeric maxlength=5 placeholder=22:00 value=%02u:%02u></div>"
                  "<div><label>Til</label>"
                  "<input name=dimend inputmode=numeric maxlength=5 placeholder=07:00 value=%02u:%02u></div></div>"
                  "<select name=nightoff style='margin-top:.5rem'>"
                  "<option value=0%s>Demp skjermen</option><option value=1%s>Sl&aring; av skjermen</option></select>"
                  "<label>Lyser etter trykk (avsl&aring;tt skjerm)</label><select name=nightwake>",
                  cfg->theme == APP_THEME_DARK ? "" : " selected", cfg->theme == APP_THEME_DARK ? " selected" : "",
                  cfg->xmas == APP_XMAS_OFF ? " selected" : "", cfg->xmas == APP_XMAS_ON ? " selected" : "",
                  cfg->xmas == APP_XMAS_SEASON ? " selected" : "",
                  cfg->dim_enabled ? " checked" : "",
                  cfg->dim_start / 60, cfg->dim_start % 60, cfg->dim_end / 60, cfg->dim_end % 60,
                  cfg->night_off ? "" : " selected", cfg->night_off ? " selected" : "");
    static const uint8_t wake[] = APP_CONFIG_NIGHT_WAKE_CHOICES;
    for (size_t i = 0; i < sizeof(wake); i++) {
        p = buf_append(p, end, "<option value=%u%s>%u minutt%s</option>", wake[i],
                       cfg->night_wake_min == wake[i] ? " selected" : "", wake[i], wake[i] == 1 ? "" : "er");
    }
    p = buf_append(p, end,
                  "</select><small>Lokal tid, 24 timer. Dempet er skjermen fortsatt lesbar, bare m&oslash;rkere. "
                  "Avsl&aring;tt lyser den s&aring; lenge som valgt over n&aring;r du tar p&aring; den.</small>");
    p = buf_append(p, end,
                  "<fieldset><legend>Skrift</legend>"
                  "<div class=row><div><label>Stedsnavn (px)</label>"
                  "<input name=titlepx type=number inputmode=numeric min=%d max=%d value=%u>"
                  "<div class=chk><label><input type=checkbox name=titlebold value=1%s>Fet</label></div></div>"
                  "<div><label>Annen tekst (px)</label>"
                  "<input name=textpx type=number inputmode=numeric min=%d max=%d value=%u>"
                  "<div class=chk><label><input type=checkbox name=textbold value=1%s>Fet</label></div></div></div>"
                  "<small>Stedsnavnet st&aring;r &oslash;verst p&aring; hver skjerm; annen tekst er "
                  "alt annet. Standard: %d og %d px, ikke fet.</small></fieldset></details>",
                  APP_CONFIG_TITLE_PX_MIN, APP_CONFIG_TITLE_PX_MAX, cfg->title_px, cfg->title_bold ? " checked" : "",
                  APP_CONFIG_TEXT_PX_MIN, APP_CONFIG_TEXT_PX_MAX, cfg->text_px, cfg->text_bold ? " checked" : "",
                  APP_CONFIG_TITLE_PX_DEFAULT, APP_CONFIG_TEXT_PX_DEFAULT);

    p = buf_append(p, end,
                  "<details class=sec><summary>Automatisk bytte</summary>"
                  "<div class=row><div><label>Etter (min uten trykk)</label>"
                  "<input name=autoidle type=number inputmode=numeric min=0 max=%d value=%u></div>"
                  "<div><label>Per skjerm (s)</label>"
                  "<input name=autodwell type=number inputmode=numeric min=%d max=%d value=%u></div></div>"
                  "<div class=chk><label><input type=checkbox name=autonight value=1%s>Stopp om natta</label></div>"
                  "<small>Etter s&aring; mange minutter uten trykk g&aring;r skjermen videre til neste "
                  "skjerm som er krysset av for <i>i automatisk bytte</i> (under stedene og "
                  "<i>Andre skjermer</i>), og blir st&aring;ende s&aring; lenge p&aring; hver. Et trykk stopper "
                  "det til skjermen har v&aelig;rt i fred s&aring; lenge igjen. 0 minutter sl&aring;r det "
                  "av.</small>",
                  APP_CONFIG_AUTO_IDLE_MIN_MAX, cfg->auto_idle_min,
                  APP_CONFIG_AUTO_DWELL_S_MIN, APP_CONFIG_AUTO_DWELL_S_MAX, cfg->auto_dwell_s,
                  cfg->auto_night_pause ? " checked" : "");

    p = build_plans(p, end, cfg);
    p = buf_append(p, end, "</details>");

    /* Access and passwords, collapsed - open in the setup portal, where
     * the WiFi is what's being set up. */
    p = buf_append(p, end, "<details class=sec%s id=tilgang><summary>Tilgang og passord</summary>",
                  s_sta_up ? "" : " open");
    p = buf_append(p, end, "<label>WiFi-nett</label>"
                  "<input name=ssid list=nets autocomplete=off value=\"");
    p = html_escape_append(p, end, cfg->wifi_ssid);
    p = buf_append(p, end, "\"><datalist id=nets></datalist>");

    /* Saved secrets are never sent back in the page: a blank field keeps
     * them (see save_form_into). */
    p = buf_append(p, end, "<label>WiFi-passord</label>"
                  "<input name=pass type=password autocomplete=new-password placeholder=\"%s\">"
                  "<div class=chk><label><input type=checkbox data-show=pass>Vis passordet</label></div><small>%s</small>",
                  cfg->wifi_pass[0] ? "Lagret" : "",
                  cfg->wifi_pass[0] ? "La st&aring; tomt for &aring; beholde det lagrede. Et nytt nett uten "
                                      "passord: la st&aring; tomt."
                                    : "La st&aring; tomt for et &aring;pent nett");

    p = buf_append(p, end,
                  "<label>Kontakt-e-post for yr</label>"
                  "<input name=yremail type=email autocomplete=email value=\"");
    p = html_escape_append(p, end, cfg->yr_email);
    p = buf_append(p, end, "\"><small>Sendes til api.met.no i User-Agent-headeren, "
                  "slik vilk&aring;rene deres krever. La st&aring; tomt for &aring; bruke den "
                  "innebygde.</small>");

    p = buf_append(p, end,
                  "<fieldset><legend>BarentsWatch (skipstrafikk)</legend>"
                  "<small>API-klient fra barentswatch.no/minside, med tilgang "
                  "til AIS-API-et. Trengs bare for skipstrafikk.</small>"
                  "<label>Klient-ID</label><input name=aisid autocomplete=off value=\"");
    p = html_escape_append(p, end, cfg->ais_client_id);
    p = buf_append(p, end, "\"><label>Klienthemmelighet</label>"
                  "<input name=aissec type=password autocomplete=new-password placeholder=\"%s\">"
                  "<div class=chk><label><input type=checkbox data-show=aissec>Vis passordet</label></div>%s</fieldset>",
                  cfg->ais_client_secret[0] ? "Lagret" : "",
                  cfg->ais_client_secret[0] ? "<small>La st&aring; tomt for &aring; beholde den lagrede.</small>" : "");

    p = buf_append(p, end,
                  "<fieldset><legend>Passord for oppsettsiden</legend>"
                  "<small>Valgfritt. N&aring;r det er satt, sp&oslash;r denne siden etter det (hvilket som helst "
                  "brukernavn). Det sendes ukryptert over WiFi, s&aring; ikke bruk et viktig passord. Glemt "
                  "det? Hold BOOT inne mens skjermen sl&aring;s p&aring;, s&aring; &aring;pner oppsettnettet uten "
                  "passord.</small>"
                  "<label>Nytt passord</label>"
                  "<input name=webpass type=password autocomplete=new-password placeholder=\"%s\">"
                  "<div class=chk><label><input type=checkbox data-show=webpass>Vis passordet</label></div>",
                  cfg->web_pass[0] ? "Lagret - la st&aring; tomt for &aring; beholde" : "Ingen");
    if (cfg->web_pass[0]) {
        p = buf_append(p, end, "<div class=chk><label><input type=checkbox name=webpassoff>"
                                  "Fjern passordet</label></div>");
    }
    p = buf_append(p, end, "</fieldset></details>");

    /* Firmware updates (main/updater.c): the settings are saved with the
     * form; the status line and the buttons talk to /ota/status, /ota/check
     * and /ota/install (see PAGE_SCRIPTS), which only exist once connected. */
    p = buf_append(p, end,
                  "<details class=sec><summary>Vedlikehold</summary>"
                  "<fieldset><legend>Navn p&aring; skjermen</legend>"
                  "<input name=devname autocomplete=off maxlength=%d value=\"",
                  APP_CONFIG_DEVNAME_MAX - 1);
    p = html_escape_append(p, end, cfg->device_name);
    p = buf_append(p, end, "\"><small>Skjermen finnes p&aring; <b>http://");
    p = html_escape_append(p, end, cfg->device_name);
    p = buf_append(p, end, ".local/</b> i nettverket. Gi hver skjerm sitt eget navn; bare a-z, "
                  "0-9 og bindestrek (&aelig;, &oslash;, &aring; blir ae, o, aa).</small></fieldset>");
    p = buf_append(p, end,
                  "<fieldset><legend>Programvareoppdatering</legend>"
                  "<div class=chk><label><input type=checkbox name=otaauto value=1%s>"
                  "Installer ny programvare automatisk</label></div>"
                  "<div class=row><div><label>Sjekk kl.</label>"
                  "<input name=otaat inputmode=numeric maxlength=5 placeholder=03:30 value=%02u:%02u></div>"
                  "<div><label>Og deretter hver (timer)</label>"
                  "<input name=otaevery type=number inputmode=numeric min=%d max=%d value=%u></div></div>"
                  "<small>Lokal tid, 24 timer. 24 timer sjekker &eacute;n gang i d&oslash;gnet; 6 timer fra "
                  "03:30 sjekker 03:30, 09:30, 15:30 og 21:30. Ny programvare installeres ved disse "
                  "sjekkene, n&aring;r det er krysset av over.</small>"
                  "<label>Oppdateringsadresse</label><input name=otaurl type=url autocomplete=off value=\"",
                  cfg->ota_auto ? " checked" : "", cfg->ota_at / 60, cfg->ota_at % 60, APP_CONFIG_OTA_EVERY_H_MIN,
                  APP_CONFIG_OTA_EVERY_H_MAX, cfg->ota_every_h);
    p = html_escape_append(p, end, cfg->ota_url);
    p = buf_append(p, end,
                  "\"><small>manifest.json p&aring; oppdateringssiden; manifest-test.json der for "
                  "testversjoner. Bare programvare signert med prosjektets n&oslash;kkel godtas.</small>"
                  "<p id=otast style='margin:.6rem 0 0'><small>Sjekker...</small></p><div id=otanew></div>"
                  "<div class=row><div><button type=button id=otachk class=lt2>Sjekk n&aring;</button></div>"
                  "<div><button type=button id=otains class=lt2 hidden>Installer n&aring;</button></div></div></fieldset>");
    p = buf_append(p, end,
                  "<fieldset><legend>Navigasjonsside</legend>"
                  "<div class=chk><label><input type=checkbox name=navpage value=1%s>"
                  "Vis navigasjonssiden</label></div>"
                  "<small>P&aring; <b>http://%s.local/</b>: knapper for alle skjermene, som bytter skjerm som et "
                  "trykk p&aring; den. Uten den er denne oppsettsiden der. Oppsettsiden er alltid p&aring; "
                  "<b>/oppsett</b>.</small>"
                  "<div class=chk style='margin-top:.6rem'><label><input type=checkbox name=swipenav value=1%s>"
                  "Sveip opp fra bunnen for &aring; velge skjerm</label></div>"
                  "<small>P&aring; selve skjermen: et sveip opp fra nederste kant viser de samme knappene. "
                  "Trykk utenfor dem, eller vent et halvt minutt, for &aring; lukke.</small>"
                  "<div class=chk style='margin-top:.6rem'><label><input type=checkbox name=ovqr value=1%s>"
                  "Vis QR-kode i menyen</label><label><input type=checkbox name=ovip value=1%s>"
                  "Vis IP-adressen i menyen</label></div>"
                  "<small>QR-koden er en lenke til skjermens side, for telefoner p&aring; samme nett. Begge st&aring;r i "
                  "menyen som sveipet &aring;pner, og krever at det er krysset av over.</small></fieldset>",
                  cfg->nav_page ? " checked" : "", cfg->device_name, cfg->swipe_nav ? " checked" : "",
                  cfg->nav_qr ? " checked" : "", cfg->nav_ip ? " checked" : "");
    p = buf_append(p, end,
                  "<fieldset><legend>Skjermbilder</legend>"
                  "<div class=chk><label><input type=checkbox name=scrctl value=1%s>"
                  "Tillat &aring; velge skjerm over nettet</label></div>"
                  "<small>For &aring; ta skjermbilde av en bestemt skjerm: <code>/screen</code> viser "
                  "skjermene, <code>/screen?vis=3</code> eller <code>/screen?sted=2&amp;type=tidevann</code> "
                  "bytter til en, og <code>/screen.png</code> er skjermbildet. Et bytte teller som et trykk "
                  "p&aring; skjermen.</small></fieldset>",
                  cfg->screen_ctl ? " checked" : "");
    p = buf_append(p, end, "%s%s", PAGE_MAINT, PAGE_SCRIPTS);
    if (p >= end - 1) {
        ESP_LOGE(TAG, "Setup page cut short (%u bytes)", (unsigned)cap);
    }
    return buf;
}

/* --------------------------------------------------------------------------
 * HTTP handlers
 * ------------------------------------------------------------------------ */


/* Logging in: a browser that has given the password once gets a cookie
 * holding an HMAC-SHA256 of the password under a random key kept on the
 * display (made at the first login). It reveals nothing of the password,
 * can't be made without the display's key, and stops working when the
 * password changes. HttpOnly keeps it from scripts and SameSite=Strict from
 * other sites' requests. HTTP Basic still works, for curl and scripts. */
#define AUTH_COOKIE       WEB_AUTH_COOKIE
#define AUTH_COOKIE_AGE_S (365 * 24 * 3600)
#define AUTH_NVS_NS       "webauth"

static char s_auth_token[65]; /* hex; "" until worked out */

/* The token for the current password, made (with the key, if `create` and
 * there is none yet) on first use; NULL if there is none. */
static const char *auth_token(bool create)
{
    if (s_auth_token[0] != '\0' || s_web_pass[0] == '\0') {
        return s_auth_token[0] ? s_auth_token : NULL;
    }
    uint8_t key[32];
    size_t len = sizeof(key);
    nvs_handle_t h;
    if (nvs_open(AUTH_NVS_NS, create ? NVS_READWRITE : NVS_READONLY, &h) != ESP_OK) {
        return NULL;
    }
    esp_err_t err = nvs_get_blob(h, "key", key, &len);
    if ((err != ESP_OK || len != sizeof(key)) && create) {
        esp_fill_random(key, sizeof(key)); /* WiFi is on: true random */
        err = nvs_set_blob(h, "key", key, sizeof(key));
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        len = sizeof(key);
    }
    nvs_close(h);
    uint8_t mac[32];
    if (err != ESP_OK || len != sizeof(key) ||
        mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, sizeof(key),
                        (const unsigned char *)s_web_pass, strlen(s_web_pass), mac) != 0) {
        return NULL;
    }
    web_auth_hex(mac, s_auth_token);
    return s_auth_token;
}

typedef enum { AUTH_OK, AUTH_NONE, AUTH_WRONG, AUTH_WAIT } auth_t;

static web_auth_pace_t s_pace; /* wrong passwords, per client (httpd task only) */

/* The client's IPv4 address, 0 if it can't be had. */
static uint32_t client_addr(httpd_req_t *req)
{
    struct sockaddr_storage sa;
    socklen_t len = sizeof(sa);
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&sa, &len) != 0) {
        return 0;
    }
    if (sa.ss_family == AF_INET) {
        return ((struct sockaddr_in *)&sa)->sin_addr.s_addr;
    }
#if CONFIG_LWIP_IPV6
    if (sa.ss_family == AF_INET6) {
        const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)&sa;
        return s6->sin6_addr.un.u32_addr[3]; /* IPv4-mapped, or the last part */
    }
#endif
    return 0;
}

static bool pass_derive(const char *pw, const uint8_t salt[WEB_AUTH_SALT_LEN], uint8_t out[WEB_AUTH_HASH_LEN])
{
    return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, (const unsigned char *)pw, strlen(pw), salt,
                                         WEB_AUTH_SALT_LEN, WEB_AUTH_PASS_ITER, WEB_AUTH_HASH_LEN, out) == 0;
}

bool wifi_provision_pass_keep(const char *typed, char *out, size_t len)
{
    uint8_t salt[WEB_AUTH_SALT_LEN], hash[WEB_AUTH_HASH_LEN];
    if (len <= WEB_AUTH_STORED_LEN) {
        return false;
    }
    if (typed[0] == '\0') {
        out[0] = '\0';
        return true;
    }
    esp_fill_random(salt, sizeof(salt));
    if (!pass_derive(typed, salt, hash)) {
        return false;
    }
    web_auth_pass_format(salt, hash, out);
    return true;
}

/* The SHA-256 of the password last given right, so a browser sending it
 * with every request (HTTP Basic) isn't held up by PBKDF2 each time. httpd
 * task only. */
static uint8_t s_pass_ok_sha[32];
static bool s_pass_ok;

/* Whether `given` is the setup password (kept hashed, or as typed by 1.46
 * and before until main.c has hashed it). */
static bool pass_matches(const char *given)
{
    uint8_t salt[WEB_AUTH_SALT_LEN], want[WEB_AUTH_HASH_LEN], got[WEB_AUTH_HASH_LEN], sha[32];
    if (!web_auth_pass_parse(s_web_pass, salt, want)) {
        return web_auth_secret_equal(given, s_web_pass);
    }
    mbedtls_sha256((const unsigned char *)given, strlen(given), sha, 0);
    if (s_pass_ok && web_auth_bytes_equal(sha, s_pass_ok_sha, sizeof(sha))) {
        return true;
    }
    if (!pass_derive(given, salt, got) || !web_auth_bytes_equal(got, want, sizeof(got))) {
        return false;
    }
    memcpy(s_pass_ok_sha, sha, sizeof(sha));
    s_pass_ok = true;
    return true;
}

/* Check a password given, at most one a second from each client (see
 * web_auth_pace_may_try), so one guessing doesn't keep the owner out. */
static auth_t try_password(httpd_req_t *req, const char *given, const char *what)
{
    const int64_t now = esp_timer_get_time();
    const uint32_t addr = client_addr(req);
    if (!web_auth_pace_may_try(&s_pace, addr, now)) {
        return AUTH_WAIT;
    }
    if (pass_matches(given)) {
        return AUTH_OK;
    }
    ESP_LOGW(TAG, "Wrong password (%s)", what);
    web_auth_pace_fail(&s_pace, addr, now);
    return AUTH_WRONG;
}

/* A request header into `buf`: there, not there, or too long for `buf` -
 * which the checks must refuse, never take as not there. */
static web_hdr_t read_hdr(httpd_req_t *req, const char *name, char *buf, size_t size)
{
    const esp_err_t err = httpd_req_get_hdr_value_str(req, name, buf, size);
    if (err != ESP_OK) {
        buf[0] = '\0';
    }
    return err == ESP_OK ? WEB_HDR_OK : err == ESP_ERR_NOT_FOUND ? WEB_HDR_NONE : WEB_HDR_BAD;
}

/* Whether the request is for this display by name or address; when not,
 * the 403 has been sent. See web_auth_host_ok. */
static bool host_ok(httpd_req_t *req)
{
    /* On every answer, as each request comes through here: no other site
     * may show these pages in a frame and have them clicked. */
    httpd_resp_set_hdr(req, "Content-Security-Policy", "frame-ancestors 'none'");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    if (s_portal) {
        return true;
    }
    char host[96];
    const web_hdr_t st = read_hdr(req, "Host", host, sizeof(host));
    if (web_auth_host_hdr_ok(st, host, s_sta_ip, PORTAL_AP_IP, s_hostname)) {
        return true; /* or HTTP/1.0 without a Host: no browser */
    }
    ESP_LOGW(TAG, "Refused a %s for host %s", req->uri, host);
    httpd_resp_set_status(req, "403 Forbidden");
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_sendstr(req, "Ukjent adresse for denne skjermen.");
    return false;
}

/* Whether `req` may in: no password, BOOT held at power-on, the login
 * cookie, or HTTP Basic with the password and any user name. */
static auth_t auth_check(httpd_req_t *req)
{
    if (s_web_pass[0] == '\0' || s_auth_bypass) {
        return AUTH_OK;
    }
    char hdr[192];
    if (httpd_req_get_hdr_value_str(req, "Cookie", hdr, sizeof(hdr)) == ESP_OK &&
        web_auth_cookie_ok(hdr, auth_token(false))) {
        return AUTH_OK;
    }
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) != ESP_OK) {
        return AUTH_NONE;
    }
    unsigned char dec[144];
    size_t len = 0;
    const char *colon = NULL;
    if (strncasecmp(hdr, "Basic ", 6) == 0 &&
        mbedtls_base64_decode(dec, sizeof(dec) - 1, &len, (const unsigned char *)hdr + 6, strlen(hdr + 6)) == 0) {
        dec[len] = '\0';
        colon = strchr((const char *)dec, ':');
    }
    return try_password(req, colon != NULL ? colon + 1 : "", "HTTP Basic");
}

/* Every request but the pages checks this first. When refused, the 401
 * that makes the browser ask has been sent. */
static bool authorized(httpd_req_t *req)
{
    if (!host_ok(req)) {
        return false;
    }
    const auth_t a = auth_check(req);
    if (a == AUTH_OK) {
        return true;
    }
    if (a == AUTH_WAIT) {
        httpd_resp_set_status(req, "429 Too Many Requests");
        httpd_resp_set_hdr(req, "Retry-After", "1");
        httpd_resp_sendstr(req, "Vent et sekund og pr\xC3\xB8v igjen.");
        return false;
    }
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"Værtavla\", charset=\"UTF-8\"");
    httpd_resp_set_type(req, "text/html");
    httpd_resp_sendstr(req, "<meta charset=utf-8><p>Denne oppsettsiden har passord. Glemt det? Hold BOOT "
                            "inne mens skjermen sl&aring;s p&aring;, s&aring; &aring;pner oppsettnettet uten passord.");
    return false;
}

/* The display's name as a title: the host name (a-z, 0-9, '-') with a
 * capital first letter, "Multidisplay" or "Kjokken". */
static const char *display_title(void)
{
    static char title[APP_CONFIG_DEVNAME_MAX];
    snprintf(title, sizeof(title), "%s", s_hostname);
    if (title[0] >= 'a' && title[0] <= 'z') {
        title[0] = (char)(title[0] - 'a' + 'A');
    }
    return title;
}


/* The login form, for a page asked for without the password. */
static esp_err_t send_login(httpd_req_t *req, const char *next, auth_t why)
{
    char *buf = malloc(2048);
    if (buf == NULL) {
        return httpd_resp_send_500(req);
    }
    char *p = buf, *end = buf + 2048;
    p = buf_append(p, end, "%s<title>", PAGE_HEAD);
    p = html_escape_append(p, end, display_title());
    p = buf_append(p, end, " - V&aelig;rtavla</title><h1>V&aelig;rtavla: ");
    p = html_escape_append(p, end, display_title());
    snprintf(p, end - p,
             "</h1><form method=post action=/login><label for=pw>Passord</label>"
             "<input id=pw type=password name=pass autofocus autocomplete=current-password>%s"
             "<input type=hidden name=next value=\"%s\"><button type=submit>Logg inn</button></form>"
             "<p><small>Passordet huskes i denne nettleseren til det endres. Glemt det? Hold BOOT inne "
             "mens skjermen sl&aring;s p&aring;, s&aring; &aring;pner oppsettnettet uten passord.</small></p>",
             why == AUTH_WRONG  ? "<span class=err>Feil passord.</span>"
             : why == AUTH_WAIT ? "<span class=err>Vent et sekund og pr&oslash;v igjen.</span>"
                                : "",
             next);
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, buf);
    free(buf);
    return err;
}

/* For the pages: as authorized, but a browser without the password gets
 * the login form rather than the browser's own prompt. */
static bool page_authorized(httpd_req_t *req)
{
    if (!host_ok(req)) {
        return false;
    }
    const auth_t a = auth_check(req);
    if (a == AUTH_OK) {
        return true;
    }
    send_login(req, web_auth_next(req->uri), a);
    return false;
}

/* A POST must come from this page, not from another web site open in a
 * browser on the home network (which could otherwise change the WiFi or
 * start an update without a setup password); see web_auth_same_origin.
 * When refused, the 403 has been sent. */
static bool same_origin(httpd_req_t *req)
{
    if (!host_ok(req)) {
        return false;
    }
    /* On the heap: the httpd task's stack is shared by every handler. */
    char *buf = malloc(96 + 2 * 256);
    if (buf == NULL) {
        httpd_resp_send_500(req);
        return false;
    }
    char *host = buf, *origin = buf + 96, *referer = buf + 96 + 256;
    const web_hdr_t ost = read_hdr(req, "Origin", origin, 256);
    const web_hdr_t rst = read_hdr(req, "Referer", referer, 256);
    const web_hdr_t hst = read_hdr(req, "Host", host, 96);
    const bool ok = web_auth_same_origin(ost, origin, rst, referer, hst, host);
    if (!ok) {
        ESP_LOGW(TAG, "Refused a %s from another site (%.64s)", req->uri, ost == WEB_HDR_OK ? origin : referer);
    }
    free(buf);
    if (ok) {
        return true;
    }
    httpd_resp_set_status(req, "403 Forbidden");
    httpd_resp_sendstr(req, "Foresp\xC3\xB8rselen kom fra en annen side.");
    return false;
}

bool wifi_provision_not_cross_site(httpd_req_t *req)
{
    char site[24];
    if (web_auth_fetch_site_ok(read_hdr(req, "Sec-Fetch-Site", site, sizeof(site)), site)) {
        return true;
    }
    ESP_LOGW(TAG, "Refused a %s from another site (%s)", req->uri, site);
    httpd_resp_set_status(req, "403 Forbidden");
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_sendstr(req, "Foresp\xC3\xB8rselen kom fra en annen side.");
    return false;
}

static esp_err_t send_setup_page(httpd_req_t *req)
{
    app_config_t *cfg = malloc(sizeof(*cfg));
    if (cfg == NULL) {
        return httpd_resp_send_500(req);
    }
    app_config_load(cfg);
    char *page = build_page(cfg);
    free(cfg);
    if (!page) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "text/html");
    /* Never from the browser's cache: it holds the settings and the chip's
     * reading as they are now, and must go with the /setup.js served now. */
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, page);
    free(page);
    return err;
}

/* The picture screen's section. Without a microSD card a checkbox that is
 * off is greyed out - it can't be turned on - but one that is on can still
 * be turned off, so a card taken out doesn't leave the screen stuck in the
 * rotation. picok says the form had both to set; picnc, only to clear. */
static char *build_pictures(char *p, char *end, const app_config_t *cfg)
{
    bool card = false, unreadable = false;
    if (!s_portal) {
        sd_card_lock();
        card = sd_card_ready() == ESP_OK;
        unreadable = !card && sd_card_unreadable() != NULL;
        sd_card_unlock();
    }
    p = buf_append(p, end,
                  "<details class=sec><summary>Bilder</summary>"
                  "<div class=chk><label%s><input type=checkbox name=picshow value=1%s%s>"
                  "Vis bildene</label><label%s><input type=checkbox name=picrot value=1%s%s>"
                  "i automatisk bytte</label></div>",
                  card || cfg->pic_show ? "" : " style=opacity:.5", cfg->pic_show ? " checked" : "",
                  card || cfg->pic_show ? "" : " disabled", card || cfg->pic_rotate ? "" : " style=opacity:.5",
                  cfg->pic_rotate ? " checked" : "", card || cfg->pic_rotate ? "" : " disabled");
    p = buf_append(p, end, card ? "<input type=hidden name=picok value=1>" : "<input type=hidden name=picnc value=1>");
    if (unreadable) {
        p = buf_append(p, end,
                      "<small class=err>Skjermen fant minnekortet, men kan ikke lese det. Formater kortet som exFAT "
                      "eller FAT32, og last siden p&aring; nytt. Se <a href=/bilder>Bilder</a> for mer.</small>");
    } else if (!card) {
        p = buf_append(p, end,
                      "<small class=err>Bildeskjermen trenger et microSD-kort i skjermen, og det er ikke funnet "
                      "noe. Sett inn et kort, og last siden p&aring; nytt.</small>");
    }
    p = buf_append(p, end,
                  "<small>Bildene fra minnekortet i tilfeldig rekkef&oslash;lge, som en egen skjerm etter "
                  "romstasjonen. Bildene legges til, deles og slettes p&aring; <a href=/bilder>Bilder</a>.</small>"
                  "<label>Bytt bilde</label><select name=picsec>");
    static const uint16_t secs[] = APP_CONFIG_PIC_SECS;
    for (size_t k = 0; k < sizeof(secs) / sizeof(secs[0]); k++) {
        const unsigned v = secs[k];
        if (v == 60) {
            p = buf_append(p, end, "<option value=60%s>hvert minutt</option>", cfg->pic_secs == v ? " selected" : "");
        } else {
            p = buf_append(p, end, "<option value=%u%s>hvert %u. %s</option>", v, cfg->pic_secs == v ? " selected" : "",
                          v < 60 ? v : v / 60, v < 60 ? "sekund" : "minutt");
        }
    }
    p = buf_append(p, end,
                  "</select><div class=chk><label><input type=checkbox name=shdl value=1%s>"
                  "Last ned bilder som andre skjermer deler</label></div>"
                  "<label>Fra gruppene</label><input name=shgrp maxlength=%d placeholder=\"alle skjermen er med i\" value=\"",
                  cfg->share_dl ? " checked" : "", SHARE_GROUPS_MAX - 1);
    p = html_escape_append(p, end, cfg->share_groups);
    p = buf_append(p, end,
                  "\"><small>Bilder som deles med en gruppe skjermen er med i, lastes ned p&aring; minnekortet "
                  "av seg selv, og slettes igjen n&aring;r de ikke deles lenger. Skriv gruppene med komma "
                  "mellom, for eksempel <i>familien, hytta</i>, eller la feltet st&aring; tomt for alle. "
                  "Skjermen m&aring; f&oslash;rst godkjennes p&aring; oppdateringssiden; se "
                  "<a href=/bilder>Bilder</a>.</small>"
                  "<label>Kallenavn</label><input name=shnick maxlength=%d placeholder=\"for eksempel Mormor\" value=\"",
                  SHARE_NICK_MAX - 1);
    p = html_escape_append(p, end, cfg->share_nick);
    return buf_append(p, end,
                     "\"><small>Vises med bildene denne skjermen deler, p&aring; Bilder-siden til skjermene "
                     "som laster dem ned. Tomt: ingen navn.</small></details>");
}

/* The navigation page: buttons for the screens on the display, filled in
 * by /nav.js from /nav.json (main.c). */
static esp_err_t send_nav_page(httpd_req_t *req)
{
    char *buf = malloc(2048);
    if (buf == NULL) {
        return httpd_resp_send_500(req);
    }
    char *p = buf, *end = buf + 2048;
    p = buf_append(p, end, "%s<title>", PAGE_HEAD);
    p = html_escape_append(p, end, display_title());
    p = buf_append(p, end, " - V&aelig;rtavla</title><h1>");
    p = html_escape_append(p, end, display_title());
    p = buf_append(p, end, "</h1><div id=nav><small>Henter skjermene...</small></div><div id=feil");
    if (s_report_url[0]) {
        p = buf_append(p, end, " data-url=\"");
        p = html_escape_append(p, end, s_report_url);
        p = buf_append(p, end, "\"");
    }
    p = buf_append(p, end, "></div>"
                           "<p class=navf><a href=/oppsett>Oppsett</a><a href=/hendelser>Bursdager og hendelser</a>"
                           "<a href=/bilder>Bilder</a><a href=/alarmer>Alarmer</a>");
    if (s_guide_url[0]) {
        p = buf_append(p, end, "<a href=\"");
        p = html_escape_append(p, end, s_guide_url);
        p = buf_append(p, end, "\">Brukerveiledning</a>");
    }
    snprintf(p, end - p, "%s</p><script src=/nav.js></script>",
             s_web_pass[0] && !s_auth_bypass
                 ? "<form method=post action=/logout><button type=submit>Logg ut</button></form>"
                 : "");
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, buf);
    free(buf);
    return err;
}

/* /: the navigation page, or the setup page in the portal or when the
 * navigation page is off. */
static esp_err_t h_root(httpd_req_t *req)
{
    if (!page_authorized(req)) {
        return ESP_OK;
    }
    return s_nav ? send_nav_page(req) : send_setup_page(req);
}

static esp_err_t h_setup(httpd_req_t *req)
{
    if (!page_authorized(req)) {
        return ESP_OK;
    }
    return send_setup_page(req);
}

/* A request's small form body into `buf`; false if it doesn't fit. */
static bool read_small_body(httpd_req_t *req, char *buf, size_t size)
{
    if (req->content_len >= size) {
        return false;
    }
    size_t total = 0;
    while (total < req->content_len) {
        const int r = httpd_req_recv(req, buf + total, req->content_len - total);
        if (r <= 0) {
            return false;
        }
        total += (size_t)r;
    }
    buf[total] = '\0';
    return true;
}

static esp_err_t see_other(httpd_req_t *req, const char *where)
{
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", where);
    return httpd_resp_send(req, NULL, 0);
}

/* POST /login from the login form: the password once, then the cookie. */
static esp_err_t h_login(httpd_req_t *req)
{
    if (!same_origin(req)) {
        return ESP_OK;
    }
    char body[256], pass[APP_CONFIG_PASS_MAX], next[16] = "/";
    if (!read_small_body(req, body, sizeof(body))) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "For stor foresp\xC3\xB8rsel.");
    }
    form_field(body, "next", next, sizeof(next));
    next[sizeof(next) - 1] = '\0';
    const char *to = web_auth_next(next);
    if (s_web_pass[0] == '\0' || s_auth_bypass) {
        return see_other(req, to);
    }
    if (!form_field(body, "pass", pass, sizeof(pass))) {
        pass[0] = '\0';
    }
    const auth_t a = try_password(req, pass, "login page");
    if (a != AUTH_OK) {
        return send_login(req, to, a);
    }
    const char *token = auth_token(true);
    if (token == NULL) {
        return httpd_resp_send_500(req);
    }
    char cookie[160];
    snprintf(cookie, sizeof(cookie), AUTH_COOKIE "=%s; Path=/; Max-Age=%d; HttpOnly; SameSite=Strict", token,
             AUTH_COOKIE_AGE_S);
    httpd_resp_set_hdr(req, "Set-Cookie", cookie);
    return see_other(req, to);
}

/* POST /logout: forget the cookie in this browser. */
static esp_err_t h_logout(httpd_req_t *req)
{
    if (!same_origin(req)) {
        return ESP_OK;
    }
    httpd_resp_set_hdr(req, "Set-Cookie", AUTH_COOKIE "=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    return see_other(req, "/");
}

static esp_err_t h_scan(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    wifi_scan_config_t sc = { .show_hidden = false };
    httpd_resp_set_type(req, "application/json");

    if (esp_wifi_scan_start(&sc, true) != ESP_OK) {
        return httpd_resp_sendstr(req, "[]");
    }
    uint16_t n = PORTAL_MAX_SCAN;
    wifi_ap_record_t recs[PORTAL_MAX_SCAN];
    if (esp_wifi_scan_get_ap_records(&n, recs) != ESP_OK) {
        return httpd_resp_sendstr(req, "[]");
    }

    /* Built with cJSON: the page uses the names as plain values, so they
     * must be JSON-escaped (a backslash or quote in a name), not HTML. */
    cJSON *list = cJSON_CreateArray();
    for (int i = 0; list != NULL && i < n; i++) {
        if (recs[i].ssid[0] == '\0') {
            continue;
        }
        bool dup = false;
        for (int j = 0; j < i; j++) {
            if (strcmp((char *)recs[i].ssid, (char *)recs[j].ssid) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "s", (char *)recs[i].ssid);
        cJSON_AddNumberToObject(o, "r", recs[i].rssi);
        cJSON_AddItemToArray(list, o);
    }
    char *out = list ? cJSON_PrintUnformatted(list) : NULL;
    cJSON_Delete(list);
    httpd_resp_set_type(req, "application/json");
    const esp_err_t err = httpd_resp_sendstr(req, out ? out : "[]");
    cJSON_free(out);
    return err;
}

/* It may mark the running firmware as good first, which writes flash and
 * logs: 2 KB overflowed doing that (seen as a crash dump). Pinned to core 0,
 * where esp_restart() doesn't hang (see restart.c). */
#define REBOOT_TASK_STACK 4096

static void reboot_task(void *arg)
{
    (void)arg;
    /* A restart asked for on this page isn't a failing firmware: it booted,
     * connected and served the page. Keep it, or a save soon after an update
     * - before main.c's keep_firmware() - would go back to the old one. */
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
        st == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "Restart from the setup page - keeping this firmware");
        esp_ota_mark_app_valid_cancel_rollback();
    }
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

#define SAVE_BODY_MAX 16384 /* five departure texts of 400 bytes, URL-encoded */

static esp_err_t save_form(httpd_req_t *req, const char *body);

static esp_err_t h_save(httpd_req_t *req)
{
    if (!authorized(req) || !same_origin(req)) {
        return ESP_OK;
    }
    /* Never save part of a form: a checkbox in the missing part would count
     * as unticked. */
    if (req->content_len >= SAVE_BODY_MAX) {
        httpd_resp_set_status(req, "413 Content Too Large");
        return httpd_resp_sendstr(req, "Skjemaet er for stort - ingenting er lagret.");
    }
    char *body = malloc(SAVE_BODY_MAX);
    if (body == NULL) {
        return httpd_resp_send_500(req);
    }
    int total = 0;
    while (total < req->content_len) {
        int r = httpd_req_recv(req, body + total, SAVE_BODY_MAX - 1 - total);
        if (r <= 0) {
            free(body);
            return httpd_resp_send_500(req);
        }
        total += r;
    }
    body[total] = '\0';
    esp_err_t err = save_form(req, body);
    free(body);
    return err;
}

/* POST /ota: a firmware image (build/multi_display.bin) as the raw request
 * body - from the setup page, or e.g.
 *     curl --data-binary @build/multi_display.bin http://<ip>/ota
 * It goes into the app slot not running and is booted into; the bootloader
 * returns to the running firmware if the new one doesn't mark itself valid
 * (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE, see main.c). ota_writer checks it
 * is this project's firmware, signed with our key. Any version is accepted,
 * older ones too: this is how a bad release is undone by hand. */
#define OTA_CHUNK 4096

static esp_err_t ota_fail(httpd_req_t *req, const char *http_status, const char *msg)
{
    ESP_LOGE(TAG, "Firmware upload: %s", msg);
    status("Programvareoppdatering feilet");
    httpd_resp_set_status(req, http_status);
    return httpd_resp_sendstr(req, msg);
}

static esp_err_t h_ota(httpd_req_t *req)
{
    if (!authorized(req) || !same_origin(req)) {
        return ESP_OK;
    }
    uint8_t *buf = malloc(OTA_CHUNK);
    ota_writer_t *w = malloc(sizeof(*w));
    if (buf == NULL || w == NULL) {
        free(buf);
        free(w);
        return ota_fail(req, "500 Internal Server Error", "Ikke nok minne");
    }
    const char *err = ota_writer_start(w, req->content_len);
    if (err == NULL) {
        ESP_LOGI(TAG, "Firmware upload: %u bytes", (unsigned)req->content_len);
        status("Oppdaterer programvare...");
    }
    size_t done = 0;
    int timeouts = 0;
    while (err == NULL && done < req->content_len) {
        int r = httpd_req_recv(req, (char *)buf, OTA_CHUNK);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) {
            continue;
        }
        if (r <= 0) {
            err = "Opplastingen ble avbrutt";
            ota_writer_abort(w);
            break;
        }
        err = ota_writer_write(w, buf, (size_t)r);
        done += (size_t)r;
    }
    if (err == NULL) {
        err = ota_writer_finish(w, NULL);
    }
    free(buf);
    free(w);
    if (err != NULL) {
        return ota_fail(req, "400 Bad Request", err);
    }
    ESP_LOGI(TAG, "Firmware update written - restarting");
    status("Programvare oppdatert.\nStarter p\xC3\xA5 nytt...");
    httpd_resp_sendstr(req, "Oppdatert - starter p\xC3\xA5 nytt\n");
    xTaskCreatePinnedToCore(reboot_task, "reboot", REBOOT_TASK_STACK, NULL, 5, NULL, 0);
    return ESP_OK;
}

static esp_err_t save_form_into(httpd_req_t *req, const char *body, app_config_t *cfg)
{
    app_config_load(cfg); /* keep the WiFi fields at their current value if omitted */
    /* A blank password keeps the saved one - the page never shows it - unless
     * the network changed: then blank means an open network. */
    char old_ssid[sizeof(cfg->wifi_ssid)];
    snprintf(old_ssid, sizeof(old_ssid), "%s", cfg->wifi_ssid);
    form_field(body, "ssid", cfg->wifi_ssid, sizeof(cfg->wifi_ssid));
    char pass[sizeof(cfg->wifi_pass)];
    if (form_field(body, "pass", pass, sizeof(pass)) &&
        (pass[0] != '\0' || strcmp(old_ssid, cfg->wifi_ssid) != 0)) {
        snprintf(cfg->wifi_pass, sizeof(cfg->wifi_pass), "%s", pass);
    }
    /* The setup page's own password: blank keeps it, the checkbox removes it. */
    char val[4];
    if (form_field(body, "webpassoff", val, sizeof(val))) {
        cfg->web_pass[0] = '\0';
    } else if (form_field(body, "webpass", pass, sizeof(pass)) && pass[0] != '\0') {
        /* Kept hashed; if that can't be made, the old one stays. */
        char kept[sizeof(cfg->web_pass)];
        if (wifi_provision_pass_keep(pass, kept, sizeof(kept))) {
            snprintf(cfg->web_pass, sizeof(cfg->web_pass), "%s", kept);
        } else {
            ESP_LOGE(TAG, "Couldn't hash the setup password; the old one kept");
        }
    }
    char theme[4];
    if (form_field(body, "theme", theme, sizeof(theme))) {
        cfg->theme = (strcmp(theme, "1") == 0) ? APP_THEME_DARK : APP_THEME_LIGHT;
    }
    if (form_field(body, "xmas", val, sizeof(val))) {
        cfg->xmas = strcmp(val, "1") == 0 ? APP_XMAS_ON : strcmp(val, "2") == 0 ? APP_XMAS_SEASON : APP_XMAS_OFF;
    }
    /* The checkbox is only sent when ticked, so go by the time fields, which
     * the page always sends. */
    char hhmm[8];
    if (form_field(body, "dimstart", hhmm, sizeof(hhmm))) {
        char val[4];
        int m;
        cfg->dim_enabled = form_field(body, "dimon", val, sizeof(val)) ? 1 : 0;
        if (form_field(body, "nightoff", val, sizeof(val))) {
            cfg->night_off = (strcmp(val, "1") == 0) ? 1 : 0;
        }
        if (form_field(body, "nightwake", val, sizeof(val))) {
            static const uint8_t wake[] = APP_CONFIG_NIGHT_WAKE_CHOICES;
            for (size_t i = 0; i < sizeof(wake); i++) {
                if (atoi(val) == wake[i]) {
                    cfg->night_wake_min = wake[i];
                }
            }
        }
        if ((m = form_hhmm(hhmm)) >= 0) {
            cfg->dim_start = (uint16_t)m;
        }
        if (form_field(body, "dimend", hhmm, sizeof(hhmm)) && (m = form_hhmm(hhmm)) >= 0) {
            cfg->dim_end = (uint16_t)m;
        }
    }
    /* Fonts: again the checkboxes are only sent when ticked, so go by the
     * size fields; an out-of-range size keeps the current one. */
    char px[8];
    if (form_field(body, "titlepx", px, sizeof(px))) {
        char val[4];
        long v = strtol(px, NULL, 10);
        if (v >= APP_CONFIG_TITLE_PX_MIN && v <= APP_CONFIG_TITLE_PX_MAX) {
            cfg->title_px = (uint8_t)v;
        }
        if (form_field(body, "textpx", px, sizeof(px)) &&
            (v = strtol(px, NULL, 10)) >= APP_CONFIG_TEXT_PX_MIN && v <= APP_CONFIG_TEXT_PX_MAX) {
            cfg->text_px = (uint8_t)v;
        }
        cfg->title_bold = form_field(body, "titlebold", val, sizeof(val)) ? 1 : 0;
        cfg->text_bold = form_field(body, "textbold", val, sizeof(val)) ? 1 : 0;
    }
    /* Rotation: again go by the number fields, which are always sent. */
    char num[8];
    if (form_field(body, "autoidle", num, sizeof(num))) {
        char val[4];
        long v = strtol(num, NULL, 10);
        cfg->auto_idle_min = (v > 0 && v <= APP_CONFIG_AUTO_IDLE_MIN_MAX) ? (uint16_t)v : 0;
        if (form_field(body, "autodwell", num, sizeof(num)) &&
            (v = strtol(num, NULL, 10)) >= APP_CONFIG_AUTO_DWELL_S_MIN && v <= APP_CONFIG_AUTO_DWELL_S_MAX) {
            cfg->auto_dwell_s = (uint16_t)v;
        }
        cfg->auto_overview = form_field(body, "autoov", val, sizeof(val)) ? 1 : 0;
        cfg->ov_show = form_field(body, "ovshow", val, sizeof(val)) ? 1 : 0;
        cfg->sat_show = form_field(body, "satshow", val, sizeof(val)) ? 1 : 0;
        cfg->sat_rotate = form_field(body, "satrot", val, sizeof(val)) ? 1 : 0;
        cfg->sat_visible = form_field(body, "satvis", val, sizeof(val)) ? 1 : 0;
        cfg->mon_show = form_field(body, "monshow", val, sizeof(val)) ? 1 : 0;
        cfg->mon_rotate = form_field(body, "monrot", val, sizeof(val)) ? 1 : 0;
        cfg->mon_moon = form_field(body, "monmoon", val, sizeof(val)) ? 1 : 0;
        cfg->mon_astro = form_field(body, "monastro", val, sizeof(val)) ? 1 : 0;
        cfg->mon_cal = form_field(body, "moncal", val, sizeof(val)) ? 1 : 0;
        cfg->clk_show = form_field(body, "clkshow", val, sizeof(val)) ? 1 : 0;
        cfg->clk_rotate = form_field(body, "clkrot", val, sizeof(val)) ? 1 : 0;
        const bool in_was = cfg->clk_in && cfg->temp_offset_dc; /* on, and calibrated */
        cfg->clk_in = form_field(body, "clkin", val, sizeof(val)) ? 1 : 0;
        cfg->sp_show = form_field(body, "spshow", val, sizeof(val)) ? 1 : 0;
        cfg->sp_rotate = form_field(body, "sprot", val, sizeof(val)) ? 1 : 0;
        cfg->sp_start = form_field(body, "spstart", val, sizeof(val)) ? 1 : 0;
        cfg->sp_dark = form_field(body, "spdark", val, sizeof(val)) ? 1 : 0;
        cfg->so_show = form_field(body, "soshow", val, sizeof(val)) ? 1 : 0;
        cfg->so_rotate = form_field(body, "sorot", val, sizeof(val)) ? 1 : 0;
        cfg->so_start = form_field(body, "sostart", val, sizeof(val)) ? 1 : 0;
        cfg->so_dark = form_field(body, "sodark", val, sizeof(val)) ? 1 : 0;
        cfg->iss_show = form_field(body, "issshow", val, sizeof(val)) ? 1 : 0;
        cfg->iss_rotate = form_field(body, "issrot", val, sizeof(val)) ? 1 : 0;
        cfg->al_show = form_field(body, "alshow", val, sizeof(val)) ? 1 : 0;
        cfg->al_rotate = form_field(body, "alrot", val, sizeof(val)) ? 1 : 0;
        if (form_field(body, "picok", val, sizeof(val))) {
            cfg->pic_show = form_field(body, "picshow", val, sizeof(val)) ? 1 : 0;
            cfg->pic_rotate = form_field(body, "picrot", val, sizeof(val)) ? 1 : 0;
        } else if (form_field(body, "picnc", val, sizeof(val))) { /* no card: only turned off */
            cfg->pic_show = cfg->pic_show && form_field(body, "picshow", val, sizeof(val));
            cfg->pic_rotate = cfg->pic_rotate && form_field(body, "picrot", val, sizeof(val));
        }
        if (form_field(body, "picok", val, sizeof(val)) || form_field(body, "picnc", val, sizeof(val))) {
            cfg->share_dl = form_field(body, "shdl", val, sizeof(val)) ? 1 : 0;
            char typed[2 * SHARE_GROUPS_MAX];
            form_field(body, "shgrp", typed, sizeof(typed));
            char nick[2 * SHARE_NICK_MAX];
            nick[0] = '\0';
            form_field(body, "shnick", nick, sizeof(nick));
            share_nick_clean(nick, cfg->share_nick, sizeof(cfg->share_nick));
            if (!share_groups_clean(typed, cfg->share_groups, sizeof(cfg->share_groups))) {
                httpd_resp_set_type(req, "text/html");
                httpd_resp_set_status(req, "400 Bad Request");
                return httpd_resp_sendstr(req, "<meta charset=utf-8><p>Ugyldige grupper for delte bilder: et "
                                               "gruppenavn kan bare ha a-z, tall, - og _, og gruppene skilles "
                                               "med komma.<p><a href=/oppsett>Tilbake</a>");
            }
        }
        if (form_field(body, "picsec", val, sizeof(val))) {
            static const uint16_t secs[] = APP_CONFIG_PIC_SECS;
            for (size_t k = 0; k < sizeof(secs) / sizeof(secs[0]); k++) {
                if (atoi(val) == secs[k]) {
                    cfg->pic_secs = secs[k];
                }
            }
        }
        if (form_field(body, "soroom", cfg->so_room, sizeof(cfg->so_room))) {
            /* Without the spaces around it, as the rooms are named. */
            char *r = cfg->so_room;
            const size_t lead = strspn(r, " ");
            memmove(r, r + lead, strlen(r + lead) + 1);
            for (size_t n = strlen(r); n > 0 && r[n - 1] == ' '; n--) {
                r[n - 1] = '\0';
            }
        }
        if (form_field(body, "sorads", val, sizeof(val))) {
            /* Only from a page that had the channels: the ticked ones, in
             * the list's order, as many as the picker has tiles for. */
            int count = 0, chosen = 0;
            const sonos_radio_t *radios = sonos_radios(&count);
            char *r = cfg->so_radios;
            r[0] = '\0';
            for (int i = 0; i < count && chosen < APP_CONFIG_SONOS_RADIOS_SHOWN; i++) {
                char key[24];
                snprintf(key, sizeof(key), "sr_%s", radios[i].key);
                const size_t used = strlen(r);
                if (form_field(body, key, val, sizeof(val)) &&
                    used + strlen(radios[i].key) + 2 <= sizeof(cfg->so_radios)) {
                    snprintf(r + used, sizeof(cfg->so_radios) - used, "%s%s", used ? "," : "", radios[i].key);
                    chosen++;
                }
            }
        }
        char spid[48];
        if (form_field(body, "spid", spid, sizeof(spid))) {
            /* Pasted with spaces around it, perhaps; one that isn't a client
             * ID (the page's script says so first) is left as it was. */
            char *id = spid;
            while (*id == ' ') {
                id++;
            }
            id[strcspn(id, " ")] = '\0';
            if (app_config_spotify_id_valid(id)) {
                snprintf(cfg->sp_client_id, sizeof(cfg->sp_client_id), "%.32s", id);
            }
        }
        /* The temperature offset: from a thermometer's reading now, if one
         * was typed in, else as given. A reading that isn't a room's
         * temperature, or with no chip reading yet, leaves the offset as it
         * was (the page's script says so first); so does one out of range.
         * The indoor temperature is only turned on with such a reading: the
         * chip alone reads some 15 degrees too warm. */
        char deg[16];
        int dc;
        float raw;
        bool calibrated = false;
        if (form_field(body, "tempref", deg, sizeof(deg)) && deg[strspn(deg, " ")]) {
            int16_t off;
            if (form_tenths(deg, &dc) && chip_temp_raw(&raw) &&
                app_config_temp_offset_from(dc, (int)lroundf(raw * 10.0f), &off)) {
                cfg->temp_offset_dc = off;
                calibrated = true;
            }
        } else if (form_field(body, "tempoff", deg, sizeof(deg)) && form_tenths(deg, &dc) &&
                   dc >= -APP_CONFIG_TEMP_OFFSET_MAX && dc <= APP_CONFIG_TEMP_OFFSET_MAX) {
            cfg->temp_offset_dc = (int16_t)dc;
        }
        if (cfg->clk_in && !in_was && !calibrated) {
            cfg->clk_in = 0;
        }
        if (form_field(body, "satzoom", val, sizeof(val)) && (val[0] == '2' || val[0] == '3') && val[1] == '\0') {
            cfg->sat_zoom = (uint8_t)(val[0] - '0');
        }
        cfg->auto_night_pause = form_field(body, "autonight", val, sizeof(val)) ? 1 : 0;
    }
    for (int i = 0; i < APP_ROT_PLANS; i++) {
        app_rot_plan_t *r = &cfg->rot_plan[i];
        char name[12], t[8];
        int m;
        snprintf(name, sizeof(name), "rp%dfrom", i);
        if (!form_field(body, name, t, sizeof(t))) {
            continue; /* a form without them */
        }
        if ((m = form_hhmm(t)) >= 0) {
            r->from = (uint16_t)m;
        }
        snprintf(name, sizeof(name), "rp%dto", i);
        if (form_field(body, name, t, sizeof(t)) && (m = form_hhmm(t)) >= 0) {
            r->to = (uint16_t)m;
        }
        snprintf(name, sizeof(name), "rp%don", i);
        r->on = form_field(body, name, val, sizeof(val)) ? 1 : 0;
        snprintf(name, sizeof(name), "rp%dwd", i);
        r->workdays = form_field(body, name, val, sizeof(val)) ? 1 : 0;
        r->kinds = 0;
        for (int k = 0; k < STOP_KINDS; k++) {
            snprintf(name, sizeof(name), "rp%dk%d", i, k);
            r->kinds |= form_field(body, name, val, sizeof(val)) ? 1u << k : 0;
        }
    }
    /* The display's name: made into a host name; blank keeps the old one. */
    char devname[APP_CONFIG_DEVNAME_MAX * 2];
    if (form_field(body, "devname", devname, sizeof(devname))) {
        char host[APP_CONFIG_DEVNAME_MAX];
        app_config_hostname(devname, host, sizeof(host));
        if (host[0]) {
            snprintf(cfg->device_name, sizeof(cfg->device_name), "%s", host);
        }
    }
    /* Firmware updates: the address is always sent, the checkbox only when
     * ticked. Blank turns checking off; anything but an http(s) address is
     * refused. */
    char url[APP_CONFIG_OTA_URL_MAX];
    if (form_field(body, "otaurl", url, sizeof(url))) {
        char val[4];
        cfg->ota_auto = form_field(body, "otaauto", val, sizeof(val)) ? 1 : 0;
        cfg->screen_ctl = form_field(body, "scrctl", val, sizeof(val)) ? 1 : 0; /* in the same section */
        cfg->nav_page = form_field(body, "navpage", val, sizeof(val)) ? 1 : 0;
        cfg->swipe_nav = form_field(body, "swipenav", val, sizeof(val)) ? 1 : 0;
        cfg->nav_ip = form_field(body, "ovip", val, sizeof(val)) ? 1 : 0;
        cfg->nav_qr = form_field(body, "ovqr", val, sizeof(val)) ? 1 : 0;
        char hhmm[8];
        int m;
        if (form_field(body, "otaat", hhmm, sizeof(hhmm)) && (m = form_hhmm(hhmm)) >= 0) {
            cfg->ota_at = (uint16_t)m;
        }
        if (form_field(body, "otaevery", val, sizeof(val))) {
            long v = strtol(val, NULL, 10);
            if (v >= APP_CONFIG_OTA_EVERY_H_MIN && v <= APP_CONFIG_OTA_EVERY_H_MAX) {
                cfg->ota_every_h = (uint8_t)v;
            }
        }
        if (app_config_ota_url_valid(url)) {
            snprintf(cfg->ota_url, sizeof(cfg->ota_url), "%s", url);
        }
    }
    /* Likewise a blank secret keeps the saved one, unless the ID is gone. */
    form_field(body, "aisid", cfg->ais_client_id, sizeof(cfg->ais_client_id));
    char secret[sizeof(cfg->ais_client_secret)];
    if (form_field(body, "aissec", secret, sizeof(secret)) && secret[0] != '\0') {
        snprintf(cfg->ais_client_secret, sizeof(cfg->ais_client_secret), "%s", secret);
    } else if (cfg->ais_client_id[0] == '\0') {
        cfg->ais_client_secret[0] = '\0';
    }
    if (form_field(body, "yremail", cfg->yr_email, sizeof(cfg->yr_email)) &&
        !app_config_email_valid(cfg->yr_email)) {
        cfg->yr_email[0] = '\0'; /* blank or malformed: fall back to the default */
    }
    /* The calendar: its address fields are always sent, the checkboxes
     * only when ticked. A blank address keeps the saved one. */
    char *cal = malloc(APP_CONFIG_CAL_URL_MAX);
    if (cal == NULL) {
        return httpd_resp_send_500(req);
    }
    if (form_field(body, "calurl0", cal, APP_CONFIG_CAL_URL_MAX)) {
        char val[4];
        cfg->cal_show = form_field(body, "calshow", val, sizeof(val)) ? 1 : 0;
        cfg->cal_rotate = form_field(body, "calrot", val, sizeof(val)) ? 1 : 0;
        for (int i = 0; i < APP_CONFIG_CAL_FEEDS; i++) {
            char key[] = "calurl0", off[] = "caloff0";
            key[6] = off[6] = (char)('0' + i);
            if (form_field(body, off, val, sizeof(val))) {
                cfg->cal_url[i][0] = '\0';
            } else if (form_field(body, key, cal, APP_CONFIG_CAL_URL_MAX) && cal[0] != '\0') {
                if (!app_config_cal_url_valid(cal)) {
                    free(cal);
                    httpd_resp_set_type(req, "text/html");
                    httpd_resp_set_status(req, "400 Bad Request");
                    return httpd_resp_sendstr(req, "<meta charset=utf-8><p>Ugyldig kalenderadresse: den m&aring; "
                                                   "begynne med https://, http:// eller webcal://."
                                                   "<p><a href=/oppsett>Tilbake</a>");
                }
                snprintf(cfg->cal_url[i], sizeof(cfg->cal_url[i]), "%s", cal);
            }
        }
    }
    free(cal);

    httpd_resp_set_type(req, "text/html");
    if (cfg->wifi_ssid[0] == '\0') {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req,
            "<meta charset=utf-8><p>Ugyldig: et WiFi-nett m&aring; oppgis."
            "<p><a href=/oppsett>Tilbake</a>");
    }

    /* Collect the numbered location blocks (name0/lat0/lon0, ...). A block
     * with all three fields empty is skipped; the rest are compacted so the
     * stored list has no gaps. */
    app_location_t locs[APP_CONFIG_MAX_LOCATIONS] = { 0 };
    uint16_t show[APP_CONFIG_MAX_LOCATIONS] = { 0 }; /* compacted like the locations */
    uint16_t auto_show[APP_CONFIG_MAX_LOCATIONS] = { 0 };
    uint16_t radar_km[APP_CONFIG_MAX_LOCATIONS] = { 0 };
    uint16_t ship_km[APP_CONFIG_MAX_LOCATIONS] = { 0 };
    uint16_t ship_min_len[APP_CONFIG_MAX_LOCATIONS] = { 0 };
    uint16_t ship_near_km[APP_CONFIG_MAX_LOCATIONS] = { 0 };
    uint16_t ship_near_len[APP_CONFIG_MAX_LOCATIONS] = { 0 };
    uint16_t rain_km[APP_CONFIG_MAX_LOCATIONS] = { 0 };
    uint16_t road_km[APP_CONFIG_MAX_LOCATIONS] = { 0 };
    char road_cam[APP_CONFIG_MAX_LOCATIONS][APP_CONFIG_ROAD_CAM_MAX] = { 0 };
    char (*road_more)[APP_CONFIG_ROAD_MORE_MAX] = calloc(APP_CONFIG_MAX_LOCATIONS, APP_CONFIG_ROAD_MORE_MAX);
    char (*deps)[APP_CONFIG_DEPARTURES_MAX] = calloc(APP_CONFIG_MAX_LOCATIONS, APP_CONFIG_DEPARTURES_MAX);
    char (*road_rts)[APP_CONFIG_ROAD_ROUTES_MAX] = calloc(APP_CONFIG_MAX_LOCATIONS, APP_CONFIG_ROAD_ROUTES_MAX);
    app_location_t *ship_at = calloc(APP_CONFIG_MAX_LOCATIONS, sizeof(*ship_at));
    if (deps == NULL || ship_at == NULL || road_rts == NULL || road_more == NULL) {
        free(road_more);
        free(deps);
        free(ship_at);
        free(road_rts);
        return httpd_resp_send_500(req);
    }
    /* The clock's outdoor temperature: a location by its place in the form
     * (-1 none), followed through the compacting below. */
    char clkout[8];
    const bool clkout_sent = form_field(body, "clkout", clkout, sizeof(clkout));
    const int clkout_form = (clkout_sent && clkout[0]) ? atoi(clkout) : -1;
    uint8_t clk_out = 0;
    /* Likewise the location marked on the ISS map. */
    char issloc[8];
    const bool issloc_sent = form_field(body, "issloc", issloc, sizeof(issloc));
    const int issloc_form = (issloc_sent && issloc[0]) ? atoi(issloc) : -1;
    uint8_t iss_loc = 0;
    int n = 0;
    for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
        char key[16];
        char name[APP_CONFIG_NAME_MAX];
        char lat[APP_CONFIG_COORD_MAX];
        char lon[APP_CONFIG_COORD_MAX];

        snprintf(key, sizeof(key), "name%d", i);
        form_field(body, key, name, sizeof(name));
        snprintf(key, sizeof(key), "lat%d", i);
        form_field(body, key, lat, sizeof(lat));
        snprintf(key, sizeof(key), "lon%d", i);
        form_field(body, key, lon, sizeof(lon));

        if (name[0] == '\0' && lat[0] == '\0' && lon[0] == '\0') {
            continue;
        }
        if (!app_config_coord_valid(lat, true) || !app_config_coord_valid(lon, false)) {
            free(deps);
            free(ship_at);
            free(road_more);
            free(road_rts);
            httpd_resp_set_status(req, "400 Bad Request");
            return httpd_resp_sendstr(req,
                "<meta charset=utf-8><p>Ugyldig: hvert sted m&aring; ha en "
                "breddegrad innenfor &plusmn;90 og en lengdegrad innenfor &plusmn;180."
                "<p><a href=/oppsett>Tilbake</a>");
        }
        if (name[0] == '\0') {
            snprintf(name, sizeof(name), "Sted %d", n + 1);
        }
        if (i == clkout_form) {
            clk_out = (uint8_t)(n + 1);
        }
        if (i == issloc_form) {
            iss_loc = (uint8_t)(n + 1);
        }
        snprintf(locs[n].name, sizeof(locs[n].name), "%s", name);
        snprintf(locs[n].lat, sizeof(locs[n].lat), "%s", lat);
        snprintf(locs[n].lon, sizeof(locs[n].lon), "%s", lon);

        /* Which screens (checkboxes: only ticked ones are sent) and the
         * ranges; nothing ticked or out of range falls back to weather / the
         * default range. */
        char val[8];
        uint16_t sh = 0;
        snprintf(key, sizeof(key), "wx%d", i);
        sh |= form_field(body, key, val, sizeof(val)) ? APP_SHOW_WEATHER : 0;
        snprintf(key, sizeof(key), "ac%d", i);
        sh |= form_field(body, key, val, sizeof(val)) ? APP_SHOW_RADAR : 0;
        snprintf(key, sizeof(key), "sh%d", i);
        sh |= form_field(body, key, val, sizeof(val)) ? APP_SHOW_SHIPS : 0;
        snprintf(key, sizeof(key), "rn%d", i);
        sh |= form_field(body, key, val, sizeof(val)) ? APP_SHOW_RAIN : 0;
        snprintf(key, sizeof(key), "dp%d", i);
        sh |= form_field(body, key, val, sizeof(val)) ? APP_SHOW_DEPARTURES : 0;
        snprintf(key, sizeof(key), "uk%d", i);
        sh |= form_field(body, key, val, sizeof(val)) ? APP_SHOW_WEEK : 0;
        snprintf(key, sizeof(key), "lq%d", i);
        sh |= form_field(body, key, val, sizeof(val)) ? APP_SHOW_AIR : 0;
        snprintf(key, sizeof(key), "td%d", i);
        sh |= form_field(body, key, val, sizeof(val)) ? APP_SHOW_TIDE : 0;
        snprintf(key, sizeof(key), "sat%d", i);
        sh |= form_field(body, key, val, sizeof(val)) ? APP_SHOW_SAT : 0;
        snprintf(key, sizeof(key), "rd%d", i);
        sh |= form_field(body, key, val, sizeof(val)) ? APP_SHOW_ROAD : 0;
        snprintf(key, sizeof(key), "nl%d", i);
        sh |= form_field(body, key, val, sizeof(val)) ? APP_SHOW_AURORA : 0;
        snprintf(key, sizeof(key), "dep%d", i);
        form_field(body, key, deps[n], APP_CONFIG_DEPARTURES_MAX);
        show[n] = sh ? sh : APP_SHOW_WEATHER;
        static const struct { const char *key; uint16_t bit; } rot[] = {
            { "aw%d", APP_SHOW_WEATHER }, { "aa%d", APP_SHOW_RADAR }, { "as%d", APP_SHOW_SHIPS },
            { "ar%d", APP_SHOW_RAIN }, { "ad%d", APP_SHOW_DEPARTURES }, { "al%d", APP_SHOW_AIR }, { "au%d", APP_SHOW_WEEK },
            { "at%d", APP_SHOW_TIDE }, { "asat%d", APP_SHOW_SAT }, { "ard%d", APP_SHOW_ROAD },
            { "anl%d", APP_SHOW_AURORA },
        };
        for (int r = 0; r < (int)(sizeof(rot) / sizeof(rot[0])); r++) {
            snprintf(key, sizeof(key), rot[r].key, i);
            auto_show[n] |= form_field(body, key, val, sizeof(val)) ? rot[r].bit : 0;
        }
        snprintf(key, sizeof(key), "radarkm%d", i);
        long km = form_field(body, key, val, sizeof(val)) ? strtol(val, NULL, 10) : 0;
        radar_km[n] = (km >= APP_CONFIG_RADAR_KM_MIN && km <= APP_CONFIG_RADAR_KM_MAX)
                          ? (uint16_t)km : APP_CONFIG_RADAR_KM_DEFAULT;
        snprintf(key, sizeof(key), "shipkm%d", i);
        km = form_field(body, key, val, sizeof(val)) ? strtol(val, NULL, 10) : 0;
        ship_km[n] = (km >= APP_CONFIG_SHIP_KM_MIN && km <= APP_CONFIG_SHIP_KM_MAX)
                         ? (uint16_t)km : APP_CONFIG_SHIP_KM_DEFAULT;
        snprintf(key, sizeof(key), "shipminlen%d", i);
        long len = form_field(body, key, val, sizeof(val)) ? strtol(val, NULL, 10) : 0;
        ship_min_len[n] = (len > 0 && len <= APP_CONFIG_SHIP_MIN_LEN_MAX) ? (uint16_t)len : 0;
        snprintf(key, sizeof(key), "shipnearkm%d", i);
        km = form_field(body, key, val, sizeof(val)) ? strtol(val, NULL, 10) : 0;
        ship_near_km[n] = (km > 0 && km <= APP_CONFIG_SHIP_NEAR_KM_MAX) ? (uint16_t)km : 0;
        snprintf(key, sizeof(key), "shipnearlen%d", i);
        len = form_field(body, key, val, sizeof(val)) ? strtol(val, NULL, 10) : 0;
        ship_near_len[n] = (len > 0 && len <= APP_CONFIG_SHIP_MIN_LEN_MAX) ? (uint16_t)len : 0;
        /* The ships' own centre: kept only with valid coordinates, else
         * the ships are around the location itself. */
        snprintf(key, sizeof(key), "shipname%d", i);
        form_field(body, key, ship_at[n].name, sizeof(ship_at[n].name));
        snprintf(key, sizeof(key), "shiplat%d", i);
        form_field(body, key, ship_at[n].lat, sizeof(ship_at[n].lat));
        snprintf(key, sizeof(key), "shiplon%d", i);
        form_field(body, key, ship_at[n].lon, sizeof(ship_at[n].lon));
        if (!app_config_coord_valid(ship_at[n].lat, true) || !app_config_coord_valid(ship_at[n].lon, false)) {
            memset(&ship_at[n], 0, sizeof(ship_at[n]));
        }
        snprintf(key, sizeof(key), "rainkm%d", i);
        km = form_field(body, key, val, sizeof(val)) ? strtol(val, NULL, 10) : 0;
        rain_km[n] = (km >= APP_CONFIG_RAIN_KM_MIN && km <= APP_CONFIG_RAIN_KM_MAX)
                         ? (uint16_t)km : APP_CONFIG_RAIN_KM_DEFAULT;
        snprintf(key, sizeof(key), "roadkm%d", i);
        km = form_field(body, key, val, sizeof(val)) ? strtol(val, NULL, 10) : 0;
        road_km[n] = (km >= APP_CONFIG_ROAD_KM_MIN && km <= APP_CONFIG_ROAD_KM_MAX)
                         ? (uint16_t)km : APP_CONFIG_ROAD_KM_DEFAULT;
        snprintf(key, sizeof(key), "roadcam%d", i);
        char cams[APP_CONFIG_ROAD_CAM_MAX + APP_CONFIG_ROAD_MORE_MAX];
        if (!form_field(body, key, cams, sizeof(cams))) {
            cams[0] = '\0';
        }
        char *more = strchr(cams, ',');
        if (more != NULL) {
            *more++ = '\0';
            if (app_config_road_more_valid(more)) {
                snprintf(road_more[n], sizeof(road_more[n]), "%s", more);
            }
        }
        if (app_config_road_cam_valid(cams)) { /* else the nearest */
            snprintf(road_cam[n], sizeof(road_cam[n]), "%s", cams);
        }
        snprintf(key, sizeof(key), "roadrts%d", i);
        if (!form_field(body, key, road_rts[n], APP_CONFIG_ROAD_ROUTES_MAX) ||
            !app_config_road_routes_valid(road_rts[n])) {
            road_rts[n][0] = '\0'; /* the nearest */
        }
        n++;
    }

    if (n == 0) {
        /* Nothing entered - fall back to the compiled-in default location. */
        snprintf(locs[0].name, sizeof(locs[0].name), "%s", CONFIG_MULTIDISPLAY_LOCATION_NAME);
        snprintf(locs[0].lat, sizeof(locs[0].lat), "%s", CONFIG_MULTIDISPLAY_LATITUDE);
        snprintf(locs[0].lon, sizeof(locs[0].lon), "%s", CONFIG_MULTIDISPLAY_LONGITUDE);
        show[0] = APP_SHOW_WEATHER;
        radar_km[0] = APP_CONFIG_RADAR_KM_DEFAULT;
        ship_km[0] = APP_CONFIG_SHIP_KM_DEFAULT;
        rain_km[0] = APP_CONFIG_RAIN_KM_DEFAULT;
        road_km[0] = APP_CONFIG_ROAD_KM_DEFAULT;
        n = 1;
    }

    memcpy(cfg->locations, locs, sizeof(cfg->locations));
    cfg->location_count = (uint8_t)n;
    if (clkout_sent) {
        cfg->clk_out = clk_out;
    } else if (cfg->clk_out > n) {
        cfg->clk_out = 1; /* a form without the clock (the setup portal) */
    }
    if (issloc_sent) {
        cfg->iss_loc = iss_loc;
    } else if (cfg->iss_loc > n) {
        cfg->iss_loc = 1;
    }
    for (int i = 0; i < APP_CONFIG_MAX_LOCATIONS; i++) {
        cfg->show[i] = show[i] ? show[i] : APP_SHOW_WEATHER;
        cfg->auto_show[i] = auto_show[i];
        cfg->radar_km[i] = radar_km[i] ? radar_km[i] : APP_CONFIG_RADAR_KM_DEFAULT;
        cfg->ship_km[i] = ship_km[i] ? ship_km[i] : APP_CONFIG_SHIP_KM_DEFAULT;
        cfg->ship_min_len_m[i] = ship_min_len[i];
        cfg->ship_near_km[i] = ship_near_km[i];
        cfg->ship_near_min_len_m[i] = ship_near_len[i];
        cfg->rain_km[i] = rain_km[i] ? rain_km[i] : APP_CONFIG_RAIN_KM_DEFAULT;
        cfg->road_km[i] = road_km[i] ? road_km[i] : APP_CONFIG_ROAD_KM_DEFAULT;
    }
    memcpy(cfg->road_cam, road_cam, sizeof(cfg->road_cam));
    memcpy(cfg->road_more, road_more, sizeof(cfg->road_more));
    memcpy(cfg->road_routes, road_rts, sizeof(cfg->road_routes));
    memcpy(cfg->departures, deps, sizeof(cfg->departures));
    memcpy(cfg->ship_at, ship_at, sizeof(cfg->ship_at));
    free(deps);
    free(ship_at);
    free(road_rts);
    free(road_more);

    if (app_config_save(cfg) != ESP_OK) {
        return httpd_resp_send_500(req);
    }

    httpd_resp_sendstr(req,
        "<!doctype html><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        "<p style='font-family:system-ui;max-width:24rem;margin:3rem auto;text-align:center'>"
        "Lagret. Starter p&aring; nytt&hellip;"
        "<p style='font-family:system-ui;text-align:center'>"
        "<a href=/oppsett>Tilbake til oppsettsiden</a></p>");
    xTaskCreatePinnedToCore(reboot_task, "reboot", REBOOT_TASK_STACK, NULL, 5, NULL, 0);
    return ESP_OK;
}

/* The app_config_t goes on the heap: it's a couple of KB with the departure
 * selections, too much for the httpd task's stack next to everything else. */
static esp_err_t save_form(httpd_req_t *req, const char *body)
{
    app_config_t *cfg = malloc(sizeof(*cfg));
    if (cfg == NULL) {
        return httpd_resp_send_500(req);
    }
    esp_err_t err = save_form_into(req, body, cfg);
    free(cfg);
    return err;
}

/* GET /config.json: the settings as a backup file, without the WiFi network
 * and the secrets - or, with ?hemmeligheter=1, with the WiFi and the
 * BarentsWatch secret (app_config_json.c). */
static esp_err_t h_config_get(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    app_config_t *cfg = malloc(sizeof(*cfg));
    if (cfg == NULL) {
        return httpd_resp_send_500(req);
    }
    char q[32], val[4];
    const bool secrets = httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
                         httpd_query_key_value(q, "hemmeligheter", val, sizeof(val)) == ESP_OK &&
                         strcmp(val, "1") == 0;
    /* The portal's network is open to anyone nearby: the home WiFi's
     * password only to one who held BOOT at power-on. */
    if (secrets && s_portal && !s_auth_bypass) {
        free(cfg);
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_sendstr(req, "Hemmelighetene hentes ikke over oppsettnettet. Hold BOOT inne mens "
                                       "skjermen sl\xC3\xA5s p\xC3\xA5, eller hent dem p\xC3\xA5 hjemmenettet.");
    }
    app_config_load(cfg);
    /* The display's own events go with them, read from NVS. */
    own_event_t *ev = heap_caps_malloc(OWN_MAX * sizeof(own_event_t), MALLOC_CAP_SPIRAM);
    alarm_t al[ALARM_MAX];
    const int n_al = alarm_load(al);
    char *json = ev != NULL ? app_config_to_json_alarms(cfg, secrets, ev, own_load(ev), al, n_al) : NULL;
    free(ev);
    free(cfg);
    if (json == NULL) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"vaertavla-innstillinger.json\"");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, json);
    cJSON_free(json);
    return err;
}

/* Whether the backup's alarms all name a channel this firmware has: one
 * that doesn't would never ring. */
static bool alarm_radios_known(const alarm_t *al, int n, char *why, size_t len)
{
    int count = 0;
    const sonos_radio_t *radios = sonos_radios(&count);
    for (int i = 0; i < n; i++) {
        bool found = false;
        for (int k = 0; k < count && !found; k++) {
            found = strcmp(radios[k].key, al[i].radio) == 0;
        }
        if (!found) {
            snprintf(why, len, "Alarm %d i filen har en radiokanal skjermen ikke kjenner (%.24s).", i + 1,
                     al[i].radio);
            return false;
        }
    }
    return true;
}

/* A backup with settings for five locations and 100 events (about 25 KB). */
#define BACKUP_BODY_MAX (64 * 1024)

/* POST /config.json: restore such a backup over the current settings (the
 * WiFi and secrets stay unless it has them), save and restart. */
static esp_err_t h_config_put(httpd_req_t *req)
{
    if (!authorized(req) || !same_origin(req)) {
        return ESP_OK;
    }
    if (req->content_len <= 0 || req->content_len >= BACKUP_BODY_MAX) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Filen er tom eller for stor.");
    }
    char *body = heap_caps_malloc(BACKUP_BODY_MAX, MALLOC_CAP_SPIRAM);
    app_config_t *cfg = malloc(sizeof(*cfg));
    own_event_t *ev = heap_caps_malloc(OWN_MAX * sizeof(own_event_t), MALLOC_CAP_SPIRAM);
    if (body == NULL || cfg == NULL || ev == NULL) {
        free(body);
        free(cfg);
        free(ev);
        return httpd_resp_send_500(req);
    }
    int total = 0;
    while (total < req->content_len) {
        int r = httpd_req_recv(req, body + total, req->content_len - total);
        if (r <= 0) {
            free(body);
            free(cfg);
            free(ev);
            return httpd_resp_send_500(req);
        }
        total += r;
    }
    body[total] = '\0';
    app_config_load(cfg);
    char why[96];
    int n_ev = -1;
    alarm_t al[ALARM_MAX];
    int n_al = -2;
    bool ok = app_config_from_json(body, cfg, ev, &n_ev, why, sizeof(why)) &&
              (n_al = app_config_alarms_from_json(body, al, why, sizeof(why))) != -1 &&
              alarm_radios_known(al, n_al, why, sizeof(why)) && app_config_save(cfg) == ESP_OK;
    /* An older backup without them keeps the events there are. */
    if (ok && n_ev >= 0 && own_save(ev, n_ev) != ESP_OK) {
        snprintf(why, sizeof(why), "Innstillingene er lagret, men ikke hendelsene.");
        ok = false;
    }
    if (ok && n_al >= 0 && alarm_save(al, n_al) != ESP_OK) {
        snprintf(why, sizeof(why), "Innstillingene er lagret, men ikke alarmene.");
        ok = false;
    }
    free(body);
    free(cfg);
    free(ev);
    if (!ok) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, why);
    }
    ESP_LOGI(TAG, "Settings restored from a backup - restarting");
    httpd_resp_sendstr(req, "Innstillingene er gjenopprettet. Starter p\xC3\xA5 nytt...");
    xTaskCreatePinnedToCore(reboot_task, "reboot", REBOOT_TASK_STACK, NULL, 5, NULL, 0);
    return ESP_OK;
}

/* An embedded text file (EMBED_TXTFILES in main/CMakeLists.txt). */
static esp_err_t send_asset(httpd_req_t *req, const char *type, const char *text)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    httpd_resp_set_type(req, type);
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_sendstr(req, text);
}

/* The departure picker (components/setup_departures.js). */
static esp_err_t h_dep_js(httpd_req_t *req)
{
    extern const char dep_js_start[] asm("_binary_setup_departures_js_start");
    return send_asset(req, "text/javascript", dep_js_start);
}

/* The setup page's look and behaviour (components/setup_page.css/.js). */
static esp_err_t h_setup_css(httpd_req_t *req)
{
    /* Without the password: the login form uses it, and it is no secret. */
    extern const char css_start[] asm("_binary_setup_page_css_start");
    httpd_resp_set_type(req, "text/css");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_sendstr(req, css_start);
}

/* The navigation page's behaviour (components/nav_page.js). */
static esp_err_t h_nav_js(httpd_req_t *req)
{
    extern const char nav_js_start[] asm("_binary_nav_page_js_start");
    return send_asset(req, "text/javascript", nav_js_start);
}

static esp_err_t h_setup_js(httpd_req_t *req)
{
    extern const char js_start[] asm("_binary_setup_page_js_start");
    return send_asset(req, "text/javascript", js_start);
}

/* Any other GET (captive-portal probes: /generate_204, /hotspot-detect.html,
 * ...) just gets the page at /. */
static esp_err_t h_catchall(httpd_req_t *req)
{
    return h_root(req);
}

/* Registering a handler, done on the web server's own task: the server
 * walks its table for every request, and ESP-IDF's register and
 * unregister take no lock, so one done from another task while a request
 * comes in (a nav tab polling, a speaker's NOTIFY just after a restart)
 * could find a half-made entry. */
typedef struct {
    const httpd_uri_t *uri;
    bool before_catchall; /* a GET: ahead of the catch-all, which must match last */
    esp_err_t err;
    SemaphoreHandle_t done;
} add_job_t;

static void add_work(void *arg)
{
    add_job_t *j = arg;
    const httpd_uri_t catchall = { .uri = "/*", .method = HTTP_GET, .handler = h_catchall };
    if (j->before_catchall) {
        httpd_unregister_uri_handler(s_httpd, catchall.uri, catchall.method);
    }
    j->err = httpd_register_uri_handler(s_httpd, j->uri);
    if (j->before_catchall) {
        httpd_register_uri_handler(s_httpd, &catchall);
    }
    xSemaphoreGive(j->done);
}

static esp_err_t add_handler(const httpd_uri_t *uri, bool before_catchall)
{
    if (s_httpd == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    add_job_t j = { .uri = uri, .before_catchall = before_catchall, .done = xSemaphoreCreateBinary() };
    if (j.done == NULL) {
        return ESP_ERR_NO_MEM;
    }
    j.err = httpd_queue_work(s_httpd, add_work, &j);
    if (j.err == ESP_OK) {
        xSemaphoreTake(j.done, portMAX_DELAY);
    }
    vSemaphoreDelete(j.done);
    if (j.err != ESP_OK) {
        ESP_LOGE(TAG, "Couldn't add %s: %s", uri->uri, esp_err_to_name(j.err));
    }
    return j.err;
}

static void start_web_server(void)
{
    if (s_httpd) {
        return;
    }
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    /* The POST body and the app_config_t are on the heap (see h_save). */
    config.stack_size = 7168; /* 1.9 KB left at worst in 1.46; 1.47 adds PBKDF2 */
    /* The stack stays in internal RAM (the default task_caps): the update
     * and restore handlers call the OTA functions, which memory-map flash
     * and assert on a PSRAM stack (see main.c, yr_weather). */
    config.max_uri_handlers = 56; /* room for a few more than are registered */
    config.max_resp_headers = 14; /* host_ok sets 3, twice for a POST; the rest the handlers' */
    config.lru_purge_enable = true;
    config.uri_match_fn = httpd_uri_match_wildcard;
    /* lwIP has 16 sockets (sdkconfig); the server takes these and 3 of its
     * own, leaving the rest for the fetches. A browser that leaves without
     * closing (a phone gone from the WiFi) is found by TCP keep-alive. */
    config.max_open_sockets = 5;
    config.keep_alive_enable = true;
    config.keep_alive_idle = 30;
    config.keep_alive_interval = 5;
    config.keep_alive_count = 3;

    if (httpd_start(&s_httpd, &config) != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed");
        s_httpd = NULL;
        return;
    }
    static const httpd_uri_t own[] = {
        { .uri = "/save", .method = HTTP_POST, .handler = h_save },
        { .uri = "/ota", .method = HTTP_POST, .handler = h_ota },
        { .uri = "/scan", .method = HTTP_GET, .handler = h_scan },
        { .uri = "/dep.js", .method = HTTP_GET, .handler = h_dep_js },
        { .uri = "/setup.css", .method = HTTP_GET, .handler = h_setup_css },
        { .uri = "/setup.js", .method = HTTP_GET, .handler = h_setup_js },
        { .uri = "/config.json", .method = HTTP_GET, .handler = h_config_get },
        { .uri = "/config.json", .method = HTTP_POST, .handler = h_config_put },
        { .uri = "/nav.js", .method = HTTP_GET, .handler = h_nav_js },
        { .uri = "/oppsett", .method = HTTP_GET, .handler = h_setup },
        { .uri = "/login", .method = HTTP_POST, .handler = h_login },
        { .uri = "/logout", .method = HTTP_POST, .handler = h_logout },
        { .uri = "/", .method = HTTP_GET, .handler = h_root },
        { .uri = "/*", .method = HTTP_GET, .handler = h_catchall },
    };
    for (size_t i = 0; i < sizeof(own) / sizeof(own[0]); i++) {
        add_handler(&own[i], false);
    }
}

/* An added handler, behind the same password as the setup page. */
static esp_err_t h_added(httpd_req_t *req)
{
    if (!authorized(req) || (req->method == HTTP_POST && !same_origin(req))) {
        return ESP_OK;
    }
    esp_err_t (*handler)(httpd_req_t *) = req->user_ctx;
    return handler(req);
}

esp_err_t wifi_provision_add_get_handler(const char *uri, esp_err_t (*handler)(httpd_req_t *req))
{
    return add_handler(&(httpd_uri_t){ .uri = uri, .method = HTTP_GET, .handler = h_added, .user_ctx = handler },
                       true);
}

/* An added page: as h_added, but without the password the login form,
 * back to the page after. */
static esp_err_t h_added_page(httpd_req_t *req)
{
    if (!page_authorized(req)) {
        return ESP_OK;
    }
    esp_err_t (*handler)(httpd_req_t *) = req->user_ctx;
    return handler(req);
}

esp_err_t wifi_provision_add_page_handler(const char *uri, esp_err_t (*handler)(httpd_req_t *req))
{
    return add_handler(
        &(httpd_uri_t){ .uri = uri, .method = HTTP_GET, .handler = h_added_page, .user_ctx = handler }, true);
}

const char *wifi_provision_page_head(void)
{
    return PAGE_HEAD;
}

/* Like h_added without the password: only the Host is checked. */
static esp_err_t h_added_open(httpd_req_t *req)
{
    if (!host_ok(req)) {
        return ESP_OK;
    }
    esp_err_t (*handler)(httpd_req_t *) = req->user_ctx;
    return handler(req);
}

esp_err_t wifi_provision_add_open_get_handler(const char *uri, esp_err_t (*handler)(httpd_req_t *req))
{
    return add_handler(
        &(httpd_uri_t){ .uri = uri, .method = HTTP_GET, .handler = h_added_open, .user_ctx = handler }, true);
}

esp_err_t wifi_provision_add_open_handler(const char *uri, httpd_method_t method,
                                          esp_err_t (*handler)(httpd_req_t *req))
{
    return add_handler(
        &(httpd_uri_t){ .uri = uri, .method = method, .handler = h_added_open, .user_ctx = handler }, false);
}

esp_err_t wifi_provision_add_post_handler(const char *uri, esp_err_t (*handler)(httpd_req_t *req))
{
    return add_handler(&(httpd_uri_t){ .uri = uri, .method = HTTP_POST, .handler = h_added, .user_ctx = handler },
                       false);
}

/* --------------------------------------------------------------------------
 * Captive-portal DNS: answer every A query with the portal IP
 * ------------------------------------------------------------------------ */

static void dns_task(void *arg)
{
    (void)arg;
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        vTaskDeleteWithCaps(NULL);
        return;
    }
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons(53),
    };
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(sock);
        vTaskDeleteWithCaps(NULL);
        return;
    }
    ip4_addr_t portal_ip;
    ip4addr_aton(PORTAL_AP_IP, &portal_ip);

    uint8_t pkt[512];
    while (1) {
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        int len = recvfrom(sock, pkt, sizeof(pkt), 0, (struct sockaddr *)&from, &flen);
        if (len < 12) {
            continue;
        }
        /* Turn the query into a response: QR=1, RA=1, one answer. */
        pkt[2] |= 0x80;
        pkt[3] = 0x80;
        pkt[6] = 0; pkt[7] = 1;   /* ANCOUNT = 1 */
        pkt[8] = 0; pkt[9] = 0;   /* NSCOUNT */
        pkt[10] = 0; pkt[11] = 0; /* ARCOUNT */
        if (len + 16 > (int)sizeof(pkt)) {
            continue;
        }
        uint8_t *a = pkt + len;
        *a++ = 0xC0; *a++ = 0x0C;              /* name -> pointer to the question */
        *a++ = 0x00; *a++ = 0x01;              /* type A */
        *a++ = 0x00; *a++ = 0x01;              /* class IN */
        *a++ = 0x00; *a++ = 0x00; *a++ = 0x00; *a++ = 0x3C; /* TTL 60 */
        *a++ = 0x00; *a++ = 0x04;              /* RDLENGTH */
        memcpy(a, &portal_ip.addr, 4);
        a += 4;
        sendto(sock, pkt, a - pkt, 0, (struct sockaddr *)&from, flen);
    }
}

/* --------------------------------------------------------------------------
 * WiFi
 * ------------------------------------------------------------------------ */

static void reconnect_timer_cb(void *arg)
{
    (void)arg;
    if (!s_stop_reconnect) {
        esp_wifi_connect();
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_sta_up = false;
        if (!s_stop_reconnect) {
            wifi_event_sta_disconnected_t *e = data;
            s_retries++;
            ESP_LOGW(TAG, "WiFi disconnected (reason %d), retrying (attempt %d)...",
                     e ? e->reason : -1, s_retries);
            /* Back off before trying again - most useful right after
             * power-on, when the AP itself may still be booting (e.g. after a
             * power outage) and every immediate retry fails the same way for
             * seconds at a time; also keeps a fast retry storm from adding to
             * the DRAM pressure already tight at boot. From a timer, not a
             * sleep here, which would hold up the shared event loop. */
            int shift = s_retries < 6 ? s_retries - 1 : 5;
            uint64_t delay_ms = (uint64_t)RECONNECT_FIRST_MS << shift;
            if (delay_ms > RECONNECT_MAX_MS) {
                delay_ms = RECONNECT_MAX_MS;
            }
            esp_timer_stop(s_reconnect_timer);
            esp_timer_start_once(s_reconnect_timer, delay_ms * 1000);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&e->ip_info.ip));
        snprintf(s_sta_ip, sizeof(s_sta_ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_retries = 0;
        s_sta_up = true;
        xEventGroupSetBits(s_events, BIT_CONNECTED);
    }
}

static bool boot_button_held(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BOOT_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
    /* debounce: require it low for ~150 ms */
    for (int i = 0; i < 15; i++) {
        if (gpio_get_level(BOOT_BUTTON_GPIO) != 0) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
}

static void (*s_before_connect)(void);

void wifi_provision_before_connect(void (*fn)(void))
{
    s_before_connect = fn;
}

static void net_common_init(void)
{
    s_events = xEventGroupCreate();
    const esp_timer_create_args_t rt = { .callback = reconnect_timer_cb, .name = "wifi_reconnect" };
    ESP_ERROR_CHECK(esp_timer_create(&rt, &s_reconnect_timer));

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&ic));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    uint8_t mac[6] = { 0 };
    esp_wifi_get_mac(WIFI_IF_AP, mac);
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "Værtavla-%02X%02X", mac[4], mac[5]);
    if (s_before_connect != NULL) {
        s_before_connect();
    }
}

static bool sta_try_connect(const app_config_t *cfg)
{
    s_stop_reconnect = false;
    s_retries = 0;
    xEventGroupClearBits(s_events, BIT_CONNECTED);

    wifi_config_t wc = { 0 }; /* zeroed, so a short copy is NUL-padded */
    memcpy(wc.sta.ssid, cfg->wifi_ssid,
           strnlen(cfg->wifi_ssid, sizeof(wc.sta.ssid)));
    memcpy(wc.sta.password, cfg->wifi_pass,
           strnlen(cfg->wifi_pass, sizeof(wc.sta.password)));
    wc.sta.threshold.authmode = cfg->wifi_pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    /* The strongest of the network's access points, not the first heard. */
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    /* The name the router lists it under (DHCP), like its .local name. */
    esp_netif_set_hostname(s_sta_netif, s_hostname);
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Connecting to the WiFi..."); /* not its name: the log goes with error reports */
    EventBits_t bits = xEventGroupWaitBits(s_events, BIT_CONNECTED, pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(STA_CONNECT_TIMEOUT_MS));
    if (bits & BIT_CONNECTED) {
        return true;
    }
    s_stop_reconnect = true;
    esp_wifi_disconnect();
    return false;
}

/* How often the portal tries the saved network again (see portal_run), and
 * how often at the most when someone stays on the portal's network. */
#define PORTAL_STA_RETRY_MS      60000
#define PORTAL_STA_RETRY_BUSY_MS (10 * 60000)

/* Run the setup portal until the form is saved (h_save reboots). With
 * `retry_sta` - a provisioned device whose network didn't answer, typically
 * because the router is still booting after a power cut - the saved network
 * is also tried again every PORTAL_STA_RETRY_MS, and the device restarts
 * into normal operation once it connects. Only every 10 minutes while
 * someone is on the portal's own network: a connect attempt hops channels
 * and would drop them, but a phone left on it mustn't keep the display
 * from its network for good. */
static void portal_run(bool retry_sta)
{
    s_portal = true;
    s_stop_reconnect = true;
    xEventGroupClearBits(s_events, BIT_CONNECTED);

    wifi_config_t ap = { 0 };
    snprintf((char *)ap.ap.ssid, sizeof(ap.ap.ssid), "%s", s_ap_ssid);
    ap.ap.ssid_len = strlen(s_ap_ssid);
    ap.ap.channel = 1;
    ap.ap.max_connection = 3;
    ap.ap.authmode = WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA)); /* STA up too, so /scan works */
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Setup portal: SSID '%s' -> http://%s/", s_ap_ssid, PORTAL_AP_IP);

    char msg[160];
    snprintf(msg, sizeof(msg), "Oppsett:\nKoble til WiFi \"%s\"\nog \xC3\xA5pne  http://%s%s", s_ap_ssid, PORTAL_AP_IP,
             retry_sta ? "\n\nPr\xC3\xB8ver lagret WiFi igjen hvert minutt" : "");
    status(msg);

    xTaskCreateWithCaps(dns_task, "captdns", 3072, NULL, 4, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    start_web_server();

    /* Otherwise nothing more to do here - h_save reboots the device once the
     * form is submitted. */
    TickType_t last_try = xTaskGetTickCount();
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (!retry_sta) {
            continue;
        }
        if (xEventGroupGetBits(s_events) & BIT_CONNECTED) {
            ESP_LOGI(TAG, "Saved network is back - restarting");
            status("WiFi tilkoblet \xE2\x80\x93 starter p\xC3\xA5 nytt...");
            vTaskDelay(pdMS_TO_TICKS(1000));
            restart_device();
        }
        wifi_sta_list_t clients;
        const bool busy = esp_wifi_ap_get_sta_list(&clients) == ESP_OK && clients.num > 0;
        if (xTaskGetTickCount() - last_try >= pdMS_TO_TICKS(busy ? PORTAL_STA_RETRY_BUSY_MS : PORTAL_STA_RETRY_MS)) {
            last_try = xTaskGetTickCount();
            ESP_LOGI(TAG, "Trying the saved network again...");
            esp_wifi_connect();
        }
    }
}

/* Announce the setup page as http://<name>.local/ on the home network, the
 * name set on the setup page (so several displays can share a network). */
static void mdns_announce(void)
{
    if (mdns_init() != ESP_OK) {
        ESP_LOGW(TAG, "mDNS didn't start");
        return;
    }
    char instance[48];
    snprintf(instance, sizeof(instance), "Værtavla %s", s_hostname);
    mdns_hostname_set(s_hostname);
    mdns_instance_name_set(instance);
    mdns_service_add(instance, "_http", "_tcp", 80, NULL, 0);
    ESP_LOGI(TAG, "Announced as %s.local", s_hostname);
}

esp_err_t wifi_provision_connect(const app_config_t *cfg, wifi_provision_status_fn status_fn)
{
    s_status = status_fn;

    net_common_init();

    bool force_portal = boot_button_held();
    snprintf(s_web_pass, sizeof(s_web_pass), "%s", cfg->web_pass);
    snprintf(s_hostname, sizeof(s_hostname), "%s", cfg->device_name);
    app_config_guide_url(cfg->ota_url, s_guide_url, sizeof(s_guide_url));
    app_config_report_url(cfg->ota_url, s_report_url, sizeof(s_report_url));
    s_auth_bypass = force_portal;
    if (force_portal) {
        ESP_LOGW(TAG, "BOOT held - forcing setup portal");
    }

    if (!force_portal && app_config_is_provisioned()) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Kobler til %s...", cfg->wifi_ssid);
        status(msg);
        if (sta_try_connect(cfg)) {
            status("");
            s_nav = cfg->nav_page;
            start_web_server(); /* reachable on the station IP for later edits */
            mdns_announce();
            return ESP_OK;
        }
        ESP_LOGW(TAG, "WiFi connect failed - opening setup portal");
        status("WiFi feilet \xE2\x80\x93 starter oppsett");
        esp_wifi_stop();
        portal_run(true); /* never returns */
    }

    portal_run(false); /* never returns */
    return ESP_OK;
}

bool wifi_provision_is_up(void)
{
    return s_sta_up;
}

const char *wifi_provision_get_ip(void)
{
    return s_sta_ip; /* "" until the station has an IP */
}
