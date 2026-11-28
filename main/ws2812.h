#pragma once
#include <stdint.h>
#include "esp_err.h"

/* Driver WS2812 (1 LED) dùng trực tiếp RMT - không cần component ngoài. */
esp_err_t ws2812_init(int gpio_num);
esp_err_t ws2812_set(uint8_t r, uint8_t g, uint8_t b);
