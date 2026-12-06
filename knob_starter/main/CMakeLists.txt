idf_component_register(
    SRCS "main.c" "display.c" "touch.c" "haptic.c" "knob.c" "ui.c" "audio.c" "battery.c" "batlearn.c" "sdcard.c" "usbdisk.c" "profile.c"
         "app.c" "targets.c" "link.c" "netcfg.c" "settings.c" "power.c"
    INCLUDE_DIRS "."
    # setup page and the Home Assistant files it hands out (netcfg.c)
    EMBED_TXTFILES "web/config.html" "../../homeassistant/knob_blueprint.yaml" "../../homeassistant/knob_proxy.yaml"
    PRIV_INCLUDE_DIRS "usb"
    # BOARD_LVGL_FAST_IRAM (Kconfig): LVGL's drawing hot paths in IRAM
    LDFRAGMENTS "lvgl_fast.lf")

# TinyUSB (USB drive mode) reads its configuration from usb/tusb_config.h.
idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
target_include_directories(${tusb_lib} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/usb")
