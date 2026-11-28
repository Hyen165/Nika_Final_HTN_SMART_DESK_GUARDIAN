idf_component_register(SRCS "main.c" "ssd1306.c" "ws2812.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_driver_gpio esp_driver_i2c esp_driver_rmt nvs_flash esp_timer)
