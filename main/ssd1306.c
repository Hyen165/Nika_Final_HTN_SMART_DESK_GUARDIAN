#include "ssd1306.h"
#include <string.h>
#include <stdbool.h>
#include "driver/i2c_master.h"
#include "esp_log.h"

#define W      128
#define PAGES  8

static const char *TAG = "SSD1306";
static uint8_t fb[PAGES * W];
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;

/* Font 5x7, ASCII 0x20..0x5A (chữ in hoa, số, ký hiệu). Mỗi byte = 1 cột, bit0 = trên cùng. */
static const uint8_t font5x7[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x5F,0x00,0x00}, {0x00,0x07,0x00,0x07,0x00}, {0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12}, {0x23,0x13,0x08,0x64,0x62}, {0x36,0x49,0x55,0x22,0x50}, {0x00,0x05,0x03,0x00,0x00},
    {0x00,0x1C,0x22,0x41,0x00}, {0x00,0x41,0x22,0x1C,0x00}, {0x14,0x08,0x3E,0x08,0x14}, {0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00}, {0x08,0x08,0x08,0x08,0x08}, {0x00,0x60,0x60,0x00,0x00}, {0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00}, {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39}, {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E}, {0x00,0x36,0x36,0x00,0x00}, {0x00,0x56,0x36,0x00,0x00},
    {0x08,0x14,0x22,0x41,0x00}, {0x14,0x14,0x14,0x14,0x14}, {0x00,0x41,0x22,0x14,0x08}, {0x02,0x01,0x51,0x09,0x06},
    {0x32,0x49,0x79,0x41,0x3E},
    {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36}, {0x3E,0x41,0x41,0x41,0x22}, {0x7F,0x41,0x41,0x22,0x1C},
    {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01}, {0x3E,0x41,0x49,0x49,0x7A}, {0x7F,0x08,0x08,0x08,0x7F},
    {0x00,0x41,0x7F,0x41,0x00}, {0x20,0x40,0x41,0x3F,0x01}, {0x7F,0x08,0x14,0x22,0x41}, {0x7F,0x40,0x40,0x40,0x40},
    {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F}, {0x3E,0x41,0x41,0x41,0x3E}, {0x7F,0x09,0x09,0x09,0x06},
    {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46}, {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7F,0x01,0x01},
    {0x3F,0x40,0x40,0x40,0x3F}, {0x1F,0x20,0x40,0x20,0x1F}, {0x3F,0x40,0x38,0x40,0x3F}, {0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43},
};

static esp_err_t send_cmds(const uint8_t *cmds, size_t n)
{
    uint8_t buf[32];
    if (n > sizeof(buf) - 1) return ESP_ERR_INVALID_SIZE;
    buf[0] = 0x00;                       /* control byte: command */
    memcpy(buf + 1, cmds, n);
    return i2c_master_transmit(s_dev, buf, n + 1, 100);
}

esp_err_t ssd1306_init(int sda_pin, int scl_pin, uint8_t addr, uint32_t freq_hz)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = sda_pin,
        .scl_io_num = scl_pin,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (err != ESP_OK) { ESP_LOGE(TAG, "i2c_new_master_bus: %s", esp_err_to_name(err)); return err; }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = freq_hz,
    };
    err = i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev);
    if (err != ESP_OK) { ESP_LOGE(TAG, "add_device: %s", esp_err_to_name(err)); return err; }

    static const uint8_t init_seq[] = {
        0xAE,             /* display off */
        0xD5, 0x80,       /* clock div */
        0xA8, 0x3F,       /* multiplex 1/64 */
        0xD3, 0x00,       /* display offset */
        0x40,             /* start line */
        0x8D, 0x14,       /* charge pump on */
        0x20, 0x02,       /* page addressing mode */
        0xA1, 0xC8,       /* segment remap + COM scan dir */
        0xDA, 0x12,       /* COM pins */
        0x81, 0xCF,       /* contrast */
        0xD9, 0xF1,       /* pre-charge */
        0xDB, 0x40,       /* VCOMH */
        0xA4, 0xA6,       /* resume RAM, normal display */
        0xAF,             /* display on */
    };
    err = send_cmds(init_seq, sizeof(init_seq));
    if (err != ESP_OK) { ESP_LOGE(TAG, "init OLED fail (kiem tra day SDA/SCL, dia chi 0x%02X): %s", addr, esp_err_to_name(err)); return err; }

    ssd1306_clear();
    return ssd1306_flush();
}

void ssd1306_clear(void) { memset(fb, 0, sizeof(fb)); }

esp_err_t ssd1306_flush(void)
{
    uint8_t buf[1 + W];
    for (int p = 0; p < PAGES; p++) {
        const uint8_t cmd[3] = { (uint8_t)(0xB0 | p), 0x00, 0x10 };
        esp_err_t err = send_cmds(cmd, sizeof(cmd));
        if (err != ESP_OK) return err;
        buf[0] = 0x40;                   /* control byte: data */
        memcpy(buf + 1, &fb[p * W], W);
        err = i2c_master_transmit(s_dev, buf, sizeof(buf), 100);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

static void put_col(int x, int page, uint8_t v)
{
    if (x < 0 || x >= W || page < 0 || page >= PAGES) return;
    fb[page * W + x] |= v;
}

static uint8_t expand4(uint8_t nib)      /* 4 bit -> 8 bit, mỗi bit nhân đôi theo chiều dọc */
{
    uint8_t out = 0;
    for (int i = 0; i < 4; i++)
        if (nib & (1 << i)) out |= (uint8_t)(3 << (2 * i));
    return out;
}

static void draw_char(int x, int page, char c, int scale)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (c < 32 || c > 90) c = '?';
    const uint8_t *g = font5x7[c - 32];
    for (int col = 0; col < 5; col++) {
        uint8_t b = g[col];
        if (scale <= 1) {
            put_col(x + col, page, b);
        } else {
            uint8_t lo = expand4(b & 0x0F), hi = expand4((uint8_t)(b >> 4));
            put_col(x + 2 * col,     page,     lo);
            put_col(x + 2 * col + 1, page,     lo);
            put_col(x + 2 * col,     page + 1, hi);
            put_col(x + 2 * col + 1, page + 1, hi);
        }
    }
}

void ssd1306_text(int x, int page, const char *s, int scale)
{
    int adv = 6 * (scale <= 1 ? 1 : 2);
    for (; *s; s++, x += adv) draw_char(x, page, *s, scale);
}

void ssd1306_text_center(int page, const char *s, int scale)
{
    int adv = 6 * (scale <= 1 ? 1 : 2);
    int x = (W - (int)strlen(s) * adv) / 2;
    ssd1306_text(x < 0 ? 0 : x, page, s, scale);
}

static void set_px(int x, int y)
{
    if (x < 0 || x >= W || y < 0 || y >= PAGES * 8) return;
    fb[(y >> 3) * W + x] |= (uint8_t)(1 << (y & 7));
}

void ssd1306_bar(int x, int y, int w, int h, int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    for (int i = 0; i < w; i++) { set_px(x + i, y); set_px(x + i, y + h - 1); }
    for (int j = 0; j < h; j++) { set_px(x, y + j); set_px(x + w - 1, y + j); }
    int fill = (w - 4) * percent / 100;
    for (int i = 0; i < fill; i++)
        for (int j = 2; j < h - 2; j++) set_px(x + 2 + i, y + j);
}
