idf_component_register(
    SRCS "main.c" "display.c" "touch.c" "haptic.c" "knob.c" "ui.c" "audio.c" "battery.c" "batlearn.c" "sdcard.c" "usbdisk.c" "profile.c"
    INCLUDE_DIRS "."
    PRIV_INCLUDE_DIRS "usb")

# TinyUSB (USB drive mode) reads its configuration from usb/tusb_config.h.
idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
target_include_directories(${tusb_lib} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/usb")
