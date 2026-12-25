# Lessons learned

From the work on firmware 1.0.0–1.3.0 (September 2026): automatic updates,
diagnostics, the Norwegian setup page, host tests and the air screen. What
went wrong, why, and what to do next time.

## Checks before calling a change done

- [ ] **Internal RAM:** compare `idf.py size` (the DIRAM line) with the
  previous release, and look at `/status` (free and lowest internal DRAM)
  after a few minutes on the device. Large static arrays get
  `EXT_RAM_BSS_ATTR` (PSRAM) from the start. A task stack in PSRAM only
  for tasks that never call OTA functions or memory-map flash. After moving
  anything to PSRAM, watch the rain radar for a few minutes (PSRAM
  bandwidth feeds the display).
- [ ] **Dependencies:** read the `dependencies.lock` diff after adding or
  changing a component, and pin anything the build is sensitive to.
- [ ] **Sequences, not just features:** test what people do in a row -
  above all "install an update, then save or restore settings within 20 s",
  and a power cut or restart in the middle of things.
- [ ] **Real settings:** test with the display's actual settings (21 px text,
  five locations, night mode on) as well as the defaults.
- [ ] **Restart reason:** after installing or restarting, `/status`
  should say "omstart fra programmet", not a watchdog.
- [ ] **Stacks:** when adding work to a task, check its stack size; anything
  that writes flash or logs needs more than 2 KB. When a struct grows,
  look for it as a local on a task stack.
- [ ] **The new version is running:** after installing, check the version
  in `/status` (and that there's no crash dump) before testing on it.
- [ ] **Widest content:** size text columns for the widest possible value
  ("WWW", "-88°"), not a typical one, measured with `draw_text_w` at the
  font size set; a `draw_text` that is too narrow wraps onto the next line,
  so text of unknown length goes through `draw_text_fit`.
- [ ] **Tests prove what they claim:** start from a clean state (erased slot,
  empty cache), and check that a "refused" case fails for the intended
  reason.
- [ ] **CI steps run locally first,** exactly as written in the workflow
  (fresh clone, same flags).
- [ ] **Host tests** (`make -C test/host`) pass, with new ones for new
  parsers or helpers.
- [ ] **Norwegian** for everything a user sees.
- [ ] **Server tests:** a change to `server/veg/veg.py` runs its tests,
  `docker exec -w /app multidisplay-veg python -m unittest test_veg`; one to
  `server/deling/deling.py` runs `test_deling.py` beside it, in a throwaway
  container with a data folder of its own.
- [ ] **A code review before publishing:** review the release's diff
  (`/code-review` over the commits since the last tag) before
  `scripts/publish_firmware.py`, and fix what it finds first. The reviews
  of 1.42 and 1.43.0, made after they were out, found seven bugs each.

## What went wrong

### An update could be undone by saving settings

Restarting from the setup page before the new firmware had completed its
first full pass (~20 s) made the bootloader roll it back. The fix - mark
the firmware good before a setup-page restart - ran inside the `reboot`
task, whose 2 KB stack then overflowed when the marking wrote flash and
logged (found from a crash dump in 1.3.0; now 4 KB).
*Lesson:* the fix for one sequence created a crash in the same sequence.
Test the sequence again after fixing it, and size stacks for what the task
now does.

### 11.8 KB of internal RAM went unnoticed

The 1.1.0 features (route cache, update offer, log line, crash dumps, mDNS)
added 11.8 KB of static internal DRAM, and the lowest free point fell from
18 KB to 8 KB - near where WiFi starts failing. Only `/status` revealed it.
Moving ~16 KB of large static arrays to PSRAM, and binary crash dumps
(smaller interrupt stacks), left more room than before: ~90 KB free, lowest
~52 KB.
*Lesson:* measure per feature; PSRAM for big statics by default.

### Adding mDNS upgraded LVGL

Adding `espressif/mdns` made the component manager re-resolve, pulling in
LVGL 9.6, which `esp_lvgl_adapter` 0.5.3 can't patch - the build broke.
LVGL is now pinned to 9.5.0.
*Lesson:* dependency changes ripple; read the lock diff.

### A test that tested the wrong thing

An "unsigned" image passed the signature check. The same slot had just held
the identical signed image, and writing sequentially never erased the old
signature sector, so it verified the identical content. Not a way to
install foreign code, but the test proved nothing. The writer now erases
the image area plus one sector first.
*Lesson:* clean state before a negative test.

### Layout only right at the default font

At the configured 21 px text the aircraft table had no room for the route
column, so routes never showed. Night mode also paused the rotation used to
reach a screen during a test.
*Lesson:* test at the real settings.

### CI failed on GitHub but not on the Pi

The workflow cloned ESP-IDF without submodules; cJSON is one, so the host
tests couldn't compile there, while the Pi has a full ESP-IDF.
*Lesson:* run workflow steps locally as written.

### A bigger struct overflowed a task stack

Adding the daily summaries to `yr_forecast_t` (1.4.0) crashed the weather
task at start: `resample_uniform_time` copied a whole forecast into a local
variable, ~7 KB before and ~7.6 KB after, on an 8 KB stack. The bootloader
rolled back to 1.3.0 - which then applied a settings backup meant for 1.4.0
and quietly dropped the settings it didn't know. The copy now lives in
PSRAM.
*Lesson:* when a struct grows, look for it as a local variable (and as a
value copy) on task stacks; after installing, check that `/status` really
shows the new version before testing anything on it.

### Restarts hung on core 1

Since at least 1.4.0, about one restart in three (after an update, a saved
setting or a restored backup) hung inside `esp_restart()` until the RTC
watchdog reset the chip: `/status` said "vakthund i maskinvaren" instead
of "omstart fra programmet". It went unnoticed because the new firmware
still came up. The serial log showed WiFi shutting down and then nothing
until `RTCWDT_RTC_RST`; logging the core showed every hang came from a
restart task that ran on core 1. Restarting from core 0 never hung, so
`restart_device()` (components/restart.c) now hands the restart to core 0.
*Lesson:* after installing, read the restart reason in `/status`, not just
the version. A serial log is easier to get than it looks: open the port
with DTR and RTS off and keep it open, since opening it resets the board.

### Measure text with the widest letters

The route column was measured with "BGO", and "BOO" didn't fit ("O" is
wider than "G"). It is now measured with "WWW", the widest any code can be.
*Lesson:* size columns for the widest possible content, not a typical
example. The same happened again on the tide screen: its time column was
measured with "søn 88:88", and "man 02:43" wrapped ("m" and "0" are
wider). It now measures the widest weekday with the widest digit.

### A form bug that tests found

The setup page's form parser cut values before URL-decoding them, so names
with æøå (6 bytes each when encoded) were cut short and could end in a
broken escape. Found while writing the host tests; fixed by decoding first
and cutting at a whole UTF-8 character.
*Lesson:* pure code with small tests catches bugs a device test won't.

### Times couldn't be typed on a phone

The setup page's time fields (night mode, update check) asked for "TT:MM"
with `inputmode=numeric`, which on phones gives a number pad without ':'.
Tested only in a desktop browser, so nobody noticed until the user tried on
a phone. 1.6.1 also takes 2230, 930, 22.30 and 22,30 (on the page and in
the device's parser) and shows them as 22:30.
*Lesson:* check a field's keyboard (`inputmode`) against what it must
accept, and try the setup page on a phone.

### A PSRAM stack and the flash cache

In the October 2026 memory review the weather task's stack was moved to
PSRAM: ESP-IDF's code showed that, with the app running from PSRAM, flash
reads and writes leave the cache on (`SPI_FLASH_CACHE_NO_DISABLE`), and the
LVGL task already read fonts from flash on a PSRAM stack. The device then
crash-looped a few seconds after every start: `keep_firmware()` calls
`esp_ota_get_state_partition()`, which *memory-maps* the otadata partition,
and mapping still freezes the cache and asserts that the stack is internal.
The crash dump showed it at once; the weather task and the web server
(update and restore handlers) went back to internal stacks.
*Lesson:* "flash access" isn't one thing - reads and writes, mapping and
OTA calls behave differently. Before moving a task's stack to PSRAM, follow
every flash call it can make (OTA functions map flash), and flash the device
and watch `/status` for a few minutes before building on it.

### PSRAM is shared with the display

Moving work into PSRAM (LVGL's allocations, and WiFi's code by turning
off its IRAM options) freed ~100 KB of internal RAM in 1.4.3 - and made the
picture jump sideways now and then on the rain radar, which redraws every
500 ms. The RGB panel is fed from its frame buffer in PSRAM through two
small bounce buffers refilled in an interrupt; with more traffic on PSRAM a
refill came late. 1.5.1 doubled the bounce buffers to 20 lines, made the
panel resynchronise every frame, and put WiFi's code back in IRAM.
*Lesson:* internal RAM isn't the only budget - PSRAM bandwidth is, too.
After moving things to PSRAM, watch the busiest screen (the rain radar) for
a few minutes, through a download, not only `/status`.

The jumping wasn't quite gone: the bottom lines of the picture showed at
the top, and stayed there for a while. Lowering the pixel clock (1.5.3) and
moving the panel's interrupts off WiFi's core (1.5.4) didn't stop it. The
cause was the setting 1.5.1 added: with `CONFIG_LCD_RGB_RESTART_IN_VSYNC`,
ESP-IDF 5.5 never resets its count of bounce-buffer refills (the reset is
in the `#else` branch), and it picks the buffer to refill from that count.
One missed refill interrupt made it refill the buffer being sent instead of
the finished one, from then on - a lasting shift of one bounce buffer.
Without the setting the driver checks the count every frame and restarts
the panel when one is missing. 1.5.4 turns it off, and keeps the panel's
interrupts on core 1 and IRAM-safe so refills are missed less often.
*Lesson:* read the driver code behind a Kconfig option before turning it
on; its help text said "stop permanent desyncs", the code caused one. And
two guesses that "seemed to fix it" were wrong - a glitch that comes now
and then isn't fixed until it has stayed away for days.

The optional Cloudflare Tunnel service first required its token with
`${CLOUDFLARE_TUNNEL_TOKEN:?...}`. Docker Compose checks that even for a
service whose profile is off, so `docker compose up` failed for the plain
LAN setup without a tunnel.
*Lesson:* run `docker compose config` both with and without an optional
profile before calling a compose change done.

### Defaults nobody chose

Up to 1.9.1 every weather icon was decoded again for each 10-line strip it
was drawn in, and everything was compiled with `-Og`: LVGL's image cache
size and ESP-IDF's optimization level were never set, so their defaults (0
and debugging) applied. Setting both made full redraws of the weather
screens about three times faster.
*Lesson:* for anything on the drawing or fetching path, read the effective
value in `sdkconfig`, not only what `sdkconfig.defaults` sets. Measure a
change with a temporary endpoint that times `lv_refr_now` after
invalidating the screen, and remove the endpoint afterwards.

### A label cut with "..." that wrapped instead

The clock screen's event lines were labels with `LV_LABEL_LONG_MODE_DOTS`
and a `max_width`, but a long name wrapped onto three lines and pushed the
rest off the screen: with its height left to the content, LVGL wraps the
text and has no reason to cut it. Giving the label one line's height made
the dots appear. The first try also ran off the bottom with two events,
as the 180 px font's line holds about 80 px of ascent and descent that
digits never use; taking that back with negative margins while events
show made room without a smaller font.
*Lesson:* a label meant to be one line needs a fixed height as well as a
width. Check a new layout on the device with the longest text it can get
(here 40 characters) and with the most lines, not only a typical one.

### A driver's IRAM option costs nothing until it is used

The picture screen (1.37.0) was the first to use the SPI master, and the
build's static internal RAM went up 10.7 KB - not for the card's code
(which is in flash) but for `CONFIG_SPI_MASTER_ISR_IN_IRAM`, on since the
start and free while nothing linked the driver: its interrupt handler and
HAL went into IRAM. Found by comparing `esp_idf_size --archives` of the
old and new builds (`esp_driver_spi`, `hal`, `esp_hw_support`). Off, the
growth is 2.3 KB. The same build also took ~90 KB more PSRAM heap, as the
app's code and data are run from PSRAM and the card's FAT and SD code add
to them.
*Lesson:* when a feature brings in a driver nothing used before, check
that driver's `*_IN_IRAM` options in `sdkconfig`, and compare the
per-archive sizes, not only the total.

### Switching on an ESP-IDF option it has no setting for

exFAT for the memory card (1.37.0): ESP-IDF's FatFs has it off with a plain
`#define FF_FS_EXFAT 0`, and since `ff.h` includes `ffconf.h` by a quoted
name, the copy beside it always wins - no include path or `-D` can change
it. `components/fatfs` replaces ESP-IDF's component by name and copies
FatFs's `src/` files from the ESP-IDF in use into the build directory with
that line changed, failing the build if the line isn't found. Two things
turned up on the way: the never-built combination had a bug (with exFAT,
`ff.c` uses `FF_USE_LABEL` in a C expression, where ESP-IDF leaves
`CONFIG_FATFS_USE_LABEL` undefined), and a CMake variable called `off`
reads as the constant OFF in `if(NOT off)`, so the check failed while the
match was right. The first real card (64 GB, with a GPT partition table) still
didn't mount: FatFs reads GPT partition tables only with `FF_LBA64` on,
which ESP-IDF also leaves off, and all the log said was "failed to mount
card (13)" - FR_NO_FILESYSTEM - while the pages said there was no card at
all. With `FF_LBA64` patched the same way it mounted; a card that answers
but won't mount now has its first sectors looked at (sd_card.c,
what_is_on) and is reported as unreadable rather than missing.
*Lesson:* patch a copy made at build time from the toolchain's own files,
with a check that the patch applied, rather than keeping a copy in the
repository; expect an option nobody builds with to need a fix; test with media
prepared the way users prepare them (Macs and some tools format GPT); tell "not there"
from "there but unreadable"; don't name
CMake variables after its boolean constants (`on`, `off`, `yes`, `no`, `y`,
`n`, `true`, `false`, `ignore`, `notfound`).

## What worked

- **Diagnostics over WiFi** (`/log`, `/status`, `/coredump`): the stack
  overflow was diagnosed from the crash dump in minutes, without the USB
  cable (opening the serial port resets the board).
- **Pure helpers split from ESP-IDF code** (`form_util`, `version_util`,
  the parsers), compiled on the Pi against stub headers with ASan/UBSan.
- **Signing instead of trusting TLS:** the update site can be plain HTTP on
  the Pi, and only our images are accepted.
- **A plan with decisions before building** (`docs/auto-update-plan.md`),
  and the backlog kept current (`docs/improvements.md`).
- **Real API replies as test fixtures** (trimmed), rather than hand-written
  ones only.

## Working practice

- Commit only when asked; the user pushes (or asks for the push).
- Publish with `scripts/publish_firmware.py`; raise `version.txt` first.
  Its signature check always prints "Signature block 1 invalid. Skipping."
  and the same for block 2: an image has room for three signatures and we
  fill only block 0 with our one key. That is harmless; what matters is
  "Signature block 0 verification successful". A wrong key fails with
  "Signature could not be verified" (exit 2), which stops the publish
  before anything is copied (checked at 1.10.2).
- Temporary test code (endpoints like `/tap` and `/crash`, fake data) is
  always removed before the final build, and the user's settings are
  restored after tests that change them (download `/config.json` first).
- Keep command output short (`head`, `grep`): large outputs used a fifth of
  a session's context.

### PSRAM headroom is shared by every screen

The image cache (1.9.2) was measured with the screens set up at the time.
Two days later the user had added satellite close-ups, departures and
tides, and the same firmware ran PSRAM out on the rain radar and
restarted - while a 500 KB allocation in the water fill had already been
failing quietly, leaving the sea white.
*Lesson:* after adding anything that holds PSRAM, walk through every
screen of the real configuration and read `psram_lavest` and
`psram_storste_blokk` in `/status`. Size large buffers to what is free
(as the rain frames now are) rather than to a fixed budget, and never let
an allocation failure quietly change what is drawn: log it, and retry.

### Touch can't be tested from the desk

The swipe menu (1.10.0) was checked by a build that opened it by itself and
a screenshot, which showed the layout but not the touch: its buttons did
nothing. LVGL passes an event up to a parent only while every object on the
way has `LV_OBJ_FLAG_EVENT_BUBBLE`; the buttons had it, the rows they sat
in didn't, so the menu's handler never heard them.
*Lesson:* attach handlers to the widgets themselves rather than relying on
bubbling, and ask the user to try anything touch-driven on the display
before calling it done.

### A new folder mounted into the update site needs a mount point

Mounting `server/montering/` into the site like `server/kalender/` stopped
the update site: the container's root is read-only and the site folder is
mounted read-only, so Docker couldn't create `/usr/share/nginx/html/montering`
and the container didn't start until `/srv/multidisplay/montering` existed.
*Lesson:* create the empty folder in `/srv/multidisplay` first, then run
`docker compose up -d update-site`, and check that `/` answers afterwards.

### Entur IDs aren't short

Flybussen's line at Einars vei is `NBU:Line:a7c15243-8873-4aee-a8b4-8d22e8ad31dc`
(45 characters), but the departure selection held IDs of up to 39: the line
was dropped as a "bad line entry" with only a warning in the log, so the
board showed the stop's other lines and nothing said FB5 was missing.
*Lesson:* size buffers for IDs from someone else's data with a margin (and a
test using the longest real one), and when something configured doesn't
show, try that exact configuration against the live API first.

### A git checkout can empty the update site's guides

The guides (`server/montering/`, `server/bruk/`) and calendar feeds are
mounted into the container from the repo as folders. A Docker bind mount
holds on to the folder itself, so when git removes and recreates it (a
rebase over them did), the container keeps the old, now empty folder: the
guides answered 403 until the container was restarted.
*Lesson:* after a pull, rebase or checkout that touches `server/`, run
`docker compose restart update-site` and check that `/montering/` and
`/bruk/` answer 200.

### A library's "prefer internal" allocations

Showing a Sonos speaker's 640-px cover (1.27.0) took the lowest free
internal RAM from ~60 KB to ~28 KB, though mbedTLS and our own buffers were
in PSRAM: esp_new_jpeg asks for its working memory - about 30 KB for a row
of blocks that wide - with `jpeg_calloc_inner`, which takes internal RAM
for as long as there is any. Found by logging
`heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)` around each step of
the first poll. Its two `*_inner` allocators are now wrapped (`--wrap` in
`main/CMakeLists.txt`, `main/draw.c`) to put pieces over 4 KB in PSRAM;
decoding takes no longer.
*Lesson:* when the internal low point drops, log the minimum around each
step rather than guessing, and check a binary library's undefined symbols
(`nm`) for allocators that pick internal RAM by themselves.

### Buffers for a screen that isn't on show

The Spotify screen held two 300-px covers (360 KB of PSRAM) from start-up,
whether shown or not, which left ~370 KB free. Since 1.27.0 both the
Spotify and the Sonos screen allocate their covers when on show and give
them back on another screen (`spotify_release`, `sonos_release`), for ~650
KB free elsewhere.
*Lesson:* big buffers a screen needs only while on show belong to that
time, not to start-up.

### A reply's size against the buffer it goes into

"Recently played" asked Spotify for 50 tracks at once: about 150 KB of
indented JSON (3 KB a track, even without `available_markets`), over the
96 KB the Spotify client takes, and its cJSON tree would have been near
300 KB more - on a screen that already held the player's cover and twelve
tiles (~375 KB) with ~480 KB free. Found in review, not on the display:
the grid can only be opened by touch. It now asks 10 tracks a page (~35
KB), and the player's cover is given back while the grid is on show.
*Lesson:* size a new request's reply from a full example, indented as the
server sends it, against the buffer's limit before choosing a page size;
and add up everything one screen holds at the same moment (pictures, a
reply, its parse tree, TLS) against `psram_ledig` on that screen.

### "Oppdatert" is not "running"

An OTA of a build that changed nothing at startup answered "Oppdatert -
starter på nytt", and the display came back with the same version number
and no new errors in `/log` - but it was the previous firmware. The new
one had overflowed the `main` task's 3584-byte stack in `build_ui`
(which `app_main` runs before it returns) and the bootloader rolled
back. Only `/status` said so: `"omstart":"krasj"` and a crash dump. The
main stack is now 8 KB (freed when `app_main` returns).
*Lesson:* after an OTA, check that the new build is the one running -
something only it serves (a changed `/setup.js`, a new log line), and
`omstart` not `krasj` - before testing on it.

### A page and its script from two firmwares

A user calibrating the temperature was told "Brikken har ikke målt
temperaturen ennå" right above the chip's reading. The setup page was sent
without `Cache-Control`, `/setup.js` with `no-cache`: a browser restoring
the tab kept the page from before the display updated itself (no
`data-chip` in it) and fetched the new script, which took the missing
attribute for "no reading". The page is now `no-store`, and "no reading"
is said by the page (`data-chip=''`), not by an attribute's absence.
*Lesson:* send a page built from live state `no-store`; and let a script
treat what the page doesn't say as "unknown, leave it to the server" -
the display may have updated under an open tab.

### Cover addresses cut short

Spotify's playlist covers made of four albums ("mosaic") have addresses of
~190 characters; they were kept in 160, cut, and every one answered 404, so
those tiles stayed empty. Seen only on the device, from the log.
*Lesson:* size an address for the longest real one, and never cut it:
keep it whole or not at all (`copy_url` in `spotify_parse.c`), as a cut
address fails somewhere else, later.

### A stream address that works in curl

NRK's lyd.nrk.no addresses played in curl and a browser, so the radio
presets were made with them, and only checked as far as the speaker taking
the address. Sonos took it, but answered Play with UPnP error 701: the
address sends on through a relative redirect (`Location: /icecast/...`),
which Sonos doesn't follow. The stream server's own addresses play.
*Lesson:* a preset is checked by playing it on the speaker (muted, if
need be), not by fetching it from a computer; and give a speaker the
address that answers 200 itself.

### State copied in one branch of two

The Sonos poll copies what it needs from the screen under the lock in two
places: always, and again when the room has nothing to play. The radio
page's flag was added only to the second, so with music playing the poll
never saw the page open and the logos never came. Found from a screenshot.
*Lesson:* when a task copies several fields of shared state, add a new one
everywhere the others are copied (search for one of its neighbours).

### The firmware's size is PSRAM

The radio logos (200 KB) were first built into the firmware. Free PSRAM fell
by just as much, as `CONFIG_SPIRAM_XIP_FROM_PSRAM` copies the whole image
into PSRAM at start-up, and with the music picker's tiles open it stayed
under the memory watchdog's 300 KB: a restart every minute. The watchdog's
own comment still said ~1.3 MB was free; it is ~600 KB now, the rest gone to
the firmware's growth over time.
*Lesson:* data that isn't needed all the time doesn't go into the firmware
(fetch it, as the logos now are from the update site); look at free PSRAM
(`/status`) before and after a change that adds to the image, and leave a
screen open past the watchdog's minute when it holds memory. Memory a
screen holds on purpose is told to the watchdog (`wd_psram_held`).

### Memory held for a picture that never came

The music pickers allocated a tile's 21 KB pixel buffer before fetching its
picture, and kept it when the fetch failed: with the update site down, the
radio page's 12 tiles would hold ~260 KB for drawing their names - memory
the watchdog counts as free, as `wd_psram_held` told it. Three 10 KB static
arrays only used to stage the tiles for a moment, and a 320-byte address
copy per tile, cost another 48 KB of PSRAM for good. Found by a review, and
measured with `nm -S --size-sort build/multi_display.elf`.
*Lesson:* allocate a buffer once there is something to put in it, and free
it on every failure path; a static array in PSRAM is PSRAM gone for good, so
a buffer used for a moment is allocated for that moment. Check the biggest
`b` symbols with `nm` after adding statics.

### A buffer that doubles needs three times the body

A song's cover over AirPlay (180 KB, from the speaker's `/getaa`) wasn't
shown: the response buffer grew by doubling, to 256 KB, and the step from
128 KB to 256 KB needs both at once - 384 KB, more than was free with the
Sonos screen's other memory. The cover then stayed empty for the whole
track, as a failed cover was never asked for again. It showed after a
restart, with more memory free, which pointed at memory rather than the
picture.
*Lesson:* collect a body of known length into a buffer of that length
(`http_get_buf` takes Content-Length); compare `/status`'s lowest free
PSRAM before and after one fetch to see what it costs; let a failure that
may be passing be tried again later.

### Opening the USB serial port restarts the display

Opening `/dev/ttyACM0` to read the log restarted the display (reason "USB"),
even with DTR and RTS set low first: the ESP32-S3's USB serial resets the
chip when a port is opened.
*Lesson:* don't open the serial port of a display that is in use just to
read its log; use `/status`, screenshots, and the speaker's or service's
own replies, or say first that it will restart.


### Memory kept for a page no longer shown

The Sonos player gave back the radio page's tiles when the picker closed,
but kept the music page's, to show them at once next time. With a page of
12 playlists (~260 KB of tiles) closed, the player then fetched its cover
on top, and the lowest free PSRAM fell to 124 KB, against ~280 KB with
the tiles given back. Found by stepping through the screens one at a time
and reading `/status`'s lowest free PSRAM after each.
*Lesson:* memory held for something on show is given back as soon as it
isn't, even if that costs a refetch later; and when a lowest-free figure
drops, step through the screens and read it after each step to find the
one that does it.

### Test taps from the web don't hold off the rotation

Testing the Sonos pickers with taps sent over HTTP, the automatic rotation
moved on to a weather screen halfway, and the taps after it went to other
screens (doing nothing). A real touch holds off the rotation; a tap made by
test code doesn't, as it bypasses the touch callback. *Lesson:* send
`vis=N` to /nav (which counts as a tap) before each step of such a test,
and check a screenshot before trusting a step's result.

### A mark set only after the slow part of a poll

The ring on what plays was set at the end of the Sonos poll, after the
covers it fetches; when the list was fetched again (every 2 minutes), the
tiles were rebuilt without it and the ring stayed off for as long as the
covers took - in one test longer than the 18 s before the screenshot.
*Lesson:* state derived from other state (the ring, from what plays) is set
again wherever its tiles are rebuilt, not only at one place in the poll.

### Free memory in pieces too small

The Spotify cover stayed empty while 527 KB of PSRAM was free: the screen
allocated two 180 KB buffers for it (the cover shown, and one to decode the
next into), and the largest free block was 213 KB - the pickers' 21 KB
tiles, allocated and freed in turn, had cut the heap up. Found from
`/status`'s `psram_storste_blokk`, not the free total.
*Lesson:* look at the largest free block as well as the total; a large
buffer is allocated once and kept (decoded into in place, as the Sonos
cover is), not two of them where one does.

### A rasteriser that leaves rows out

The world map for the ISS screen (`scripts/build_world.py`) first came out
with thin sea-coloured lines straight across Russia, Asia and Canada: PIL's
polygon fill left whole rows out of the largest polygons, and neither
drawing the edges too nor nudging the corners off the pixel grid helped. A
dozen lines of scanline fill in numpy (crossings per row, half-open at the
corners) drew it right. Seen only because the result was looked at as a
picture before it went into the firmware.
*Lesson:* look at generated data as a picture, and check a suspect row by
its numbers; when a library's output is wrong in a way that resists
workarounds, a small fill of one's own beats more workarounds.

### A screen's buffer and the memory watchdog

The ISS map's 160 KB took free PSRAM on that screen to 311 KB, just over the
watchdog's 300 KB restart limit. It is given back when another screen
shows, so it is reported with `wd_psram_held`, as the music tiles are.
*Lesson:* a new screen's buffer that is held while it shows is checked
against `WD_LOW_PSRAM` on the device, and counted as held if it is given
back.

### A source that is fast from here and slow from the display

The ISS screen said it couldn't fetch the orbit: Celestrak, which answered
in 0.7 s from the development machine, sometimes took 10-20 s, past the
display's 15 s timeout (`ESP_ERR_HTTP_EAGAIN`: no reply in time). Timing a
few requests in a row, at different times, showed it.
*Lesson:* time a new source several times, not once, and give a small
download from a free service a generous timeout, a second source where one
exists, and a copy kept over restarts.

### A forecast that grew out of the memory left

After seven hours the weather screens had about 350 KB of PSRAM free, and
MET's complete forecast (91 KB) needed about 370 KB to parse: body plus
cJSON's tree, ~80 bytes for each of its ~3,650 values. Every forecast
failed with "Failed to parse JSON response", and was fetched again for all
five locations every minute, keeping PSRAM at its lowest (8 bytes free)
and the panel's PSRAM feed busy - the picture jumped and tore. Nothing
leaked; free PSRAM on a weather screen had simply sunk below the parse.
The forecast now has the ~1,400 numbers the display doesn't read taken
out before parsing (the lowest point after five forecasts went from
under 55 KB to 185 KB), and a failed forecast is tried again after
3 minutes instead of on every poll.
*Lesson:* a parse that fails on every try is retried with a pause, not on
every poll, and a big JSON is parsed with only what is read from it.
`psram_lavest` near 0 in `/status` means some allocation is failing.

### A gesture checked after the buttons under it

The swipe up to the screen menu starts in the bottom 40 px. The touch
handler asked the month, Spotify and Sonos screens about their own buttons
first, and the music screens' volume row and the "taps beside a button do
nothing" area in their right column reach the bottom edge - so most of the
edge never got as far as the swipe check.
*Lesson:* a gesture that starts at a screen edge is checked before the
screens' own hit areas; when a screen gets new controls near an edge, try
the gesture on it.

### Memory kept "for speed" that costs a download to give back

Asked why screens not on show held memory, the first answer was to give
back the satellite views and the rain frames as well as the radar's
images. Measuring the downloads first changed that: the satellite image
is 1.1 MB and an hour of rain 2.5 MB, so giving them back on every screen
change would trade PSRAM for megabytes of downloads per visit, and the
download and decode load that made the picture jump. They are now given
back only when PSRAM runs short. The radar's images are drawn again from
the flash on show anyway, so they go on every change.
*Lesson:* before freeing a cache, check what refilling it costs - a
redraw from flash is cheap, a download isn't. And a buffer sized to "what
PSRAM has free" (the rain frames) grows to take whatever another change
frees, so it needs a way to give it back.

### Sonos events: what the speakers do that the UPnP spec doesn't say

The first SUBSCRIBE from the display failed with
`ESP_ERR_HTTP_INCOMPLETE_DATA`, though the speaker had said yes: its answer
has no Content-Length, only `Connection: close`, and `esp_http_client`
calls that incomplete. The headers (SID, TIMEOUT) are all there is, so
that error with a status of 200 is a success. Trying it with curl from
another machine showed two more things: UNSUBSCRIBE is refused (412)
unless it comes from the address the events go to, and the first NOTIFY
comes at once, before the SID from the answer has been noted - so the
handler answers 200 to any SID rather than 412 (which would make the
speaker drop the new subscription), and only wakes the poll for its own.
The web server also had 31 of its 32 handlers in use.
*Lesson:* try a new protocol by hand (curl, nc) against the real device
first and read the raw answer; and when adding a web handler, count the
ones already registered against `max_uri_handlers`.

### Sonos: Pause is decided by the kind of address

The wish was a proxy for radio stations added in the Sonos app, so they
could be paused. Asking the speakers first (`GetCurrentTransportActions`,
read only) showed that every radio - our own `x-rincon-mp3radio:` and
NRK's through its service - gets "Set, Stop, Play": Sonos decides by the
address's kind, not by what the server can do, so that proxy could never
have worked. A test proxy that logged every request showed the rest on a
real speaker in a few minutes: a plain `http://` file gets Pause, but
without a length Sonos starts it over on Play; with a length it asks for
the byte it had come to, after probing requests (no range, the last 128
bytes, `bytes=10-`) that must not be taken for the listening itself.
Seeking showed one more: Sonos turns a time into a byte by its own guess
of the bitrate (69 hours for 2 GB of 192 kbit/s), so its play time can't
say what it plays. The server counts that instead, and gives the speaker
only a few seconds ahead of it, so the count stays near the truth.
*Lesson:* before building around a device's behaviour, read what it says
it allows, and put a logging stand-in in front of it - what the protocol
leaves open (when it reconnects, what it probes, how it maps time to
bytes) is only learnt that way.

### Entur: a cap applied before our own filter

The departure board asks Entur for the next two departures per line and
destination, and then drops the trains that don't go via the stop the
user picked. On a morning with replacement buses - run under the train's
line, with the same destination sign, but by other stops - the buses took
both places and were then dropped, so the row showed one train or none
and the next train never came back from Entur at all. The buses were
also exactly what the user needed to know about.
*Lesson:* a limit the server applies before a filter of ours counts what
the filter throws away; check what the server's grouping key is against
our own. And when a filter drops something, ask whether the user would
rather see it marked.

### Behind the tunnel, every sender is the tunnel

The error reports at `/feil/` are open to anyone, so nginx limits how
often one address may send. But a request through the Cloudflare Tunnel
reaches nginx from the tunnel's container, so a limit on `$remote_addr`
alone would put every outside sender in one bucket, and one would use up
everyone's. And `CF-Connecting-IP` can't simply be believed: anyone on
the LAN can send it, and was seen to (a test gave "1.2.3.4" as the
sender). So nginx believes it only from compose's network, where the
tunnel is, and passes its own `X-Sender` on; Cloudflare itself refuses a
request that brings the header from outside (403).
*Lesson:* anything behind the tunnel that cares who sent a request (a
limit, a log, an allow list) sees the tunnel's address; take the
sender from the tunnel's header only for requests that came through it.

### A header too long for its buffer counted as no header

The Host check (#54) and the cross-site check (#26) read their headers
into fixed buffers, and took anything but `ESP_OK` as "not there" - which
they let through, for curl. A `Host` or `Origin` longer than the buffer
comes back as `ESP_ERR_HTTPD_RESULT_TRUNC`, and a host name is the
attacker's to make long, so both checks could be walked past (found in
the review of November 2026, #124).
*Lesson:* a check that lets "missing" through must tell "missing" from
"couldn't read it", and refuse the second; test it with a value longer
than the buffer.

### Adding 24 hours is not "tomorrow"

The nightly restart took today's 02:00 and added 24 h when it had passed.
On the October night that gave a second restart, and in March the 02:00
that doesn't exist. Seven other places had worked out local days the
right way (`tm_mday += 1`, `tm_isdst = -1`) - the one copy that didn't
was the one that bit (#133). They are one module now (`nb_text.c`).
*Lesson:* move by calendar day, never by 86400 s, and when the same small
helper is written a third time, make it shared and host test it on both
DST nights.

### Screens not on show weren't checked

After the review's fixes the screens set up on the display looked right,
but the calendar, Spotify, air and tide screens weren't set up, so their
changes had only been compiled. Turned on for a check, the tide list's
new "i morgen 04:13" pushed its level column off the edge.
*Lesson:* before calling a change to a screen done, turn that screen on
(save the settings first with `/config.json`, restore them after) and
look at it at the font size set.

### A cap that keeps the first, not the worst

MetAlerts' reply was cut at four alerts in the order it lists them, so in a
storm a red alert could be dropped for a yellow one, and nobody noticed
because a point rarely has more than two. Spotify's artist list, cut when
full, kept the half name that snprintf had already written.
*Lesson:* where a list from a server is capped, decide what to keep (the
most severe, the nearest) and count what is left out; and when a write
doesn't fit, undo the part of it that did.

### A wait longer than the watchdog's limit

The Spotify screen returned Spotify's Retry-After as its wait, and the
weather task doesn't beat while it waits; anything over 20 minutes would
have had the watchdog restart the display, over and over, while Spotify
was still saying wait. Found only by following a static analyser's warning
about the header's `atoi`.
*Lesson:* a screen's poll must never return more than a few minutes; keep
a longer wait as a deadline in the client, and let the loop come round.

### Falling snow tore the panel (1.37.0)

The Christmas theme's first snow moved 24 small dots ten times a second.
Each move is only a few small redraws, but the panel was seen tearing and
jumping: every LVGL refresh copies into the frame buffers in PSRAM, which
the RGB panel's bounce buffers are refilled from. The snow was made to
stand still, scattered afresh once a minute, and then taken out for
ornaments that never move.

*Lesson:* nothing on this board animates continuously. A once-a-second
redraw (the clock) is the most the screen should be asked for; check any
moving element on the real panel, by eye, not by screenshots (they read the
frame buffer and never show tearing).

### OTA state read from the LVGL task (1.37.0)

The season check called `firmware_on_trial()` from `night_timer_cb`. It
reads otadata, which memory-maps flash, and the LVGL task's stack is in
PSRAM: `s_task_stack_is_sane_when_cache_frozen` asserted at the first check
after boot and the update rolled back.

*Lesson:* anything in LVGL context (timers, event callbacks) must not call
`esp_ota_*` or map flash; use a flag the weather task keeps
(`s_firmware_kept`).

### PSRAM headroom is smaller than the chip (1.42.0)

The traffic screen first decoded each new camera picture into a second
300 KB buffer, so the old one could stay on show meanwhile. `/status` on
the display showed only ~970 KB of PSRAM free after a day with the
satellite, radar and picture screens in use, so two such buffers at once
could fail. It now decodes in place under the adapter lock (tens of ms)
and gives the buffer back on other screens (`road_release`).
*Lesson:* read `psram_ledig` and `psram_lavest` on the real display
before choosing a double buffer; 8 MB on the chip is not 8 MB to spare.

### An empty answer in an outage stood for a day (veg, 2026-12-19)

During a Vegvesen outage just after midnight, GetCCTVSiteTable answered
once with no cameras. The veg service took that as the new list and,
the table being fetched only every 24 hours, every traffic screen was
without its camera for the day. A daily table that parses to nothing is
now a failure (`nonempty` in veg.py): the old one is kept and it is
tried again after a minute.
*Lesson:* a source fetched seldom must not replace good data with an
empty answer; treat empty as an error unless empty is a real state.

### An HTTP handler's failure doesn't stop the download (review, 2026-12-23)

`esp_http_client` ignores what the `HTTP_EVENT_ON_DATA` handler returns and
goes on with the next piece, so a piece that found no memory left a hole in
a body then taken as whole.
*Lesson:* keep the failure in the request's context and check it after
`esp_http_client_perform` (`bad` in http_util.c).

### Who holds internal RAM at its lowest

The low point of internal RAM fell to 18 KB in 1.48.0, by dips too short to
see from `/status`: 50 samples on each of the 26 screens never showed under
61 KB free. `main/memtrace.c` keeps every internal allocation with its task
and callers, and logs who holds what at each new low. Build it apart from
the release, and keep it off one:
`idf.py -B <dir> -D SDKCONFIG=<copy of sdkconfig with CONFIG_MULTIDISPLAY_MEMTRACE=y> build`
(the copy holds the WiFi password), install it, read `memtrace` in `/log`
and look the addresses up with `xtensa-esp32s3-elf-addr2line -pfiaC -e
<dir>/multi_display.elf`.

The answer (a night, 15 hours): nobody. `heap_caps_get_minimum_free_size`
adds up each region's own lowest, reached at different times, and said 15.6
KB; the least free at any one time that was traced was 47.7 KB. All five lows
had the sharing task's stack (12 KB), four a JPEG being decoded too (6 KB).
`/status` and the log now give the true one (`wd_internal_lowest`), so
figures from before 1.51 can't be compared with later ones.
