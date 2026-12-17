idf_component_register(
    SRCS "main.c" "display.c" "touch.c" "haptic.c" "knob.c" "ui.c" "palette.c" "audio.c" "battery.c" "batt_est.c" "batlearn.c" "sdcard.c" "usbdisk.c" "profile.c"
         "app.c" "feel.c" "group.c" "lines.c" "targets.c" "link.c" "netcfg.c" "settings.c" "power.c" "console.c" "flash_safe.c" "ota.c" "ota_ver.c"
         "radar/radar.c" "radar/radar_ui.c" "radar/radar_net.c" "radar/radar_map.c" "radar/radar_model.c"
         "radar/radar_json.c" "radar/radar_gfx.c" "radar/radar_types.c" "radar/radar_airlines.c" "radar/radar_photo.c" "radar/radar_stb.c"
         "radar/radar_wx.c" "radar/radar_wxmap.c" "radar/radar_prof.c"
         "fonts/jost_12.c" "fonts/jost_14.c" "fonts/jost_16.c" "fonts/jost_20.c" "fonts/jost_medium_14.c"
         "fonts/jost_light_26.c" "fonts/jost_light_44.c" "fonts/jost_light_84.c" "fonts/jost_light_64.c"
         "fonts/icons_16.c" "fonts/icons_26.c" "fonts/icons_56.c"
         "images/car.c" "images/radar_cover.c"
    INCLUDE_DIRS "."
    # setup page and the Home Assistant files it hands out (netcfg.c)
    EMBED_TXTFILES "web/config.html" "../../homeassistant/knob_blueprint.yaml" "../../homeassistant/knob_proxy.yaml"
    # the radar's airports and prebaked water (tools/make_radar_map.py), read in place from flash
    EMBED_FILES "radar/radar_map.bin"
    PRIV_INCLUDE_DIRS "usb"
    # BOARD_LVGL_FAST_IRAM (Kconfig): LVGL's drawing hot paths in IRAM
    LDFRAGMENTS "lvgl_fast.lf")

# stb_image (radar_stb.c, the radar's aircraft photos and rain tiles) is kept as published: its warnings aren't ours
set_source_files_properties("radar/radar_stb.c" PROPERTIES COMPILE_OPTIONS "-w")

# TinyUSB (USB drive mode) reads its configuration from usb/tusb_config.h.
idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
target_include_directories(${tusb_lib} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/usb")

# An sdkconfig made before updates over Wi-Fi keeps rollback off, and the knob would then keep a
# new version that can't start. Delete sdkconfig (it is rebuilt from sdkconfig.defaults).
if(NOT CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
    message(FATAL_ERROR "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE is off: delete knob_starter/sdkconfig and build again")
endif()
