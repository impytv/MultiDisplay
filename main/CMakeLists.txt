idf_component_register(
    SRCS
        "main.c"
        "memtrace.c"
        "theme.c"
        "weather.c"
        "radar.c"
        "departures.c"
        "draw.c"
        "screenshot.c"
        "watchdog.c"
        "updater.c"
        "diag.c"
        "sun.c"
        "iss_pass.c"
        "clock.c"
        "air.c"
        "week.c"
        "tide.c"
        "road.c"
        "calendar.c"
        "month.c"
        "clockscreen.c"
        "spotify.c"
        "sonos.c"
        "sonos_events.c"
        "music_tiles.c"
        "satellite.c"
        "iss.c"
        "pictures.c"
        "events.c"
        "alarm.c"
        "aurora_screen.c"
        "report.c"
        "display_key.c"
        "share.c"
        "lv_mem_psram.c"
        "../components/waveshare_rgb_lcd_port.c"
        "../components/app_config.c"
        "../components/app_config_json.c"
        "../components/form_util.c"
        "../components/nb_text.c"
        "../components/web_auth.c"
        "../components/version_util.c"
        "../components/wifi_provision.c"
        "../components/yr_client.c"
        "../components/adsb_client.c"
        "../components/adsb_owners.c"
        "../components/adsb_routes.c"
        "../components/ais_client.c"
        "../components/met_alerts_client.c"
        "../components/rain_client.c"
        "../components/entur_client.c"
        "../components/air_client.c"
        "../components/tide_client.c"
        "../components/road_client.c"
        "../components/ical.c"
        "../components/holidays.c"
        "../components/astro.c"
        "../components/cal_client.c"
        "../components/own_events.c"
        "../components/alarm_sched.c"
        "../components/sat_util.c"
        "../components/sat_client.c"
        "../components/aurora_client.c"
        "../components/http_util.c"
        "../components/gunzip.c"
        "../components/ota_writer.c"
        "../components/restart.c"
        "../components/chip_temp.c"
        "../components/spotify_client.c"
        "../components/spotify_parse.c"
        "../components/sonos_client.c"
        "../components/sonos_parse.c"
        "../components/png_decode.c"
        "../components/png_inflate.c"
        "../components/sgp4.c"
        "../components/report_util.c"
        "../components/pic_util.c"
        "../components/share_util.c"
        "../components/sd_card.c"
        "../components/sd_cache.c"
        "../components/cache_util.c"
    INCLUDE_DIRS
        "."
        "../components"
    # Airport + runway table for the radar (see scripts/build_airports.py), the
    # satellite image's palettes, and the ISS screen's map (build_world.py).
    EMBED_FILES
        "../components/airports.bin"
        "../components/sat_palette.bin"
        "../components/world.bin"
    # The setup page's departure picker, served as /dep.js (wifi_provision.c).
    EMBED_TXTFILES
        "../components/setup_departures.js"
        "../components/setup_page.css"
        "../components/setup_page.js"
        "../components/nav_page.js"
        "../components/pictures_page.js"
    PRIV_REQUIRES
        esp_wifi
        esp_psram
        esp_netif
        esp_event
        nvs_flash
        esp_http_client
        esp_http_server
        esp_timer
        app_update
        bootloader_support
        esp_app_format
        mbedtls
        esp_partition
        spi_flash
        espcoredump
        espressif__mdns
        esp_driver_gpio
        esp_driver_tsens
        lwip
        esp-tls
        mbedtls
        json
        # Decodes MET's rain radar images (components/rain_client.c); already
        # in the build for esp_lv_decoder.
        espressif__libpng
        # Decodes Spotify's album covers (main/spotify.c); likewise already
        # in the build for esp_lv_decoder.
        espressif__esp_new_jpeg
        # The microSD card for the picture screen (components/sd_card.c).
        fatfs
        sdmmc
        esp_driver_sdspi
        esp_driver_spi)

idf_build_get_property(build_components BUILD_COMPONENTS)
if("lvgl" IN_LIST build_components)
    idf_component_get_property(lvgl_lib lvgl COMPONENT_LIB)
elseif("lvgl__lvgl" IN_LIST build_components)
    idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
endif()

if(lvgl_lib)
    target_compile_options(${lvgl_lib} PRIVATE -Wno-format)
endif()

# The JPEG decoder's allocations that would rather be internal RAM go
# through main/draw.c instead, which puts the big ones in PSRAM.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=jpeg_calloc_inner"
    "-Wl,--wrap=jpeg_calloc_align_inner")

# LVGL's allocator (lv_mem_psram.c) is only referenced from the LVGL
# library, which links after this one; make sure the linker keeps it.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u lv_malloc_core")

# Package the FreeType fonts (Montserrat Medium and Bold; see fonts/OFL.txt
# for their license) and the MET Norway weather icons (fonts/*.png, from
# github.com/metno/weathericons, resized to 64x64) into the "fonts" SPIFFS
# partition (512 KB, about 20 KB of it free). Mounted at runtime as
# an esp_lv_fs drive ("F:") rather than linked into the app image: LVGL v9's
# FreeType binding only accepts a file path, and the icons are then loaded
# the same way (F:<symbol_code>.png) via esp_lv_decoder.
spiffs_create_partition_assets(fonts "${CMAKE_CURRENT_SOURCE_DIR}/fonts"
    FLASH_IN_PROJECT
    MMAP_FILE_SUPPORT_FORMAT ".ttf,.png"
    IMPORT_INC_PATH "${CMAKE_CURRENT_SOURCE_DIR}")
add_dependencies(${COMPONENT_LIB} assets_fonts_bin)
# add_dependencies() alone only orders the library's link step; main.c
# #includes the generated header directly, so its compile step needs an
# explicit file-level dependency on the asset build's actual (ninja-tracked)
# output - the header itself is an untracked side effect of that same
# command, so depending on it directly gives ninja "no known rule" errors.
set_source_files_properties(main.c PROPERTIES
    OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/mmap_build/fonts/fonts/fonts.bin")

# Coastline for the radar and ship traffic screens (see scripts/build_coast.py),
# in its own data partition rather than the app image - it's several MB. Read
# with esp_partition_read() around the location on show. Not part of
# `idf.py flash` (writing it takes over a minute and it rarely changes):
# flash it once, and again after rebuilding the data, with `idf.py coast-flash`.
idf_component_get_property(coast_main_args esptool_py FLASH_ARGS)
idf_component_get_property(coast_sub_args esptool_py FLASH_SUB_ARGS)
esptool_py_flash_target(coast-flash "${coast_main_args}" "${coast_sub_args}" ALWAYS_PLAINTEXT)
esptool_py_flash_to_partition(coast-flash "coast" "${CMAKE_CURRENT_SOURCE_DIR}/../components/coast.bin")

# memtrace.c's: only in a build made for tracing.
if(CONFIG_MULTIDISPLAY_MEMTRACE)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=heap_caps_free" "-Wl,--wrap=heap_caps_realloc_base")
endif()
