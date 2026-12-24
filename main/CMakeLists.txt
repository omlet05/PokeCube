idf_component_register(SRCS "pgpemu.c" "pgp_plus_plus.c" "control.c" "aes.c" "cert-test.c" "pgp-cert.c" "secrets.c" "touch.c"
                       "profiles.c" "known_devices.c" "lifetime_stats.c" "stats.c"
                       INCLUDE_DIRS "."
                       REQUIRES tft esp_driver_uart mbedtls esp_hw_support esp_adc esp_driver_gpio nvs_flash bt esp_driver_gpio esp_timer esp_event esp_driver_ledc esp_driver_i2c)
