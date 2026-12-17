idf_component_register(SRCS "pgpemu.c" "control.c" "aes.c" "cert-test.c" "pgp-cert.c" "secrets.c" "touch.c"
                       INCLUDE_DIRS "."
                       REQUIRES tft esp_driver_uart mbedtls esp_hw_support esp_adc esp_driver_gpio nvs_flash bt esp_driver_gpio esp_timer esp_event esp_driver_ledc esp_driver_i2c)
