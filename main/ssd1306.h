#pragma once
#include <stdint.h>
#include "esp_err.h"

/* Driver SSD1306 128x64 (I2C) tối giản, dùng I2C master driver mới (ESP-IDF >= 5.2).
 * Chỉ một task được phép gọi các hàm này (DisplayTask) nên không cần mutex I2C. */
esp_err_t ssd1306_init(int sda_pin, int scl_pin, uint8_t addr, uint32_t freq_hz);
void      ssd1306_clear(void);
/* page: 0..7 (mỗi page cao 8 px). scale: 1 (5x7) hoặc 2 (gấp đôi, chiếm 2 page) */
void      ssd1306_text(int x, int page, const char *s, int scale);
void      ssd1306_text_center(int page, const char *s, int scale);
void      ssd1306_bar(int x, int y, int w, int h, int percent);
esp_err_t ssd1306_flush(void);
