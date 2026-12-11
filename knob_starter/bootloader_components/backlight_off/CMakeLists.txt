idf_component_register(SRCS "backlight_off.c" REQUIRES hal soc esp_rom)
# The bootloader's hooks are weak: this pulls the file into the link.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u bootloader_hooks_include")
