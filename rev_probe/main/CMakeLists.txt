# "main" implicitly depends on every IDF component, so no REQUIRES list is needed.
# Written against ESP-IDF v5.3 / v5.4 APIs (new i2c_master driver, esp_adc oneshot).
idf_component_register(
    SRCS "rev_probe.c"
    INCLUDE_DIRS ".")
