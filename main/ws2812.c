#include "ws2812.h"
#include "driver/rmt_tx.h"
#include "driver/rmt_encoder.h"
#include "esp_log.h"

static const char *TAG = "WS2812";
static rmt_channel_handle_t s_chan;
static rmt_encoder_handle_t s_enc;

/* Độ phân giải 10 MHz -> 1 tick = 0.1 us.
 * bit 0: 0.3 us cao + 0.9 us thấp | bit 1: 0.9 us cao + 0.3 us thấp (WS2812 dung sai ±0.15 us)
 * Mã reset (>50 us mức thấp) tự có vì các lần gửi cách nhau nhiều ms. */
esp_err_t ws2812_init(int gpio_num)
{
    rmt_tx_channel_config_t tx_cfg = {
        .gpio_num = gpio_num,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = 48,
        .trans_queue_depth = 2,
    };
    esp_err_t err = rmt_new_tx_channel(&tx_cfg, &s_chan);
    if (err != ESP_OK) { ESP_LOGE(TAG, "rmt_new_tx_channel: %s", esp_err_to_name(err)); return err; }

    rmt_bytes_encoder_config_t enc_cfg = {
        .bit0 = { .level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9 },
        .bit1 = { .level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3 },
        .flags.msb_first = 1,
    };
    err = rmt_new_bytes_encoder(&enc_cfg, &s_enc);
    if (err != ESP_OK) { ESP_LOGE(TAG, "rmt_new_bytes_encoder: %s", esp_err_to_name(err)); return err; }

    return rmt_enable(s_chan);
}

esp_err_t ws2812_set(uint8_t r, uint8_t g, uint8_t b)
{
    const uint8_t grb[3] = { g, r, b };            /* WS2812 nhận thứ tự G-R-B */
    rmt_transmit_config_t tx = { .loop_count = 0 };
    esp_err_t err = rmt_transmit(s_chan, s_enc, grb, sizeof(grb), &tx);
    if (err != ESP_OK) return err;
    return rmt_tx_wait_all_done(s_chan, 100);
}
