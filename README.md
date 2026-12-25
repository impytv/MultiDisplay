| Supported Targets | ESP32-S3 |
| ----------------- | -------- |

# Værtavla

**Værtavla** is a wall display for the weather around the country, with
clocks, calendars, departures, radar and music alongside. It shows up under
that name on its WiFi setup network (`Værtavla-XXXX`), its web pages and the
update site. The project, the host name (`multidisplay.local`) and other
internal names are still MultiDisplay, so existing displays and saved
settings keep working.

Coded with Claude based on the LVGL9 Adapter Demo.

This project targets the Waveshare `ESP32-S3-Touch-LCD-4.3B` board and runs the official
`lv_demo_widgets()` demo with:

- `LVGL 9`
- `espressif/esp_lvgl_adapter`
- RGB panel output
- GT911 touch input

The Waveshare `ESP32-S3-Touch-LCD-7` is also supported with no code changes: it shares the
same 800x480 RGB timing, GPIO pinout, CH422G backlight/reset expander and GT911 touch wiring
as the 4.3B (confirmed against Waveshare's own [ESP-IDF LVGL9 example](https://github.com/waveshareteam/ESP32-S3-Touch-LCD-7/tree/main/examples/ESP-IDF/09_lvgl_v9_demo)),
so the same firmware image runs on either board unmodified.

## Requirements

- ESP-IDF `>= 5.5`
- Internet access on the first build so the component manager can download dependencies

## Build

The firmware is signed, so a build needs the signing key in
`keys/ota_signing_key.pem`. It is kept out of git: anyone holding it can
make firmware the displays accept. Copy it from the build machine, or make a
new one for a new set of displays (those then need one USB flash to learn
it):

```bash
espsecure.py generate_signing_key --version 2 --scheme rsa3072 keys/ota_signing_key.pem
```

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p PORT flash monitor
```

The coastline map data is in its own partition and is not written by
`idf.py flash` (it takes over a minute). Write it once on a new board, and
again only after regenerating it:

```bash
idf.py -p PORT coast-flash
```

Flash through the board's native USB port, the one that shows up as
Espressif `303a:1001`. The other port goes through a CH343 serial chip
(`1a86:55d3`), which appears as a port but passes no data, so esptool stops
with "No serial data received". If the native port doesn't show up, hold
BOOT while plugging it in to start the board in download mode.

A new display, or one to give away, is made ready in one go - it waits
for the board, checks it is an ESP32-S3 with 16 MB, asks before erasing
everything (old firmware, WiFi, passwords), writes the firmware and the
coastline data, and says if the board is still waiting in download mode
(then release BOOT and press RESET):

```bash
python3 scripts/flash_new_display.py [--port /dev/ttyACM0] [--yes]
```

The setup screen of a display without WiFi shows a QR code of the user
guide (`bruk/` on the update site), for whoever sets it up.

`om/` on the update site (`server/om/`, served live like the guides) is a
page about Værtavla for people who don't have one yet: what it shows, with
screenshots and short videos taken from a display's `/screen.png`. Its
pictures and videos are in `server/om/media/`; pictures of screens it
doesn't have its own of come from the guide's `bruk/skjermer/`.

### Updating over WiFi

After the first USB flash, new firmware can go over WiFi. Upload
`build/multi_display.bin` under **Vedlikehold → Last opp programvare** on the setup page, or:

```bash
curl --data-binary @build/multi_display.bin http://DEVICE-IP/ota
# with a setup page password:
curl -u x:PASSWORD --data-binary @build/multi_display.bin http://DEVICE-IP/ota
```

The display restarts on the new firmware. If that firmware doesn't get
through one full round of fetching and drawing, the next restart goes back
to the previous one. Only firmware built from this project and signed with
the project's key is accepted, but any version: this is also how to go back
to an older release. Changes to the partition table, the bootloader, the
fonts or the coastline still need USB, and so does a display whose firmware
was signed with a key that has since been lost.

### Automatic updates

The display can fetch new firmware by itself from an update site on the
home network (see `docs/auto-update-plan.md` for the design).

- **On the display:** the setup page's **Vedlikehold → Programvareoppdatering** section has the
  update address (default `https://multidisplay.erlandsen.dev/manifest.json`,
  the update site through its tunnel, so a display works anywhere; at home
  `http://192.168.0.119:8070/manifest.json` also does) and
  **Installer ny programvare automatisk** (off by default). **Sjekk kl.**
  and **Og deretter hver (timer)** set when the display checks: at that
  local time and every so many hours from it (03:30 every 24 hours by
  default; 6 hours from 03:30 checks at 03:30, 09:30, 15:30 and 21:30).
  When ticked, a newer release is installed at those checks. **Sjekk
  nå** shows what the site offers, with its release notes, and **Installer
  nå** installs it straight away, ticked or not.
- **What is refused:** a manifest for another project or board, a version
  that isn't newer than the running one, an image whose version, size or
  SHA-256 differs from the manifest, and any image not signed with the
  project's key. A release that went back to the previous firmware after
  installing isn't installed automatically again; a newer one is.
- **Test releases:** point a display at `manifest-test.json` instead to get
  releases before the others.

The site is static files served by nginx in a Docker container on the
Raspberry Pi (`server/compose.yaml`), on port 8070. Once:

```bash
sudo apt install docker.io docker-compose
sudo usermod -aG docker $USER        # then log in again
sudo mkdir -p /srv/multidisplay && sudo chown $USER: /srv/multidisplay
mkdir -p server/feilmeldinger         # where error reports are kept
mkdir -p server/delte-bilder          # where shared pictures are kept
mkdir -m 1777 server/skjermlogg       # the displays' update checks (nginx writes as uid 101)
cd server && docker compose up -d
```

Every container has a Docker health check (`docker ps` shows "healthy"):
nginx fetches the manifest, the Python services answer HTTP at all
(`server/healthcheck.py`, mounted into each), the tunnel asks cloudflared's
`/ready`, and `veg` asks its own `/veg/helse`, which fails when the traffic
messages are more than 15 minutes old. Docker only marks a container
unhealthy; `server/heal.sh` restarts this project's unhealthy ones, from
the crontab of the user running Docker (`crontab -e`):

```
*/5 * * * * /home/trond/Source/MultiDisplay/server/heal.sh
```

Restarts are logged to syslog (`journalctl -t multidisplay-heal`).

**The displays:** each update check says which display asks, in its
User-Agent: "MultiDisplay/1.45.0 (skjerm 1084ca62f132acc6; kjokken;
krasj)" - the version, an id (random, drawn once and kept in NVS, so
nothing of the chip's own), the display's network name,
and "krasj" when it holds a crash dump. nginx logs those checks, one JSON
line each, to `server/skjermlogg/sjekk.log`, and the sharing's admin page
(`/deling/admin/`, under **Skjermer som ser etter oppdateringer**) lists
the displays seen the last 30 days: version (an older one marked), the
channel, when last seen, at home or through the tunnel and from which
address, checks the last week, and a kept crash dump or a display not seen
for three days in red. Firmware before 1.45.0 is listed by its address,
without a name. A display is compared with the version published on its
own channel (the manifests, mounted into `deling` at `/site`); as anyone
can send a User-Agent, a version more than one minor version past the
newest published isn't listed, and at most 60 displays are. nginx opens
the log only when it writes, so without a writable `skjermlogg` folder the
list stays empty and the site works on.

The container mounts `/srv/multidisplay` read-only and starts again by
itself after a restart. A second container, `radio`, serves radio that
Sonos can pause at `/radio/` (see Sonos below). A third, `feil`, takes the
error reports sent from the displays' navigation page at `/feil/` (see
[The navigation page](#the-navigation-page)). A fourth, `deling`, keeps
the pictures displays share with each other at `/deling/` (see
[Sharing pictures](#sharing-pictures)).

To reach the site from outside the LAN as well, over HTTPS through a
Cloudflare Tunnel (no port opened on the router):

1. In the Cloudflare dashboard, under Zero Trust → Networks → Tunnels,
   create a tunnel of type Cloudflared and copy its token.
2. Give the tunnel a public hostname, for example
   `oppdatering.example.no`, with service `http://update-site:8080`.
3. `cp server/.env.example server/.env`, put the token in it, and run
   `docker compose up -d` in `server/` again.

Displays then use `https://oppdatering.example.no/manifest.json` as their
update address. The firmware doesn't check the server's certificate (see
`sdkconfig.defaults`); the image signature is what protects an update.

To publish, raise the version in `version.txt`, commit, and run:

```bash
scripts/publish_firmware.py --channel test --notes "What changed"
scripts/publish_firmware.py --promote 1.1.0      # the test release -> stable
scripts/publish_firmware.py --channel stable --notes "What changed"   # straight to stable
```

It builds, checks the signature, copies the image to
`/srv/multidisplay/firmware/`, writes the manifest and the site's index
page, and tags the commit (`git push origin v1.1.0` to share the tag).

### Tests

`make -C test/host` builds and runs the host tests: the firmware's own
parsers and helpers (settings, backup, Entur, ADS-B, HTTP dates, form
parsing, sun times, versions) compiled with gcc against stub ESP-IDF headers,
under AddressSanitizer and UBSan. GitHub Actions runs them and builds the
firmware on every push (`.github/workflows/ci.yml`); that build is signed
with a throwaway key, so displays won't accept it.

## Notes

- A software watchdog restarts the device if the screen stops updating for a
  minute, the fetching stalls for 20 minutes, or memory stays low for a
  minute; the next boot logs which. The memory figures are logged hourly.

- **Diagnostics without the cable** (opening the serial port resets the
  board). On the device's address, behind the setup password if one is set:
  - `/status`: version, uptime, why it last restarted, WiFi signal, memory,
    the chip's temperature (`brikketemperatur`, and `innetemperatur` with
    the clock screen's offset added), and each service's last success and error. The setup page shows it under
    **Vedlikehold → Driftsstatus**.
  - `/log`: the last 16 KB of the log.
  - `/coredump`: the crash dump from the last crash, if any. Decode it with
    `idf.py coredump-info -c coredump.bin`, using the build of that same
    firmware. `curl -X POST http://DEVICE-IP/coredump/erase` removes it.
    The crash dump partition comes with the partition table.
  - `/screen.png`: a screenshot of what's on the screen.
  - `/screen`: the screens a tap cycles through, numbered, and which one is
    on show. `/screen?vis=9` or `/screen?sted=2&type=tidevann` switches to
    one as a tap would (types: `oversikt`, `kalender`, `maned`, `klokke`, `vaer`, `uke`, `fly`,
    `skip`, `nedbor`, `avganger`, `luft`, `tidevann`, `europa`, `satellitt`, `iss`, `bilder`;
    `sted` counts from 1, as does `kamera`, for a location with several
    traffic cameras: `/screen?sted=1&type=trafikk&kamera=2`),
    so `/screen.png` can capture it. Refused unless **Tillat å velge skjerm
    over nettet** is ticked under **Vedlikehold → Skjermbilder** (off by
    default; per display, so not in settings backups).
- **Name:** **Navn på skjermen** under **Vedlikehold** on the setup page (default
  `multidisplay`) is the display's address on the home network,
  **`http://<name>.local/`**, and the name the router lists it under. Give
  each display its own name to have several on one network. Only a-z, 0-9
  and '-' are used: "Kjøkken" becomes `kjokken`. The name belongs to the
  display, so settings backups leave it out.
- **Clock:** set by NTP - the router's server if its DHCP answer names one,
  then pool.ntp.org and time.cloudflare.com - or, until NTP answers, from
  the Date of the first response from MET. "Klokken er ikke stilt" shows
  bottom left if it still isn't set ten minutes after start.
- **Settings backup:** under **Vedlikehold → Sikkerhetskopi** on the setup page, download
  the settings as a file and restore it, e.g. onto a new board. The WiFi
  network, its password and the BarentsWatch secret are left out unless
  **Ta med WiFi og BarentsWatch-hemmelighet** is ticked (the file then holds
  them in plain text); the setup page's password and the calendar addresses
  are never in it. The birthdays and events (`/hendelser`) are, as the list
  `events`; a restore replaces them with the file's, and a file without
  the list (made before 1.31.0) keeps those there are. Restoring keeps
  whatever the file doesn't have and restarts the display. Also `curl -O http://DEVICE-IP/config.json` (add
  `?hemmeligheter=1` for the secrets) and
  `curl --data-binary @vaertavla-innstillinger.json http://DEVICE-IP/config.json`.
- **Passwords:** each password field on the setup page has **Vis passordet**
  to show what's typed, to check it before saving.
- **Offline:** "Ingen WiFi" or "Ingen internett" shows bottom left while the
  display is off the network or every fetch has failed for two minutes. A
  screen showing older data after a failed fetch has its info line in
  orange.
- The setup page only accepts changes sent from itself, so another web page
  open on the home network can't change the settings.

- The project keeps the existing `4.3B` RGB, CH422G and GT911 bring-up flow, and only replaces the LVGL porting layer with `esp_lvgl_adapter`.
- The default panel resolution is `800x480`.
- Touch is enabled by default. If your panel variant has no touch, set `BOARD_TOUCH_GT911` to `0` in `components/waveshare_rgb_lcd_port.h`.

## YR weather (MET Norway)

The "YR" tab connects to WiFi and shows the current forecast from the
[MET Norway Locationforecast API](https://developer.yr.no/doc/), refreshed
every 10 minutes. As MET's terms ask, a forecast isn't asked for again until
its `Expires` time, and then with `If-Modified-Since`, so an unchanged
forecast costs nothing to check. The detail screen has the same large
24-hour clock as the departure board, top right, and when the forecast was
fetched at the bottom right. Left of the clock it shows today's sunrise and
sunset ("Sol 07:15–18:58"; in the polar night "Sola tilbake om 42 dager",
in the midnight sun "Midnattssol 20 dager til", by the sun's upper rim with
refraction, as the times), with today's UV index from 3 up beside it when
it fits ("Sol 03:55–23:10 · UV 5", MET's clear-sky index), worked out on the device,
and the night hours are shaded in the charts. When the nowcast sees
precipitation starting or stopping within the next hour and a half, that
takes the sun times' place in blue: "Nedbør om 25 min", "Opphold om 10 min"
or "Nedbør den neste timen".

Hours worth looking up for the northern lights get a green bar down from the
top of the chart, marked **Nordlys**, as long as Yr's aurora value for the
hour (a value of 1 reaches the bottom), so the bars grow and shrink with the
forecast intensity as in the Yr app. An hour is shown when it is dark, the
sky at most 50 % clouded, and Yr's aurora forecast for the place grades it
above its lowest activity - not "Ingen" or "Lav aktivitet" but "Høy
aktivitet" (an aurora value from about 0.44; up to about 0.33 is low, Kp 3
in Tromsø), or, for an hour Yr doesn't grade, a value of at least 0.4. Oslo
needs a strong storm.
That forecast is Yr's own website API
(`www.yr.no/api/v0/locations/LAT,LON/auroraforecast`, what yr.no shows), not
a documented one, so it may change without notice; the chart then just shows
no aurora. Fetched hourly, as its cache headers allow; after a failed
fetch, again in 10 minutes.

To add a location, type a place name under **Finn sted** in a location block
on the setup page: the hits come from Kartverket's place names, and picking
one fills in the name, latitude and longitude.

### Multiple locations

Up to 5 forecast locations can be stored. **Tap the right half of the screen**
for the next stop and **the left half** for the previous one (both wrap
around). **Swipe up from the bottom edge** for a menu of every screen,
grouped by location like the navigation page: a button switches to that
screen, and a tap beside the buttons, a swipe down or half a minute
untouched closes it. **Slå av skjermen** at its top switches the screen
off until the next touch, which only lights it again (also through the
night window and the morning); while it's off, nothing is fetched and the
rotation stands still, as at night. A tap in the bottom 40 px acts when the finger lifts
rather than when it lands, to tell it from a swipe. The swipe can be turned
off with **Sveip opp fra bunnen for å velge skjerm** under **Vedlikehold →
Navigasjonsside**. There too, **Vis QR-kode i menyen** (on by default) puts a
QR code in the menu's lower right corner with `http://` and the display's IP
address: the navigation page, for phones on the same network; and **Vis
IP-adressen i menyen** (off by default) the address itself at its top. Both
are left out while the WiFi is down. The screens, in order:

1. **Oversikt** – an overview table with one row per location that shows
   weather and 6-hour columns, each showing the weather icon, temperature
   (blue below 0 °C) and the precipitation summed over that 6-hour block. Shown unless **Vis
   oversikten** under **Andre skjermer → Oversikt** on the setup page is unticked (its **i
   automatisk bytte** puts it in the rotation).
2. **Kalender**, if shown (see [Calendar](#calendar)).
3. **Månedskalender**, if shown (see [Month calendar](#month-calendar)).
4. **Klokke**, if shown (see [Clock](#clock)).
5. **Spotify** and **Sonos**, if shown (see [Spotify](#spotify) and [Sonos](#sonos)).
6. **Satellittbilde over Europa**, if shown (see [Satellite](#satellite)).
7. **Romstasjonen ISS**, if shown (see [ISS](#iss)).
8. **Bilder**, if shown (see [Pictures](#pictures)).
9. For each location in order, whichever of its screens are enabled.

The setup page also has a **Tema** choice that applies to every screen,
**Lyst** or **Mørkt**, and **Julepynt**: **Av**, **Alltid** or **Fra 1.
desember til 6. januar** - the last is the default, also for a display
updated from a version without the choice. With it, small tree ornaments - six red baubles, a
gold one and a gold star, between two sprigs of pine - hang from the top
edge of every screen, in either theme, drawn behind the screen's
own text and pictures so they never hide anything, and faded under a text
that reaches into them (the background's colour laid over them there, 80 %) (the picture screen's
picture and the maps cover them), and the buttons are red. The season's
choice goes by the date at start: the nightly restart at 02:00 brings them
in on 1 December and takes them away on 7 January. After a power cut the
display starts as it last was and restarts once when the clock is set, if
the season began or ended in the meantime (`main/theme.c`). In backups:
`christmas` (0, 1 or 2).

**Kontakt-e-post for yr** goes into the User-Agent header of every api.met.no
request (`MultiDisplay/1.0 (<email>)`), as MET Norway's
[Terms of Service](https://developer.yr.no/doc/TermsOfService/) ask. Leave it
blank to send the build-time **YR API User-Agent** instead.

### Aircraft radar

For each location on the setup page, tick what it shows: **Vær**,
**Fly** and/or **Skip** (shown in that order: Oslo weather, Oslo
aircraft, Oslo ships, next location, ...). Ticking **Fly** shows its own
**Radius (km)** right under it (kilometres, 10-185, default 40); every
screen's settings sit under its checkboxes the same way. A location without
weather has no weather screen and isn't a row in the overview table (the overview lists only the locations that show weather, and
is empty of rows if none do).

The screen shows a sonar-style plot centred on the location (north up, range
rings at quarter steps, a heading triangle and a 60-second speed vector per
aircraft, callsign tags for the nearest ones) and a table of the nearest 14
aircraft: callsign, route (e.g. "OSL-BGO", from adsb.lol's route data,
or just the destination under **Til** at large font sizes; the type when no
route is known, with the column then headed **Type** or **Rute/type**),
altitude (metres, or kilometres from 1000 m), ground speed in knots (left
out at large font sizes) and distance in kilometres. Aircraft on the ground
are left out.
Police, rescue and ambulance aircraft show **Politi**, **Redning** or
**Ambulanse** (under **Til**, shortened to Pol., Redn. or Amb. when
the word is too wide) in place of the route, and
get their callsign tag on the plot before the others. They are known by
callsign where the service has its own (the Air Force's rescue helicopters
"SAVER..", ambulances "DOC..", "BNO..", "DFL.."), and for Norwegian
aircraft by the operator or owner in the Civil Aviation Authority's
[aircraft register](https://www.luftfartstilsynet.no/aktorer/norges-luftfartoyregister/registrerte-luftfartoy/)
(owned by the Police Directorate, or an air ambulance operator), looked up
two registrations per poll. Each callsign's route and each registration's
owner is looked up once and the answer kept while the display runs, also
when nothing was found; only a lookup that got no answer is tried again.
Airports within range are drawn under the aircraft - runway lines, or a dot
where they'd be too small to see, plus the airport's IATA code (its ICAO code
where it has no IATA one; labels that would land on another label are
skipped). The table (about 8,500 airports and their runways: all large and
medium airports, scheduled small ones, and small ones with an ICAO code and a
paved 2000 ft runway) is embedded in flash as `components/airports.bin`;
regenerate it from the public-domain [OurAirports](https://ourairports.com/data/)
data with `python3 scripts/build_airports.py`.

Aircraft positions come from [adsb.fi's open API](https://opendata.adsb.fi/) -
free, no key, personal non-commercial use, one request per second at most - and
are polled every 5 s while a radar screen is showing (the connection is kept
open between polls, and no weather forecasts are fetched meanwhile), then
extrapolated along each aircraft's track in between.

### Ship traffic

Ships use the same screen layout as the aircraft radar: a plot centred on the
location with a hull-shaped marker along each ship's heading and a 10-minute
course vector (moored or anchored ships are plain dots), name tags for the
nearest ones, and a table of the nearest 14: name, type (Last, Tank, Pass,
Fiske, Fritid, Slep, Annet - also the marker colour), speed in knots and
distance in kilometres. Each location has its own **Radius (km)** under **Skip** (kilometres,
2-100, default 20).

The plot can be centred somewhere other than the location, for a place
where the location itself would show mostly land (Oslo, say): search for a
place under **Midtpunkt for skip (valgfritt)**, or type its coordinates. The
screen is then titled after that place. Left empty, the ships are around
the location.

Positions come from the [BarentsWatch Live AIS
API](https://developer.barentswatch.no/docs/AIS/live-ais-api), which needs a
free API client: create one at [BarentsWatch](https://www.barentswatch.no/minside/)
with access to AIS, and enter its **Klient-ID** and **Klienthemmelighet** on the
setup page. The screen fetches the latest positions every 30 s (ships that
haven't reported for 15 minutes are left out) and moves moving ships along
their course in between. Coverage is Norwegian waters only, and small vessels
are filtered out by BarentsWatch (fishing boats under 15 m, leisure boats under
45 m).

Both the ship traffic and the aircraft radar plots show the coastline, from
[OpenStreetMap](https://www.openstreetmap.org/copyright) (© OpenStreetMap contributors, ODbL; credited on screen). The coast of Norway
and its neighbours (57.5-71.5° N, 4-31.5° E) is simplified to about 40 m and
stored as `components/coast.bin` (about 2.1 MB) in its own `coast` flash
partition; the tiles around a location are read and drawn once when its ship
or aircraft screen is shown, leaving out islands under a couple of pixels
across at that range. Its images (about 380 KB, and 500 KB more for rain)
are given back while other kinds of screens show. Regenerate it with `python3 scripts/build_coast.py`, which
downloads the processed OSM coastlines (about 900 MB) from
[osmdata.openstreetmap.de](https://osmdata.openstreetmap.de/data/coastlines.html).

The overview stop always exists and is always reachable by tap, regardless of
how many locations show weather. All locations that show weather have their
hourly forecasts kept refreshed in the background so the table is always
current; the detail screens additionally splice in the 5-minute nowcast for
the selected location.

### Severe weather alerts

Each location that shows weather is checked against [MET Norway's MetAlerts
API](https://api.met.no/weatherapi/metalerts/2.0/documentation) (the same
"farevarsel" warnings shown on yr.no), refreshed on its own 10-minute cadence.
MET gives every alert whose area covers the location's coordinates and that
hasn't ended - in force now, or issued for later.

NVE's warnings from [varsom.no](https://www.varsom.no/) are shown the same
way: **Flomfare** (flood) and **Jordskredfare** (landslide, slush and debris
flows) for the municipality the location is in, yellow, orange or red, and
**Snøskredfare** (avalanche) for its avalanche region from danger level 3
(orange; 4 and 5 red) - level 2 holds for most mountains all winter. The
display asks the update site's `veg` service (`/veg/varsom?lat=&lon=`,
every 15 minutes), which fetches NVE's flood and landslide warnings for
the whole country every 15 minutes, finds the municipality from Kartverket
(kept a month per place) and asks NVE for the place's avalanche warning
(kept 30 minutes); one day's warning is joined to the next where they are
the same. MET's and NVE's are merged per location, the worst four kept
(`(+N)` counts the rest). A display without an update address gets MET's
only.

When a location has one or more:

- Its weather detail screen shows the worst one at the top, between the
  location's name and the clock, with the area it's meant for
  (`Snø – Fjelloverganger i deler av Troms og Finnmark`, `(+N)` if
  there's more than one), coloured by MET's own yellow/orange/red severity
  scale. A long one takes two lines.
- A bar in the same colour along the top of the temperature chart runs from
  when each alert comes into force to when it ends, so an alert for
  tomorrow evening sits over tomorrow evening.
- The overview table shows a small dot of that same colour next to the
  location's name.

The area matters: MET's regions are large, and the text often narrows an
alert down to mountain passes or high ground ("Deler av Sør-Norge" for snow
above 500 m), which a location in the valley inside the region still gets.
An alert held on the device stops showing once it has ended, even before
the next fetch.

### Automatic rotation

The setup page's **Automatisk bytte** section makes the display page
through screens on its own when nobody is using it. After **Etter (min uten trykk)** minutes without a touch it moves to the next screen ticked in a
location's **i automatisk bytte** boxes, next to its ticked screens (plus the overview and the
calendar, if theirs are ticked), in the normal screen order, and moves on every **Per skjerm
(s)** seconds. A touch stops it until the display has been left alone that
long again. 0 minutes (the default) turns it off, and nothing is ticked by
default. With **Stopp om natta** (on by default) it stands
still, and only that one screen fetches, while the night dimming is on.
Screens the rotation shows aren't remembered across a restart
(only tapped-to ones are), to spare the flash. The one remembered is kept
as its kind and location, so it is found again when screens are turned on
or off or locations moved.

**Egne skjermer i en del av døgnet** holds the rotation to some kinds of
screen for a part of the day, for instance departures and traffic from 06
to 09 on weekdays and the calendar and pictures in the evening: two
periods, each with from and to (over midnight if from is the later), every
day or Monday to Friday (by the day the period begins) and the kinds. A
location's kind means it for every location that shows it, whether ticked
for the usual rotation or not; if none of a period's screens is shown, the
usual rotation goes on. In backups as `rotation.periods`.

Departures and traffic are fetched some 10 seconds before the rotation
comes to them, if memory allows, so they are there at once.

### The week ahead

Tick **Uke** for a location to get seven day cards from its forecast: the
weekday, MET's symbol for the middle of the day, the day's temperature
range as a bar on a scale shared by the week (the high above it, the low
below; orange above zero, blue below), the day's precipitation with the
high end of MET's range when that is more ("0,4–2,1 mm"), and its
strongest wind with the strongest gust in brackets ("5 (12) m/s"; MET
forecasts gusts for the first two days or so). When some day reaches a UV
index of 3 (MET's for a clear sky, the day's highest), a row of "UV 6"
under the precipitation, in the WHO's colours: yellow from 3, orange from
6, red from 8, violet from 11.

### Air quality and pollen

Tick **Luft** for a location to get a screen with:

- **Air quality** from MET Norway's
  [airqualityforecast](https://api.met.no/weatherapi/airqualityforecast/0.1/documentation)
  (all of Norway): the level now in MET's colours (*Lite*, *Moderat*, *Høy*,
  *Svært høy* luftforurensning), the pollutant that drives it, and the next
  24 hours as one coloured cell per hour. Fetched every 30 minutes,
  honouring MET's `Expires`.
- **Pollen** for alder, birch, grass and mugwort from
  [Open-Meteo](https://open-meteo.com/en/docs/air-quality-api), which serves
  the European Copernicus (CAMS) model: the level now in NAAF's words
  (*Ingen*, *Beskjeden*, *Moderat*, *Kraftig*, *Ekstrem*, using NAAF's limits
  of 1/10/100/1000 grains per m³ for trees and 1/10/30/150 for grass and
  mugwort) and the next 24 hours as bars. It is a model forecast, so it can
  differ from NAAF's official pollen forecast (whose API needs an agreement
  with NAAF). Out of season it says *Ingen pollen i lufta nå*.

### Aurora

Tick **Nordlys** for a location to get its chances of seeing the northern
lights over the next two days, from Yr's aurora forecast (as yr.no's
"Nordlys", fetched hourly for this screen itself, so it doesn't need the
weather screen). At the top, in green, the next run of hours worth going
out for - "Gode sjanser i kveld kl. 21–01", "Gode sjanser nå, til kl. 02"
- or why there is none: "For lyst til nordlys nå", "Aktivitet ventes, men
det er skyet", "Lite nordlys ventet de neste døgnene"; under it, now: Kp,
cloud cover and whether it is dark. Below, the next 48 hours: a green bar
per hour as high as Yr's aurora value, bright for the hours worth it (as
the weather screen marks them: dark, more than Yr's lowest activity, at
most half the sky clouded), the dark hours shaded, a strip of cloud cover
above (from the background to grey) and NOAA's Kp every three hours below
(green from Kp 5). The headline logic is `aurora_headline` in
`components/aurora_client.c`, tested on the host; the screen is
`main/aurora_screen.c`.

### Tides

Tick **Tidevann** for a location on the coast to get the water level from
Kartverket's [tide API](https://vannstand.kartverket.no/tideapi_no.html), for
the nearest permanent station (named above the chart): the level now and
whether it is rising or falling, how much the weather adds or takes away
(*Vær og vind*), the next four high and low tides, and a chart from six hours
ago to 30 hours ahead with Kartverket's forecast (tide and weather), the tide
alone and what the station measured. Heights are in cm over chart datum
(*sjøkartnull*). Fetched every 30 minutes. Inland there is no data, and the
screen says so.

### Traffic

Tick **Trafikk** for a location to get a screen with what
[vegvesen.no/trafikk](https://www.vegvesen.no/trafikk/hvaskjer) shows
around it, from Statens vegvesen's DATEX II data:

- **A road camera's picture**, refreshed every minute while the screen is
  on show, with the camera's name, which way it looks, the road and when
  the picture was taken (marked in orange when over half an hour old). The
  nearest camera unless another is chosen under **Kamera**: the setup page
  lists the 40 nearest, with a small picture of the one chosen. **+ Legg til
  et kamera** adds more, up to ten for a location, each with a traffic
  screen of its own (with the road weather nearest that camera; the messages
  and travel times are the location's), after one another in the order
  chosen and all in the rotation or none. They are named **Trafikk 1**,
  **Trafikk 2**... in the screen menu and on the navigation page. In a
  backup the first is `traffic_camera` and the rest `traffic_cameras_more`,
  by commas; firmware before 1.49 shows the first only.
- **The road weather** measured nearest the camera (within 15 km, else
  nearest the location): air and road surface temperature, wind and gusts,
  the road's condition (*Våt veg*, *Snø på vegen*, *Is på vegen*...),
  friction and visibility where measured.
- **The traffic messages** in force now within **Radius for
  trafikkmeldinger (km)** (1-100, default 15), nearest first: what it is
  (closures in red), the road and where, the text, and how far away. As
  many as there is room for, then "og N til".
- **Travel times** above the messages, on the two routes Vegvesen measures
  nearest the location (within the radius and 20 km), or up to four routes
  chosen under **Reisetider** (the setup page lists the 80 measured
  nearest, within 60 km; a route's two ways are two; the nearest again
  while none of those chosen has a time): the route and its
  way back together, "Grefsen – Karihaugen", then "→ 8 min ← 19 min
  (+12)", a delay of 3 minutes and 30 % over free flow orange, red when
  Vegvesen calls the traffic heavy or congested. Vegvesen measures about
  200 routes, around Oslo, Bergen, Stavanger, Trondheim and in Vestfold;
  elsewhere the screen has none.

DATEX needs a user and password from Vegvesen, so the display never asks
Vegvesen itself: the update site's `veg` service (`server/veg/veg.py`)
holds the login (`DATEX_USER` and `DATEX_PASSWORD` in `server/.env`),
fetches the road weather every 10 minutes and the lists of cameras and
weather stations daily, and answers at `/veg/`:
`sted?lat=&lon=&km=&kamera=&ruter=` (what the screen shows, with `reisetider`:
the travel times, fetched every 5 minutes, and the routes daily; `ruter`
the ids chosen, by commas), `kameraer?lat=&lon=` and `reiseruter?lat=&lon=`
(for the setup page) and `bilde?id=&w=&h=` (a camera's picture made the
screen's size, fetched from Vegvesen at most once a minute), and NVE's
warnings for the weather screen (`varsom?lat=&lon=`, above). What a display
asks for itself (`sted`, `varsom` and the screen's 448x336 picture) is
signed with its own key, as for shared pictures (`display_key_get`:
`vaertavla-veg-1`, the method, the path, the time, a nonce and the body's
SHA-256, in `X-Skjerm-Nokkel`, `-Tid`, `-Nonce` and `-Signatur`); any key
will do (the firmware is public, so it keeps out scrapers, not a determined
user), each nonce once. What the setup page asks for from the browser stays
open. Displays from before 1.47.0 don't sign: they are answered till
the date in `VEG_UNSIGNED_UNTIL` in `server/.env` (not set: refused, as
every display now signs). The traffic
messages come by DATEX's delta pull: every 2 minutes only the situations
changed since the last pull (a few KB to a few hundred), with all of them
(~23 MB, ~2.4 MB compressed) fetched afresh every 6 hours and after a
failed pull, in case one is taken away without an end. A display
without an update address can't show the screen, and says so. A message's
text cut after two lines ends in "..". In backups:
`traffic_km`, `traffic_camera` and `traffic_routes` per location (`""` =
the nearest).

### Calendar

One calendar screen for the whole display, right after the overview: under
**Andre skjermer → Kalender** on the setup page, tick **Vis kalenderen** (and **i automatisk
bytte** for the rotation) and paste up to three secret iCal addresses -
Google Calendar's *Hemmelig adresse i iCal-format*, a published Outlook
calendar's ICS link, or any `https://`/`webcal://` `.ics` address. The next
two weeks are shown as an agenda in two columns, a heading per day and a
coloured bar per calendar. Fetched every 15 minutes, read as it streams in,
so a calendar of several MB is fine; the server's certificate is checked.
Recurring events (daily, weekly, monthly, yearly, with exceptions and moved
instances) are expanded; times with a time zone are taken as Norwegian time.
The addresses are secret, so they are never shown on the page again (a blank
field keeps the saved one) and are left out of settings backups.

### Month calendar

One screen for the whole display, after the calendar: under **Andre skjermer →
Månedskalender** on the setup page, tick **Vis månedskalenderen** (and **i
automatisk bytte** for the rotation). Five weeks from the Monday of this one
as a grid, Monday first, with the week number (ISO 8601) on the left, the
months shown in the title, and the month's short name on the first of each
month. Sundays and public holidays have their date in red, holidays with
their name under it; today is outlined, and days already past are faded.
The buttons by the clock step four weeks back or ahead (the last week shown
becomes the first) and **I dag** goes back to this week, as does leaving the
screen or five minutes without a touch.

Two options under it, both on unless unticked:

- **Månefaser** draws the moon's phase beside the date on the day of each new
  moon, first quarter, full moon and last quarter (as seen from the north:
  waxing on the right).
- **Andre hendelser på himmelen** names, under the date and any holiday:
  equinoxes and solstices, supermoons (full moons closer than 360 000 km),
  the peaks of the main meteor showers (Quadrantids, Lyrids, Perseids,
  Orionids, Leonids, Geminids; on the evening the night of the peak
  begins), and the eclipses that can be seen from the first location - a
  lunar eclipse with an umbral phase when the moon is up for it, and a solar
  eclipse with how much of the sun is covered there ("83 % sol-formørkelse").
  When a day has more than fits, eclipses come first.

And one off unless ticked:

- **Avtaler fra kalenderne** lists, under the date and any holiday, the
  events from the calendar screen's calendars (**Kalender**): a line each
  with a bar in the calendar's colour, the title cut with ".." to fit, an
  all-day event on each day it covers and others on the day they start.
  When there is no room for all, the last line says how many more ("+5");
  the events come before the sky's. They are fetched every 15 minutes for
  the five weeks on show, the four before and the eight after, so a step
  of the buttons shows them at once; a step further fetches at once.

The events are built in for 2026-2035 by `scripts/build_astro.py`, which
computes them with [Skyfield](https://rhodesmill.org/skyfield/) and JPL's
DE440s ephemeris (download `de440s.bsp` and pass its path). A solar eclipse
is stored as the sun's and moon's positions every 10 minutes; the display
shifts the moon for parallax at its own location and works out how much of
the sun's disc it covers while the sun is up (for 12 August 2026 in Oslo,
83 %, as Skyfield gets).

The holidays are computed (`components/holidays.c`): five on fixed dates
and eight from Easter Sunday (Palm Sunday to Whit Monday), so they need no
updating. When two fall on one day, as 17 May and Whit Monday in 2027,
both are named.

### Clock

One screen for the whole display, after the month calendar: under **Andre
skjermer → Klokke** on the setup page, tick **Vis klokken** (and **i
automatisk bytte**). The time across the middle in large digits (the
seconds smaller beside them), the date and ISO week number under it, and
the temperature indoors in whole degrees and outdoors to the nearest half
degree ("Inne 21°   Ute 6,5°";
the setup page shows the indoor tenths, for calibrating). The indoor
temperature comes from the chip's own sensor and can be well off even
calibrated; untick **Vis temperaturen inne** to leave it out (in backups
as `clock.indoor`).

The outdoor temperature is MET's nowcast for the location chosen under
**Temperatur ute for** (the first unless changed; **Ingen** shows indoors
only, and nothing is fetched). The choice follows its location as the
locations are moved, and falls back to **Ingen** if it is removed. It is
in backups as `clock.outdoor_location` (1 = the first, 0 = none). The
nowcast gives the temperature now, which MET corrects with the
observations around it (Netatmo's private stations among them,
quality-controlled against each other and the model), so it is better
than averaging nearby stations ourselves - tried, and in sunshine many
private sensors read 2-5 °C warm.
Fetched every 10 minutes while the clock is shown; "Ute –" after half an
hour without an answer. With the rain radar down ("temporarily
unavailable") the nowcast still has the temperature.

Beside the outdoor temperature, smaller and dimmed, is what it feels like,
in whole degrees ("Ute 2°  føles som -3°"), shown only when that is at
least a degree off. It is MET's apparent temperature from the same nowcast
(`apparent_air_temperature`, Yr's "Føles som": the wind chill when cold,
the humidity's effect when warm). A nowcast without it gets the wind chill
MET Norway and Environment Canada use (`yr_feels_like_c`; 10 °C and below,
in winds of at least 4.8 km/h). When the
line doesn't fit the screen (indoors shown as well), the gaps narrow and
then the line is drawn in smaller digits.

The temperature comes from the ESP32-S3's own sensor (`components/chip_temp.c`),
read every 5 s and smoothed over about a minute. It measures the chip,
which runs some 15 °C above the room, so an offset is added: type what a
thermometer by the display shows into **Riktig temperatur nå (°C)** and the
offset is worked out from the chip's reading when the page is saved (a
room's temperature, 0 to 40 °C, and only once the chip has a reading;
anything else is refused and the offset kept), or type the offset itself into **Justering (°C)**. Calibrate after the display
has been on for half an hour. The offset belongs to that board's sensor, so
it is left out of settings backups. **Vis temperaturen inne** is off
until the display is calibrated: ticking it needs a thermometer reading in
the same save, and a backup turns it on only on a display that already has
an offset. The chip's warmth follows how hard it
works too (fetching, the rain radar), so expect the reading to wander by a
degree or so.

### Birthdays and events

The page **Bursdager og hendelser** (`/hendelser`, linked at the top of the
setup page and from the navigation page) holds up to 100 events of the
display's own, behind the setup page's password. Each has a kind, a text,
a date and where it shows:

- **Bursdag** and **Merkedag** come back every year. The year is optional:
  with it a birthday shows the age ("Kari fyller 80", otherwise "Kari har
  bursdag") and an anniversary how many years ("Bryllupsdag (25 år)").
  29 February is on the 28th in other years.
- **Avtale** and **Annet** are on one date, year included, or repeat from
  it: **Ukevis** on the same weekday, every 1-52 weeks, or **Månedsvis**
  on the same day of the month, every 1-12 months (the 29th-31st on the
  last day of shorter months), chosen under **Hvor ofte** ("Annenhver
  uke", "Hver 3. måned"). Passed
  one-date ones stay on the page, greyed. Those passed more than 30 days
  ago are deleted when a new event is added, not on a schedule, so the
  history stays until there's a new one; repeated ones are kept.
- **Vises på**: the calendar screen (among the calendars' events,
  all-day), the month calendar (under the date, before the calendars'
  events, whether or not those are shown) and the clock screen. Each kind
  has its colour (pink, purple, teal, gold).

On the clock screen today's and tomorrow's events show under the
temperature ("I dag: Kari fyller 80"), two lines at most ("+2 til i
morgen" for the rest); the empty space above and below the large digits is
taken to make room. Without any the screen is as before.

The page lists them by the next day each is on, with **Endre** and
**Slett**. Saving writes NVS (namespace `hendelser`) at once, with no
restart, and the screen on show redraws. An edit or delete names the event
by its place in the list and its text, so a list changed meanwhile in
another browser is refused rather than the wrong one changed. The events
are in settings backups (`events`: kind `birthday`, `anniversary`,
`appointment` or `other`, `text`, `day`, `month`, `year` if given, and
`show` with `calendar`, `month` and `clock`); one not whole refuses the
restore.
`components/own_events.c` (the dates, texts and NVS; host-tested) and
`main/events.c` (the copy for the screens and the page).

### Spotify

One screen for the whole display, after the clock: what the display's
Spotify account is playing, with the cover, the title, the artists and
the album, a progress bar, buttons for the previous track, play/pause and
the next track, shuffle and repeat (off, the playlist or album, the track:
"1"), the volume (- and + in steps of 10 %, or a tap on the bar sets it there) and the device it plays on;
a tap on the progress bar winds there (`/me/player/shuffle`, `/repeat`,
`/seek`; greyed out where Spotify's `actions.disallows` says so, never for
an ad). With nothing playing, a button for each of the account's
devices starts playback there. **Velg musikk** beside the title swaps the
player for tabs: **Nylig**, up to 12 tiles of what the account played
lately (the playlist or album, as on the Sonos screen); **Lister**, its
playlists (`/me/playlists`); and **Kø**, what plays and what comes
(`/me/player/queue`), where a tap skips forward to that track (Spotify
can't jump in the queue: `next` that many times). A tile starts its
playlist or album (`PUT /me/player/play` with `context_uri`) on the device
playing, or else the one that played last if it is still listed, or else
the first that takes commands; the player shows its name and picture with
"Starter på <device> …" at once, till Spotify plays it. The tile of the
context playing is ringed. Each page's list is asked for when it is shown
(again after 2 minutes); the picker closes by itself after 2 minutes
without a touch, and on every visit. The covers are held only while the
grid is on show, and the player's cover is given back meanwhile (and the
tiles while the player shows). The grid
is shared with the Sonos screen (`main/music_tiles.c`). The display plays nothing itself; it
controls Spotify on a phone, speaker or computer through Spotify's Web
API, and controlling needs **Spotify Premium**. Some devices (many TVs,
amplifiers and Cast speakers) are *restricted*: Spotify refuses commands
for them ("403 Restricted device"), so their controls are greyed out with a
note - also for a device that refuses without being marked so. Asked every 5 s while
playing (10 s paused), at once after a button; the progress bar moves on
by itself between, and the poll comes early when a track should have
ended. The buttons are drawn and hit-tested by `main/spotify.c`
(`spotify_tap`, like the month calendar's); a tap elsewhere changes screen
as usual.

Setting it up:

1. Create an app at <https://developer.spotify.com/dashboard> (its owner
   needs Premium): tick **Web API**, and add the **Redirect URI** the setup
   page shows - the folder `spotify/` next to the manifest, which must be
   `https://` (Spotify takes plain http only for 127.0.0.1). Under **User
   Management** add the name and e-mail of each Spotify account to be
   used; an app in development mode allows five. One app serves every
   display.
2. On the setup page, under **Andre skjermer → Spotify**, paste the app's
   **Klient-ID**, tick **Vis Spotify** (and **i automatisk bytte**), and
   save. Unticking **Automatisk bytte kan starte herfra** keeps the
   rotation from starting while the Spotify screen is shown (one already
   running passes through as usual); **Alltid mørkt** draws this screen in
   the dark theme's colours whatever the theme.
3. Press **Koble til Spotify** there and log in with the account this
   display is to control.

The login uses Authorization Code with PKCE, which needs no client secret
(`components/spotify_client.c`). `/spotify/login` sends the browser to
Spotify with a fresh verifier and a state holding a nonce and the display's
address as the browser reached it. Spotify returns to the update site's
`server/spotify/index.html`, which sends the browser on to
`http://<display>/spotify/svar` with the code; that page asks for no
password (the login cookie is SameSite=Strict, so it doesn't come along
from another site), and the state, made for this login and used once, is
the check. The weather task then trades the code for the tokens and asks
for the account's name, shown on the setup page. The refresh token is kept
in NVS (namespace `spotify`) for this display only - not in backups, and
dropped if the client ID changes; **Koble fra Spotify** forgets it. The
client ID and the two ticks are in backups as `spotify.client_id`,
`spotify.show` and `spotify.rotate`. The login also asks for
`user-read-recently-played` and `playlist-read-private`, for the Sonos
screen's "recently played".

### Sonos

One screen for the whole display, after Spotify: what plays in a room of
Sonos speakers on the local network, with the cover, the title, the
artist and the album, a progress bar, buttons for the previous track,
play/pause (stop for a radio, which can't pause - except the radio page's
channels through the update site, below) and the next track, and
the volume (- and +, in steps of 3 %). Playing from the room's queue (not
a radio, TV, line-in or AirPlay), there are shuffle and repeat buttons too
(`SetPlayMode`, read with `GetTransportSettings`), and a tap on the
progress bar winds there (`Seek REL_TIME`). A row of buttons at the top has a
button per room (a stereo pair or a sub isn't a room of its own); the rooms
playing together, as grouped in the Sonos app, are lit. While something
plays, a tap on an idle room adds it to the group, in sync (`x-rincon:` to
the group's coordinator), and a tap on a lit room takes it out and stops
it there (`BecomeCoordinatorOfStandaloneGroup`; if it led, the others play
on). A room playing something of its own has a dot, and a tap only shows
it, so nobody's music is taken over; so does any tap while nothing plays,
or in the grid. Playback and the volume go to the group (- and + a step of
3 %, or a tap on the bar sets it there). **Velg musikk** swaps the
player for tabs in place of the rooms (the room it plays in is shown in
the title): **Favoritter**, the household's Sonos favourites; **Nylig**,
what the display's Spotify account played lately, as the playlist or
album each track was played from (from an artist, Liked Songs or a search,
the track's album); **Lister**, the account's playlists (those two with a
green dot, and only while Spotify is connected); **Radio**; and **Kø**, the
queue from the track playing (`Browse Q:0`), where a tap plays that track
(`Seek TRACK_NR`, the queue started first if something else played). A
tile starts it in the room, replacing the room's queue; the player shows
its name and picture with "Starter …" at once, till the speaker reports
something new. What plays is ringed: a radio channel, a favourite by its
address or station name, or what was last started from here while its
group plays from the queue. Each page's list is fetched when it is shown
(again after 2 minutes). A room with nothing to play opens the picker by
itself; it closes by itself after 2 minutes without a touch, and on every
visit. **Radio** beside it opens the picker on the radio channels chosen on
the setup page: out
of 28, NRK's twelve and the sixteen other stations most listened to at
[myTuner](https://mytuner-radio.com/no/radio/land/norway-stasjoner) (P4,
Radio Norge, P5 Hits, P10 Country, P7 Klem, P11 Dance, NRJ, Radio Rock, P9
Retro, Radio Vinyl, P8 Pop, P6 Rock, Topp 40, P12 Hitmix, P24-7 Mix, and
P24-7 Juleradioen's Christmas music). They
start as plain MP3 streams (`x-rincon-mp3radio://`, addresses from
[radio-browser.info](https://www.radio-browser.info/); NRK's at its stream
server, as lyd.nrk.no's send on to them through a relative redirect, which
Sonos doesn't follow), so they need no favourite or radio service in the
Sonos app. Each has its logo on its tile and as the cover while it plays
(also in the Sonos app, as the stream's album art), fetched from the update
site's `bruk/radio/` beside the guide: `tiles.bin`, all of them at tile
size in one file for one request (kept while the Sonos screen shows, so
the radio page opens again without fetching it), and `KEY.jpg` at 240 px
for the cover.
`scripts/build_radio_logos.py` makes them from each station's myTuner page.
They aren't built into the firmware: it runs from PSRAM, so its every byte
costs as much of that. With a memory card in the display they are kept on
it (see *Downloads kept on the memory card*), so the radio page has them at
once on the next visit. Without the update site, the tiles have the
channel's name instead, as has any other radio without a cover of its own
in the cover square.

Sonos plays a radio stream with Stop only, whatever the server: it decides
by the kind of address (`x-rincon-mp3radio:` and the radio services'
`x-sonosapi-*` give the actions Set, Stop and Play), so a station added as
a custom radio station in the Sonos app can't pause either. A plain
`http://` file gets Pause. So when the display's update address is the
site at home (`http://`), the radio page starts a channel as
`http://<site>/radio/KEY.mp3` instead (`app_config_radio_stream_url`), a
file to Sonos, which the update site's `radio` container
(`server/radio/radio_proxy.py`) serves from the station. It says the file
is 2 GB long (some 17 hours), because Sonos asks for a byte range only of
a file of known length. Seen on a Roam: on Pause the speaker closes the
connection, and on Play it asks again from the byte it had come to
(`Range: bytes=N-`), after a probing request without a range; a start, or
Play after Stop, asks without a range. The container records a station
while one of its listenings is kept, up to an hour after its last
connection (`RADIO_PAUSE_MINUTES` in `server/.env`), and answers a range by
the speaker's listening that had come that far, so Play goes on where it
paused. nginx sends `/radio/` there from the home network only.

Sonos reads what is being sent (the station's ICY metadata) only from a
radio stream, so the container takes it out of the stream itself and notes
where each song began: `StreamTitle`, and `StreamUrl` where it says more -
P4 Group's is JSON with the artist, the title and a picture (1000 px, or
1920 x 1080 for a programme), Bauer's (NRJ) the address of the same at
`listenapi.planetradio.co.uk`, fetched as it comes. NRK sends only a title.
A picture is fetched and made a 240 x 240 baseline JPEG (Pillow, in the
container's own image, `server/radio/Dockerfile`) when the display asks for
`/radio/art/ID.jpg`, ID one the container gave out, the last 40 kept. Where the speaker is can't be had from Sonos:
its play time maps to bytes by its own guess (it took 2 GB of 192 kbit/s
for 69 hours), so the container counts it, from where a listening started
and on at the station's bitrate while a connection is open, and gives the
speaker at most 10 s more than that. `/radio/KEY.json?speaker=IP` answers
`{"title": ..., "artist": ..., "image": "art/ID.jpg", "behind": seconds}` for
that place, and the Sonos screen asks it every 10 s while such a radio
plays (`sonos_radio_status`): the title as the track, the artist under it
and the station under that (or the station under the title, without an
artist), the picture as the cover (else the station's logo), and where the progress bar would
be, "Direkte" or "12 min bak direkte" with **Til direkte** beside it. The
next button skips 30 s on, and **Til direkte** to now (`&skip=30`,
`&skip=live`); the screen then asks the speaker to seek anywhere, which
throws away what it had fetched ahead, and the container answers the range
of that seek from the new place. With an `https://` update address
(through the tunnel, where the speakers can't reach it) the channels play
as before. `server/radio/stations.json` lists the stations for the
container; a host test checks it against `RADIOS`.
`scripts/sonos_radio_playlist.py SPEAKER_IP` saves them all as the Sonos
playlist "Radio med pause", for the Sonos app, where they can be paused
too.

No login and no cloud: the speakers are found with an SSDP search, and
asked through the UPnP control they answer on port 1400 - as Home
Assistant uses them (`components/sonos_client.c`): the rooms from
`ZoneGroupTopology`, what plays from `AVTransport`, the volume from
`GroupRenderingControl`, the favourites from `ContentDirectory` (`FV:2`).
Spotify items are queued the way the Sonos app shares them: Spotify's URI
in an `x-rincon-cpcontainer:` address with Spotify's Sonos service in the
metadata (2311 in most places, 3079 in some; the one Sonos takes is kept).
This needs Spotify added in the Sonos app, and works for playlists -
Spotify's own mixes too - albums and tracks, not for artists. Sonos
Radio's favourites have no address of their own and can only be started
from the Sonos app (Sonos's own API leaves them out too), so they aren't
shown. "Recently played" needs the Spotify screen's login, though not the
screen itself; playlists are named by asking Spotify, which doesn't name
its own playlists for apps in development mode ("Spilleliste" then).
The group on show pushes its changes: the display subscribes to its
`AVTransport` and `GroupRenderingControl` events (UPnP GENA, renewed every
5 minutes, moved when the group or an address changes, ended when the
screen is left), and each NOTIFY to `/sonos/hendelse` makes it ask at once
what plays, so a change in the Sonos app shows in a moment. It then asks
only every 30 s besides (the position runs on by itself between); if a
speaker won't subscribe, every 3 s while playing (6 s otherwise). Also at
once after a button (taps are queued, each for the group it was meant
for); the rooms and
groups every 30 s, and at once after a room joined or left, or when the
room stops answering. The
covers are held only while the screen is on show (as the Spotify screen's
are), the player's not while the grid is, and decoded scaled down: a
speaker's covers are 640 px. Covers may be JPEG or PNG (Spotify's
"Liked Songs" is a PNG; read a row at a time, not interlaced ones). Spotify is asked for recently played 10
tracks a page, up to 40 (50 at once is ~150 KB of reply), and the
connection is closed again until the grid's next refresh.

Under **Andre skjermer → Sonos** on the setup page: **Vis Sonos** (and
**i automatisk bytte**), **Automatisk bytte kan starte herfra** and
**Alltid mørkt** as for Spotify, and **Rom som vises først** (empty: the
first room that plays, else the first by name; the rooms found are offered
once the screen has looked), and **Radiokanaler i Velg musikk**, a box per
channel, NRK's and the others, for the picker's radio page: at most 12 (its
tiles), shown in the setup page's order (at first NRK P1, P2, P3, mP3 and
Nyheter, P4, Radio Norge, P5 Hits, P10 Country, P7 Klem, NRJ and Radio
Rock; with none, the picker has no **Radio** button). The display must be on
the same network as the speakers. In backups as `sonos.show`,
`sonos.rotate`, `sonos.start_rotation`, `sonos.dark`, `sonos.room` and
`sonos.radios` (the chosen channels' keys, comma separated, as in
`RADIOS` in `components/sonos_parse.c`).

### Satellite

MET Norway's latest Meteosat image of Europe (a new one every 15 minutes),
under **Andre skjermer → Satellittbilde** on the setup page:

- **Vis Europa** (and **i automatisk bytte**) adds one screen with the whole
  image, after the calendar.
- **Satellitt** under a location adds a close-up around it, with a ring on
  the location. **Forstørrelse i nærbildene** blows it up 3 times (about
  2000 km across) or 2 times (about 3200 km, sharper); an image pixel is
  about 8 km, so more would only be blur.
- The infrared image is shown day and night. With **Synlig lys når det er
  lyst**, the visible-light image is shown instead while the sun is at least
  5° up over all of Europe (if that screen is shown) and at every location
  with a close-up - one kind for all of them, as each fetch fills every view.

The image is decoded as it streams in, so the ~1 MB file is never held;
Europe takes 360 KB of PSRAM (256 colours, a palette per kind of image fitted
by `scripts/build_sat_palette.py`), each close-up 80 KB (180 KB at 2 times),
taken on the first fetch and given back if PSRAM runs short while no
satellite screen shows (the image is then fetched again on coming back). MET
doesn't document the image's projection: `scripts/fit_satellite.py` fitted
one to the coastline drawn on it (within about a pixel over Norway); run it
again if MET changes the image.

### ISS

Where the International Space Station is now, over a map of the world,
under **Andre skjermer → Romstasjonen ISS** on the setup page (**Vis
romstasjonen**, and **i automatisk bytte**); one screen, after the
satellite image. On it:

- the station, with the last time round (one orbit, about 93 minutes) as a
  white line behind it and the next as yellow dots ahead;
- a ring around it where it is above the horizon - the ground it can be seen
  from (in the dark, with the station in sunlight);
- day, twilight (the sun up to 6° and 12° below the horizon) and night on
  the map, redrawn every two minutes;
- the location chosen under **Sted på kartet** (the first unless changed,
  or none) as a dot with its name;
- when the station next passes over that location (more than 10° above
  the horizon, below which houses and trees hide it), how high it goes, and
  whether it can be seen - the sky dark there (the sun 6° or more below the
  horizon) and the station in sunlight - or why not ("i jordskyggen", "for
  lyst til å sees"); if it can't, a second line says when it next can
  ("Kan sees neste gang fredag 05:51–05:57, 67° høyt"), looking 4 days
  ahead. A pass that can be seen is given as the part that can. Worked out
  on the display from the same orbit (`main/iss_pass.c`; the host tests
  check it against Skyfield to a few seconds), again when a pass is over;
- its height, speed, position, and whether it is in sunlight or the earth's
  shadow; "Banen er fra ..." in orange if the orbit held is over three days
  old.

The orbit is the station's two-line elements (TLE) from
[Celestrak](https://celestrak.org/NORAD/elements/gp.php?CATNR=25544&FORMAT=TLE),
or, if Celestrak doesn't answer within 30 s (it sometimes takes 10-20),
ARISS's copy ([live.ariss.org](https://live.ariss.org/iss.txt)); fetched
every 6 hours while the screen is on show (a failure is tried again after a
minute, then every 5) and kept in NVS, so after a restart the screen shows
the orbit at once without fetching it again. It is worked out on the display with SGP4
(`components/sgp4.c`, the near-earth part of Vallado's revision; the host
tests check it against python-sgp4 to the metre). The station moves about a
pixel in 5 seconds, so it is moved on that often. The map is Natural Earth's
1:50m land less its largest lakes (public domain), built into the firmware as
`components/world.bin` (80 KB: 800 × 400, how much of each pixel is land in
2 bits) by `python3 scripts/build_world.py`, and shaded into a 16-colour
image of 160 KB of PSRAM, held only while the screen is on show.
In backups: `iss.show`, `iss.rotate`, `iss.location` (1 = the first, 0 = none).

### Pictures

Pictures from a microSD (TF) card in the display, one at a time in random
order (each once before any comes again), under **Andre skjermer → Bilder**
on the setup page (**Vis bildene**, **i automatisk bytte**, and **Bytt
bilde**: every 10 or 30 seconds, every minute, or every 2, 5 or 15
minutes); one screen, after the ISS. Each is shown whole, centred on black.
Without a card the setup page says the screen needs one and greys out
whichever of the two choices is off, so it can't be turned on; one that is
on can still be turned off, so a card taken out doesn't leave the screen
stuck in the rotation.

Pictures are added and deleted on the **Bilder** page (`/bilder`, linked
from the navigation page and the setup page), from files (several at
once). Each picture is shown first as the screen will show it,
one at a time, to choose how: **Vis hele bildet** (shrunk to fit, both
sides a multiple of 8, black around it where the shape differs) or **Fyll
skjermen** - drag the picture to choose which part shows, and zoom in up
to 4 times with the slider, the mouse wheel or two fingers. **Last opp**
sends it as adjusted, **Hopp over** leaves it out, and **Last opp resten
uten å justere** sends it and the rest in the same mode, filled from the
middle. The mode last chosen is kept for next time (in the browser). The
browser makes each picture to that and sends it as a JPEG of some
100-250 KB, so the display never has a large photo to decode. What the
browser can't read (HEIC outside Safari, for one) is refused with a
message. (Adding a picture from an address, fetched by the display, was
taken out in 1.39.0.)

The card can be exFAT (as cards over 32 GB come), FAT32 or FAT16, with an
MBR or a GPT partition table (as some computers and tools write), so it works as it comes out of the
pack; NTFS isn't read. ESP-IDF's FatFs has no setting for exFAT and is
built without GPT, so `components/fatfs` builds it with both on (see its
README.md). A card in the slot that can't be read is told apart from no
card: the log names what is on it, and the screen, the setup page and
`/bilder` say to format it. The pictures are in the card's `BILDER` folder, named
`B0000001.JPG` and up; JPEGs copied there from a computer are shown too, by
their own names (long ones, in UTF-8, up to 63 bytes), if at most 1.5 MB and no more
than 8 times the screen's size (a 12 MP photo of 4000 × 3000 is, as 640 ×
480; one on its side, 3000 × 4000, isn't). Up to 1000 pictures.

#### Sharing pictures

Displays can share pictures with each other through the update site, in
groups (`familien`, `hytta`) set up there. Only displays approved on the
Pi may share or download, and a display sees only the groups it is in.

On the **Bilder** page, the **Deling** section says where the display
stands. The first time it is opened, the display asks the site to join
(`GET deling/meg`), and is then *waiting* until someone approves it on the
Pi; with `NTFY_TOPIC` set, that is pushed. Once
approved, each picture of the display's own has **Del** (or **Del med
<gruppe>** with more groups) and, once shared, **Slutt å dele**, and the
editor has **Del med** to share pictures as they are added (the choice is
kept in the browser). The site keeps the picture's name on the card, so a
picture isn't shared twice, and one still shared after it was deleted from
the card is listed under **Deling** to stop sharing it.

With **Last ned bilder som andre skjermer deler** on (**Andre skjermer →
Bilder** in the setup page; off unless turned on), the display downloads
what others share with its groups - or only those in **Fra gruppene**
(`familien, hytta`; empty for all) - onto the card as `D<id>.JPG`, two
minutes after a start and every 30 minutes, 40 at a time, and deletes those
no longer shared. It skips its own and stops when the card has 1,000
pictures or less than 64 KB free. A shared picture deleted on the **Bilder**
page (**Fjern**) isn't downloaded again: its id goes in `BILDER/SKJULT.TXT`.
Turned off, nothing more is downloaded, and what was stays on the card
until deleted on the **Bilder** page. **Kallenavn** (up to 40 bytes, e.g.
`Mormor`) is sent to the site with the display's name, and shown with the
pictures it shares on the **Bilder** page of the displays that download
them (*Delt av Mormor*; *Delt av en annen skjerm* without one). The
receiving display keeps who shared what in `BILDER/DELT.TXT`, brought up to
date at each download round, so a changed nickname shows within half an
hour. A nickname an approved display already has isn't given to another
(compared without case and spaces): the **Bilder** page then says
*Kallenavnet brukes allerede av en annen skjerm*. The admin page and
`skjermer` show it beside the name. In backups:
`pictures.share_download`, `pictures.share_groups`,
`pictures.share_nickname`.

How the site knows it is a display: the firmware is public, so no secret
can be built into it, and the OTA key's public half can only check
signatures, not make them. Each display instead makes its own ECDSA P-256
key the first time (`main/display_key.c`; the same key as for error
reports, in NVS, never sent) and signs every request over the method, the
path after `deling/`, the time, a random nonce and the body's SHA-256
(`components/share_util.c`): headers `X-Deling-Nokkel` (public key, DER,
base64), `X-Deling-Tid`, `X-Deling-Nonce`, `X-Deling-Signatur`. The site
(`server/deling/deling.py`) takes a request only if the signature holds,
it is at most ten minutes old (the display must have set its clock) and the
nonce is new, and - but for joining - the key is approved and in the
group. Approving each key is what keeps everyone else out. Over the LAN's
`http://` address the pictures travel unencrypted; through the tunnel,
over HTTPS.

Displays are approved on the admin page, **`/deling/admin/`** on the update
site (`http://192.168.0.119:8070/deling/admin/`, or the tunnel's address):
waiting displays with their name and key, a field for their groups and
**Godkjenn**, **Avvis** and **Glem**; approved ones with their groups to
change and **Slett bildene den har delt**; every shared picture by group,
with **Slett**; and **Bytt passord**. The first time it is opened, it asks
for a user name and a password (at least 10 characters) - from the home
network only, as nginx tells it whether a request came through the tunnel
(`X-Tunnel`, from Cloudflare's `CF-Connecting-IP`), so nobody outside can
choose them first. After that, logging in works from anywhere. The password
is kept as scrypt with a salt in `admin.json` beside the pictures; a login
gives a session cookie for 12 hours since last use (HttpOnly,
SameSite=Strict, Secure through the tunnel), each form carries the
session's own token, and five wrong logins from one sender in 15 minutes
(30 from all) stop further tries for a while. Changing the password logs
out other sessions. Forgotten it: `docker compose exec deling python -I
/app/deling.py nytt-passord`, then choose new ones from the home network.

The same can be done from the command line on the Pi, in `server/`:

```bash
docker compose exec deling python -I /app/deling.py skjermer      # the displays and their keys
docker compose exec deling python -I /app/deling.py godkjenn a7323adb familien,hytta
docker compose exec deling python -I /app/deling.py grupper a7323adb familien   # change its groups
docker compose exec deling python -I /app/deling.py avvis a7323adb  # no longer share or download
docker compose exec deling python -I /app/deling.py glem a7323adb   # forget it; it may ask again
docker compose exec deling python -I /app/deling.py bilder [gruppe] # what is shared
docker compose exec deling python -I /app/deling.py slett <id>      # one picture
docker compose exec deling python -I /app/deling.py slett-fra a7323adb  # all a display shared
```

A key may be given by its first digits; **Deling** on the display's
**Bilder** page shows its key while it waits. The site decodes each shared
picture (Pillow, JPEG only, at most 40 MP) and keeps a new one made from
it: upright, at most 800 × 480, without EXIF (where a photo was taken stays
with whoever took it). It keeps them in `server/delte-bilder/`
(`MULTIDISPLAY_SHARED` for another place) - `skjermer.json`, `bilder.json`
and `bilder/<id>.jpg` - and takes at most 3,000 pictures or 2 GB in all,
100 a day from one display and ten new displays a day; a display not yet
approved may change its name at most every ten minutes, and a rejected one
not at all. nginx takes GETs
and POSTs of at most 2 MB at `/deling/`, 60 a minute (30 at once) from
one sender.

Memory: one 800 × 480 picture (750 KB of PSRAM) while the screen is on
show, given back on any other, and the file being decoded (~200 KB) for a
moment. The card is mounted the first time it is needed and checked before
each use, so it can be put in or taken out while the display runs; without
one, it is looked for at most every 10 seconds.

The slot is wired on the board as SPI on GPIO 11, 12 and 13, with the
card's chip select on the CH422G expander's EXIO4, which is held low for
good (`components/sd_card.c`), confirmed with a 64 GB card. A picture is
read from the card, the card let go, and then decoded with no lock held, so
taps and the web pages go on meanwhile; the page's pictures are likewise
read whole before they are sent.
In backups: `pictures.show`, `pictures.rotate`, `pictures.seconds`.

### Alarms

Up to three alarms, each starting a radio channel on a Sonos speaker, set
on **`/alarmer`** (**Alarmer** at the foot of the navigation page): for
each, whether it is on, the time of day (24-hour, typed as on the setup
page), the days of the week, **Hver uke** or every other week - **med
denne uken** or **med neste uke**, with their week numbers - the channel
(any of the built-in radio channels, not only those chosen for the Sonos
picker), the room (from the rooms the display has found; the page looks
for them if it knows none yet) and the volume (1-100): **Straks**, or
rising from a **Startvolum** to the **Sluttvolum** over 30 s to 30 min
(set every 3 s). Saving writes NVS
(namespace `alarm`) at once, no restart; each form carries the list's
generation, so one changed in another browser meanwhile is refused. The form for a new one is folded under **Legg til en alarm**
(open when there are none), so it isn't taken for a saved alarm.

**Hopp over neste** under an alarm leaves out its next ring (and **Ikke
hopp over likevel** takes that back); the skipped time is kept with the
alarm, so it lapses by itself once past, or if the time is changed.
**Pause** at the top stops all of them up to and including a date (a
holiday); the next ring shown is then the first after it.

Every other week alternates on the weeks counted from 1970, not on the
ISO week number, so it keeps alternating across New Year (2026 has a week
53, followed by week 1). A time skipped by summer time rings at the hour
after; one that comes twice rings once.

A task of their own rings them whatever screen is on show and however long
the weather task waits for a server, and with the
screen off for the night: each time round it starts an alarm due since it
last looked, and it comes round in time for the next one. Starting one
takes the room out of any group (so it plays alone), sets the volume, then
plays the channel's own stream - not the update site's pausable copy, so
an alarm doesn't depend on the Pi - with its logo. A start that fails (no
speaker found, the network) is tried every 20 s for five minutes. After a
restart, alarms due in the last three minutes still ring; the time last
looked is kept over a restart in RTC memory, so none rings twice, and with
it a snooze, a fade-in and the ring on show, which go on after it. The
nightly restart waits for an alarm that rings or is snoozed. The
alarms ring whether the screen below is shown or not.

A ring lights the display, as a touch does (also at night, for the
night-wake minutes), and shows the alarm screen if it is one of the
screens, with a panel over the cards: the time, the channel and the room,
and two big buttons, **Slumre 9 min** (stops it, and rings it again nine
minutes later, fade-in and all) and **Stopp**. While snoozed, the card
says "Slumrer til 06:39" and its button **Stopp** calls the snooze off.

The alarm screen (**Andre skjermer → Alarmer**: **Vis alarmene**, **i
automatisk bytte**; one screen, after the pictures) lists them: the time,
the days, the channel, the room and the volume, and when each next rings
(or "Av"). **Test** starts the channel in the room at the (end) volume,
without the fade-in; the button then reads **Stopp** (for an hour, or till
pressed), as it does after an alarm has rung. What went wrong, if anything
("Fant ikke høyttaleren ..."), shows at the top for 15 s.

An alarm that can't be started (the speaker not found, Sonos not
answering) is tried again for five minutes; if it still won't, its card
says so in red ("Startet ikke 06:30: Fant ikke høyttaleren Soverom.") for
12 hours, or till it rings or a **Test** works, and the display lights on
the alarm screen, so whoever wakes sees why there was no radio. The ring's
panel also goes by itself when the alarm is stopped elsewhere (the Sonos
app, the speaker's own button): the screen asks the room every 30 seconds
while the panel is up.

The scheduling is plain C (`components/alarm_sched.c`), tested on the host;
the page, the ringing and the screen are `main/alarm.c`. In backups:
`alarm_screen.show`, `alarm_screen.rotate`, and `alarms` - a list of
`{on, time: "06:30", days: [1-7, Monday 1], every_weeks: 1|2,
week_parity, volume, start_volume, fade_s, room, radio}` (a 1.43 backup,
without the last two, gives the volume at once); a backup without
`alarms` keeps those there are. A skip and the pause are not in backups.
Alarms saved by 1.43 (NVS key `list`) are read and saved anew under
`list2`.

### Downloads kept on the memory card

With a card in the display, some downloads are kept on it so they needn't
be fetched again (`components/sd_cache.c`). The card is optional: without
one, or with one that can't be read or has under 64 MB free, nothing is
kept and everything is fetched as before. They are in the card's `CACHE`
folder, apart from the pictures, and may be deleted at any time.

- **The rain radar's frames** (`CACHE/RAIN`), as the rain levels of the
  part of the image shown (12-80 KB each), named for the image's time and
  the crop. MET's image of a given time never changes, so the hour before
  the latest image is read from the card rather than fetched again when the
  radar comes back after the 15 minutes it keeps its frames in PSRAM, or
  to a location whose frames another rain location's took the place of.
  Tried on the display: the hour's 12 older frames came in 3 s from the
  card against 11 s (2 MB) over the network. The latest image is always
  fetched. Frames are written only as the radar lets them go (from 1.38.1;
  1.38.0 wrote each as it came): every write is a moment where a power cut
  can damage the card's file system, pictures and all, so nothing is
  written while the screen shows or while it comes round again within the
  15 minutes - and so they aren't there after a restart. Up to 48 files,
  16 MB.
- **Covers and logos** (`CACHE/COVER`), as fetched, for 30 days: Spotify's
  covers (its image addresses name one picture for good), the Sonos
  screen's covers of tracks from the queue, the radio proxy's covers
  (`art/<hash>.jpg`) and the music pickers' tiles; our radio channels'
  logos and the radio page's sheet of them (`tiles.bin`) for 7 days, as
  they can be made again at the same address. A sheet that lacks a
  channel asked for is fetched again at once (at most once a day), the
  card's kept if that fails. Not a speaker's cover of a stream, line-in,
  TV or AirPlay (`/getaa?...&u=x-sonosapi-stream:...`, `sonos_art_stable`),
  whose address stays while the picture changes. A picker's tiles that
  are on the card are all drawn with one redraw; the rest come over the
  network, each drawn as it comes, and aren't looked for on the card again
  that visit. Only what starts like a picture (or the logo sheet) is kept, so
  an error page isn't. Up to 1000 files, 64 MB.

Each file holds the key it was kept for, when, and the data's length and
CRC-32 (`components/cache_util.c`, host-tested), and is written under a
`.TMP` name and renamed, so a file cut short by a power cut is never used.
A file kept before the clock was set has no age to go by, and is fetched
again once the clock is set.
Each kind is counted once after each mount (`sd_card_mount_count`, so a
card swapped while the picture screen had it is counted afresh), and when
it passes its cap the oldest are removed down to 80 %. A cover read is
dated anew (at most daily), so the ones used most go last. Without a card,
a try to mount one takes a moment and holds the weather task, so the cache
leaves the card alone for 5 minutes after a failed try, then twice as long
each time up to an hour (unless the picture screen mounts one meanwhile).

### Night

Under **Visning → Natt** on the setup page, **Nattmodus** with its **Fra**/**Til**
times (local time, default 22:00–07:00) either dims the screen (**Demp
skjermen**: a dark layer over it, as the backlight can't be dimmed) or
switches it off (**Slå av skjermen**). When it's off, a touch lights it for
**Lyser etter trykk** (1, 2, 5, 10, 15 or 30 minutes, default 2; in backups
as `night.wake_minutes`); so does picking a screen over the web. That touch
only wakes it.
While it's off, the automatic rotation stands still and nothing is fetched
at all - only the clock keeps itself set by NTP, and the firmware update
check is still made at its time. Lighting it (in the morning, or by a touch)
refreshes the screen on show at once. The one exception: firmware installed
while the screen is off keeps fetching until something has worked, as that
is what proves the update good (else the nightly restart would roll it
back).

When a fetch fails, the air quality, pollen and satellite image are asked
for again once after a short wait (30 s, 1 min), then only every 5 minutes;
with a satellite image still on show, after 5 minutes from the first.

### Public transport departures

Tick **Avganger** for a location to give it a departure board: realtime
departures from [Entur's Journey Planner](https://developer.entur.no/pages-journeyplanner-journeyplanner),
the next two per line and direction,
under a large 24-hour clock. Refreshed every 30 seconds while on screen; the
"N min" countdowns tick between refreshes. Times without realtime data are
dimmed, cancelled departures say *Innstilt*. Trains show their track
("Oslo S (Spor 2)"); buses leave out their stop position ("Fornebu" rather
than "Fornebu (F)"). A bus in place of a train (Entur's
`railReplacementBus`) is listed in the train's row with its time in orange,
and the row says *Buss for tog*. When the rows don't fit, they are first drawn closer
together, then in two columns. There the times say "11 m" rather than
"11 min" and destinations are cut short to fit.

The stops and lines go in the location's **Avganger (holdeplasser og linjer)**
field as one line of text:

```
58366=RUT:Line:31/out,RUT:Line:25;6505;58858=VYG:Line:R31/v502
```

Stops are separated by `;`. Each is a stop place ID (a bare number means
`NSR:StopPlace:<number>`), optionally followed by `=` and the line IDs to
show, comma-separated; a line ID ending in `/in` or `/out` shows only that
direction, and a stop without lines shows all of them. Trains (Vy) have no
in/out direction in Entur's data, so their direction is `/v<stop>`: only the
departures that call at that stop place later on (`/v502`, Hakadal, keeps
the northbound trains at Nittedal; `+` joins more than one). Replacement
buses take the roads and call at none of the stations, so they count as
going that way if a later stop of theirs is well nearer the via stop than
this one (within three quarters of the distance). At most 4 stops
and 8 lines per stop.

`@<hours>` after a stop (`6505@2=…`, at most 12) shows its departures from that long
from now rather than from now, for the way home from where you are going; its
heading then says from when ("Fra kl. 17:35: Oslo bussterminal"). **Vis avganger
fra** on the stop in the picker sets it. In a group of your own whose stops start at different times, the
later rows say so themselves ("Fra 17:35: Fornebu").

Lines can also be gathered under headings of your own, across stops, such
as "Til jobb": an entry starting with `#` names them (`|` between names, at
most 6), and a line (with its direction) ending in `#<n>` goes under name
`n`. A line can be listed once per direction, each under its own heading:

```
#Til jobb|Hjem;4740=RUT:Line:385/in#1,RUT:Line:385/out#2,RUT:Line:390/in;58858=VYG:Line:R31/v530#1
```

The headings come first on the board, in their order, and the lines in
none stay under their stop's name. The text holds up to 399 characters.

You rarely need to write it by hand: below the field the setup page has a
departure picker (`components/setup_departures.js`, served as `/dep.js`). Search for a stop (nearest the location's coordinates
first), tick lines (none = all) and, for a line, a direction (none = both);
the field fills in as you go. Under **Grupper** you name the headings, and
each ticked line or direction then gets a choice of heading. For trains the picker works out the directions
from the order of the stops and names them by where the trains go. The picker calls Entur from the browser, so it
needs internet and doesn't work on the device's own setup WiFi.

### The navigation page

**`http://<name>.local/`** (`http://multidisplay.local/` unless renamed) has
a button for each screen the display has, grouped by location as a tap
steps through them, with the one on show marked (checked every 5 s, so taps
on the display show too). A press switches the display as a tap on it would:
the automatic rotation waits until the display has been left alone for its
idle time. Touching the display works as before. While the picture screen is on
show, **Velg bilde** under the screens has the card's pictures (those small
enough to show), the one on show marked: a press shows that one at once
and holds it - the timer doesn't change it - until another is pressed,
**Tilfeldig rekkefølge igjen** is pressed, or another screen is shown
(`POST /nav` with `bilde=<name>` or `tilfeldig=1`, only while the picture
screen is on show; `/nav.json` then has `bilde` and `holdt`). The list is
fetched again at most once a minute while the page is open. Under the screens,
**Slå av skjermen** switches the screen off as the screen menu's button does
(till a touch); while it's off the button reads **Skjermen er av - slå den
på** and lights it (as does pressing a screen). The setup page is a link
away, at **`/oppsett`**, as are the alarms (**Alarmer**, see [Alarms](#alarms)), and so is the usage guide (**Brukerveiledning**):
`bruk/` on the update site, next to the manifest of the display's update
address (`https://multidisplay.erlandsen.dev/bruk/` for the default). **Vis navigasjonssiden** under **Vedlikehold →
Navigasjonsside** turns it off, and / is then the setup page (per display,
so not in settings backups).

**Meld fra om feil** below the screen buttons takes a screenshot of the
display as it is now and shows it, with a box for what is wrong (it may be
left empty). **Send feilmeldingen** gives the screenshot (packed as a PNG
by the browser), the text and the screen on show to the display
(`POST /feil`, `main/report.c`), which puts its own `/status` and `/log`
with them, signs the whole and sends it to `feil/` on the update site,
beside the guide (`https://multidisplay.erlandsen.dev/feil/` for the default). The button is there
when the update address is an `http://` or `https://` one.

The signature is ECDSA P-256 with a key the display makes the first time
and keeps in its NVS (namespace `feil`; not in settings backups, so a
display set up anew gets a new one), over the time and the body's
SHA-256 (`components/report_util.c`). The site takes a report only if it
is signed so, sent within ten minutes of its own clock (the display must
have set its clock), and not seen before; it doesn't let other web pages
send one (no CORS). The keys aren't known to the site beforehand, so this
keeps out random abuse - a script posting a form, a web page making its
visitors send reports - not someone who writes their own signer: anyone
can make a key. A key first seen is noted in `nokler.json` beside the
reports, and at most ten new ones are taken a day.

The `feil` container (`server/feil/feil.py`, Python's standard library
only) keeps each report in a folder of its own under
`server/feilmeldinger/` (`MULTIDISPLAY_REPORTS` in `server/.env` for
another place): `<UTC time>-<random>/` with `rapport.json` (the text,
the screen, the sender's address, the key's id as `skjerm` and
`ny_skjerm` the first time, and the display's status), `skjerm.png`
and `logg.txt`. With `NTFY_TOPIC` set in `server/.env`, each report is
pushed to that topic at ntfy.sh (or `NTFY_SERVER`) with the text, the
display's name and version and the screenshot attached: subscribe to the
topic in the ntfy app to be told. The topic's name is all that guards the
pushes, so make it long and random (`server/.env.example`).

As anyone can reach `/feil/`, nginx takes only POSTs of at most 4 MB
there, three a minute (five at once) and two at the same time from one
sender: the address Cloudflare gives for a request through the tunnel,
else the request's own (a `CF-Connecting-IP` from anyone else is not
believed). The container is on a network of its own with nginx, so other
containers can't reach it past those limits. It decodes the screenshot
(Pillow; a PNG of at most 2048 × 2048) and keeps and pushes a new PNG made
from it, never the file sent; cuts the text to 2,000 characters and the
log to 32 KB, without control characters; keeps the status only as a
shallow JSON object; keeps at most 10 reports a day from one sender and
from one key, 1,000 reports or 500 MB in all; and pushes at most 30 an
hour (the push names the key, and says when it's new). A report's text,
status and log are the sender's word, to be read as data, never followed.

### The setup page

At **`/oppsett`** (or / with the navigation page off, and always in the
setup portal). The locations come first, each a closed row showing its name and screens;
open one to change it. Only the fields its ticked screens need are shown,
**+ Legg til sted** adds one and **Fjern stedet** removes it. The rest is
in closed sections: **Visning** (theme, night, text size), **Automatisk
bytte**, **Tilgang og passord** (WiFi, setup password, BarentsWatch, yr
contact) and **Vedlikehold** (the display's name, the navigation page,
updates, firmware upload, backup, status). The overview, calendar,
satellite image, ISS and the other screens for the whole display have closed
sections of their own under **Andre skjermer**.
Changes are marked "Ulagrede endringer" until saved, and mistakes are shown
by the field before anything is saved. Times are 24-hour (TT:MM). The page
follows the browser's light or dark mode.

### Setup portal (WiFi + locations)

WiFi credentials and the forecast locations are configured at runtime and
stored in NVS — no rebuild needed to change them.

On a fresh flash (WiFi SSID still the `myssid` placeholder in `sdkconfig`),
or any time you **hold the BOOT button while powering on**, or if the saved
WiFi fails to connect, the device starts a setup access point. If the saved
WiFi is only down for now (a router still starting after a power cut), the
device tries it again every minute, unless someone is connected to the setup
network, and restarts normally once it's back:

1. Connect a phone/laptop to the WiFi network **`Værtavla-XXXX`** (open).
2. A "sign in to network" page opens automatically (captive portal); if not,
   browse to **`http://192.168.4.1/`**.
3. Pick your WiFi network, enter the password, then fill in one or more
   **Sted** blocks (name + latitude/longitude). Leave a block empty to
   skip it. Press **Lagre og start på nytt** — the device reboots and connects.

Once connected, the same page is reachable at `http://<name>.local/oppsett`
(`http://multidisplay.local/oppsett` unless renamed) or the device's IP on your LAN
(in the router's client list, or the serial log: `Got IP: …`) for later
edits.

The page can have a password (**Passord for oppsettsiden**; none by default).
It covers both pages, the screenshot, the diagnostics and firmware updates.
In a browser, the pages ask for it once: the browser is then kept logged in
by a cookie for a year, or until the password changes or **Logg ut** on the
navigation page is pressed. The cookie holds an HMAC-SHA256 of the password
under a random key kept on the display, not the password, and scripts in
pages can't read it (HttpOnly) or send it from other sites (SameSite).
curl and scripts give it as HTTP Basic, with any user name
(`curl -u x:PASSWORD …`). It travels unencrypted, so don't reuse an
important one. It is kept as a salted hash (PBKDF2-HMAC-SHA256, 10,000
rounds: `$p1$<salt>$<hash>`), not as typed; a password saved by 1.46 or
before is hashed at the first start of 1.47, which logs browsers out once
(the cookie is made from what is kept); going back to 1.46 then needs BOOT
held at power-on, and the password set again. After a wrong password the display checks no other for a
second (429 meanwhile).

The display only answers requests addressed to it: its IP, or its name
alone or as `.local`, `.lan`, `.home`, `.home.arpa` or `.localdomain`.
That stops another web site from reaching it by making its own domain
point at the display's address (DNS rebinding). Holding BOOT while powering on
opens the setup network without it. Saved passwords and secrets are never
shown in the page: leave a field blank to keep what's saved.

### Build-time seed defaults

The values under `idf.py menuconfig` → `MultiDisplay Configuration` only
pre-fill the portal form (and let you skip the portal by setting a real
`WiFi SSID`). The **YR API User-Agent** is the fallback used when no contact
email is set on the setup page — api.met.no's
[Terms of Service](https://developer.yr.no/doc/TermsOfService/) reject a
missing/generic User-Agent with `403 Forbidden`; use something like
`MyDevice/1.0 myname@example.com`.

`sdkconfig` is **not committed** (see `.gitignore`); `sdkconfig.defaults`
holds the shared build settings and regenerates a fresh `sdkconfig` on first
build.
