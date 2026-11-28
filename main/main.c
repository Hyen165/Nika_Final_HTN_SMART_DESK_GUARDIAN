// /*
//  * SMART DESK GUARDIAN - ESP32-C3 + FreeRTOS (ESP-IDF >= 5.2, đã tương thích 6.0)
//  *
//  * 5 Tasks : SensorTask, SessionTask, ReminderTask, DisplayTask, AlertTask
//  * Queue   : q_events  (SensorTask / ReminderTask / Timer  ->  SessionTask)
//  * Semaphore (binary): g_btn_sem  (GPIO ISR -> SensorTask, nút nhấn)
//  * Software Timers   : t_tick (1 s, đánh thức ReminderTask), t_idle (one-shot, timeout không chuyển động)
//  * Mutex   : g_status_mtx (bảo vệ struct trạng thái dùng chung)
//  * Event Group: OCCUPIED / IDLE / BREAK_TIME / SESSION_ACTIVE
//  * Task Notification: SessionTask -> AlertTask (đổi màu LED / kiểu còi), t_tick -> ReminderTask
//  * NVS     : lưu thông số cấu hình (thời gian làm việc / nghỉ / idle / tự bắt đầu)
//  *
//  * Thứ tự ưu tiên khi xung đột:  ERROR > BREAK > điều khiển thủ công > PIR
//  */
// #include <stdio.h>
// #include <string.h>
// #include <stdbool.h>
// #include <stdint.h>
// #include "freertos/FreeRTOS.h"
// #include "freertos/task.h"
// #include "freertos/queue.h"
// #include "freertos/semphr.h"
// #include "freertos/event_groups.h"
// #include "freertos/timers.h"
// #include "driver/gpio.h"
// #include "esp_attr.h"
// #include "esp_log.h"
// #include "esp_timer.h"
// #include "nvs_flash.h"
// #include "nvs.h"

// #include "config.h"
// #include "ssd1306.h"
// #include "ws2812.h"

// static const char *TAG = "SDG";

// /* ============================ Kiểu dữ liệu ============================ */
// typedef enum { ST_READY, ST_WORKING, ST_IDLE, ST_BREAK, ST_ERROR } sdg_state_t;
// typedef enum { ERR_NONE, ERR_OLED, ERR_PIR_STUCK } sdg_err_t;

// typedef enum {
//     EVT_PIR_MOTION,      /* SensorTask: có chuyển động              */
//     EVT_BUTTON,          /* SensorTask: nhấn nút START/STOP         */
//     EVT_IDLE_TIMEOUT,    /* t_idle:     lâu không có chuyển động    */
//     EVT_BREAK_DUE,       /* ReminderTask: đủ giờ làm việc -> nghỉ   */
//     EVT_BREAK_DONE,      /* ReminderTask: hết giờ nghỉ              */
//     EVT_SESSION_ABANDON, /* ReminderTask: IDLE quá lâu -> hủy phiên */
//     EVT_FAULT,           /* arg = sdg_err_t                         */
//     EVT_FAULT_CLEARED,
// } evt_type_t;

// typedef struct { evt_type_t type; int32_t arg; } sdg_event_t;

// typedef struct {
//     uint32_t work_s, break_s, idle_timeout_s, abandon_s;
//     uint8_t  auto_start;
// } sdg_config_t;

// typedef struct {
//     sdg_state_t state;
//     sdg_err_t   err;
//     bool        manual;       /* phiên bắt đầu bằng nút */
//     uint32_t    worked_s;     /* thời gian làm việc tích lũy trong phiên */
//     uint32_t    break_s;      /* thời gian đã nghỉ */
//     uint32_t    idle_s;       /* thời gian đã IDLE */
// } sdg_status_t;

// #define EV_OCCUPIED        (1 << 0)
// #define EV_IDLE            (1 << 1)
// #define EV_BREAK_TIME      (1 << 2)
// #define EV_SESSION_ACTIVE  (1 << 3)

// /* ============================ Biến toàn cục ============================ */
// static sdg_config_t       g_cfg;
// static sdg_status_t       g_status;
// static SemaphoreHandle_t  g_status_mtx;
// static SemaphoreHandle_t  g_btn_sem;
// static QueueHandle_t      q_events;
// static EventGroupHandle_t g_ev;
// static TaskHandle_t       h_alert, h_reminder;
// static TimerHandle_t      t_tick, t_idle;
// static bool               g_oled_ok;

// static inline int64_t now_us(void) { return esp_timer_get_time(); }

// static void post_event(evt_type_t t, int32_t arg)
// {
//     sdg_event_t e = { .type = t, .arg = arg };
//     xQueueSend(q_events, &e, 0);
// }

// /* ================================ NVS ================================ */
// static void cfg_write(nvs_handle_t h)
// {
//     nvs_set_u32(h, "work_s",  g_cfg.work_s);
//     nvs_set_u32(h, "break_s", g_cfg.break_s);
//     nvs_set_u32(h, "idle_s",  g_cfg.idle_timeout_s);
//     nvs_set_u32(h, "aband_s", g_cfg.abandon_s);
//     nvs_set_u8 (h, "auto",    g_cfg.auto_start);
//     nvs_commit(h);
// }

// static void config_load(void)
// {
//     g_cfg = (sdg_config_t){ DEF_WORK_S, DEF_BREAK_S, DEF_IDLE_S, DEF_ABANDON_S, DEF_AUTO_START };

//     nvs_handle_t h;
//     if (nvs_open("sdg", NVS_READWRITE, &h) != ESP_OK) {
//         ESP_LOGW(TAG, "Khong mo duoc NVS, dung cau hinh mac dinh");
//         return;
//     }
//     bool need_save = SDG_FORCE_DEFAULT_CONFIG;
// #if !SDG_FORCE_DEFAULT_CONFIG
//     uint32_t v; uint8_t b;
//     if (nvs_get_u32(h, "work_s",  &v) == ESP_OK && v) g_cfg.work_s = v;          else need_save = true;
//     if (nvs_get_u32(h, "break_s", &v) == ESP_OK && v) g_cfg.break_s = v;         else need_save = true;
//     if (nvs_get_u32(h, "idle_s",  &v) == ESP_OK && v) g_cfg.idle_timeout_s = v;  else need_save = true;
//     if (nvs_get_u32(h, "aband_s", &v) == ESP_OK && v) g_cfg.abandon_s = v;       else need_save = true;
//     if (nvs_get_u8 (h, "auto",    &b) == ESP_OK)      g_cfg.auto_start = b;      else need_save = true;
// #endif
//     if (need_save) cfg_write(h);
//     nvs_close(h);
//     ESP_LOGI(TAG, "Config: work=%us break=%us idle=%us abandon=%us auto=%u",
//              (unsigned)g_cfg.work_s, (unsigned)g_cfg.break_s, (unsigned)g_cfg.idle_timeout_s,
//              (unsigned)g_cfg.abandon_s, (unsigned)g_cfg.auto_start);
// }

// /* ============================ Phần cứng ============================ */
// static void IRAM_ATTR button_isr(void *arg)
// {
//     BaseType_t hp = pdFALSE;
//     xSemaphoreGiveFromISR(g_btn_sem, &hp);
//     if (hp) portYIELD_FROM_ISR();
// }

// static void gpio_setup(void)
// {
//     gpio_config_t pir = {
//         .pin_bit_mask = 1ULL << PIN_PIR,
//         .mode = GPIO_MODE_INPUT,
//         .pull_down_en = GPIO_PULLDOWN_ENABLE,
//     };
//     gpio_config(&pir);

//     gpio_config_t btn = {
//         .pin_bit_mask = 1ULL << PIN_BUTTON,
//         .mode = GPIO_MODE_INPUT,
//         .pull_up_en = GPIO_PULLUP_ENABLE,
//         .intr_type = GPIO_INTR_NEGEDGE,
//     };
//     gpio_config(&btn);

//     gpio_config_t buz = {
//         .pin_bit_mask = 1ULL << PIN_BUZZER,
//         .mode = GPIO_MODE_OUTPUT,
//     };
//     gpio_config(&buz);
//     gpio_set_level(PIN_BUZZER, !BUZZER_ACTIVE_LEVEL);

//     gpio_install_isr_service(0);
//     gpio_isr_handler_add(PIN_BUTTON, button_isr, NULL);
// }

// static void rgb_init(void)
// {
//     ESP_ERROR_CHECK(ws2812_init(PIN_LED_DATA));
//     ws2812_set(0, 0, 0);
// }

// /* Đặt màu (0-255 mỗi kênh), tự nhân với LED_BRIGHTNESS_PCT. Chỉ gửi dữ liệu khi màu đổi. */
// static void rgb_set(uint8_t r, uint8_t g, uint8_t b)
// {
//     static uint32_t last = 0xFFFFFFFF;
//     uint32_t key = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
//     if (key == last) return;
//     last = key;
//     ws2812_set((uint8_t)(r * LED_BRIGHTNESS_PCT / 100),
//                (uint8_t)(g * LED_BRIGHTNESS_PCT / 100),
//                (uint8_t)(b * LED_BRIGHTNESS_PCT / 100));
// }

// static void buzzer_set(bool on)
// {
//     gpio_set_level(PIN_BUZZER, on ? BUZZER_ACTIVE_LEVEL : !BUZZER_ACTIVE_LEVEL);
// }

// /* ============================ Software timers ============================ */
// static void tick_cb(TimerHandle_t t)  { if (h_reminder) xTaskNotifyGive(h_reminder); }
// static void idle_cb(TimerHandle_t t)  { post_event(EVT_IDLE_TIMEOUT, 0); }

// /* ============================ SensorTask ============================
//  * - Nút: ISR -> binary semaphore -> debounce -> EVT_BUTTON
//  * - PIR: đọc mức mỗi 100 ms, báo EVT_PIR_MOTION mỗi 1 s khi chân đang HIGH
//  *   (HC-SR501 giữ HIGH liên tục khi còn chuyển động nên không dựa vào cạnh lên).
//  * - Bỏ qua PIR trong thời gian warm-up. Nếu PIR HIGH quá lâu -> báo lỗi. */
// static void sensor_task(void *arg)
// {
//     const int64_t boot_us = now_us();
//     int64_t last_post_us = 0, high_since_us = 0;
//     bool fault_sent = false;

//     while (1) {
//         if (xSemaphoreTake(g_btn_sem, pdMS_TO_TICKS(SDG_PIR_POLL_MS)) == pdTRUE) {
//             vTaskDelay(pdMS_TO_TICKS(SDG_BTN_DEBOUNCE_MS));
//             while (xSemaphoreTake(g_btn_sem, 0) == pdTRUE) { /* xả các xung dội */ }
//             if (gpio_get_level(PIN_BUTTON) == 0) post_event(EVT_BUTTON, 0);
//         }

//         int64_t now = now_us();
//         if (now - boot_us < (int64_t)SDG_PIR_WARMUP_S * 1000000LL) continue;

//         if (gpio_get_level(PIN_PIR)) {
//             if (now - last_post_us >= 1000000LL) {
//                 post_event(EVT_PIR_MOTION, 0);
//                 last_post_us = now;
//             }
//             if (high_since_us == 0) {
//                 high_since_us = now;
//             } else if (!fault_sent && now - high_since_us >= (int64_t)SDG_PIR_STUCK_S * 1000000LL) {
//                 post_event(EVT_FAULT, ERR_PIR_STUCK);
//                 fault_sent = true;
//             }
//         } else {
//             high_since_us = 0;
//             if (fault_sent) { post_event(EVT_FAULT_CLEARED, 0); fault_sent = false; }
//         }
//     }
// }

// /* ============================ SessionTask (State Machine) ============================ */
// static sdg_state_t s_state = ST_READY;
// static sdg_err_t   s_err   = ERR_NONE;
// static bool        s_manual = false;
// static int64_t     s_lockout_until_us = 0;   /* sau khi bấm STOP, tạm bỏ qua PIR để khỏi tự start lại */

// static void set_state(sdg_state_t ns, sdg_err_t err, bool manual)
// {
//     sdg_state_t prev = s_state;
//     s_state = ns; s_err = err; s_manual = manual;

//     xSemaphoreTake(g_status_mtx, portMAX_DELAY);
//     g_status.state  = ns;
//     g_status.err    = err;
//     g_status.manual = manual;
//     g_status.idle_s = 0;
//     if (ns == ST_READY || ns == ST_ERROR) { g_status.worked_s = 0; g_status.break_s = 0; }
//     if (ns == ST_BREAK)                   { g_status.break_s = 0; }
//     if (ns == ST_WORKING && prev == ST_READY) g_status.worked_s = 0;
//     xSemaphoreGive(g_status_mtx);

//     xEventGroupClearBits(g_ev, EV_OCCUPIED | EV_IDLE | EV_BREAK_TIME | EV_SESSION_ACTIVE);
//     switch (ns) {
//     case ST_WORKING: xEventGroupSetBits(g_ev, EV_SESSION_ACTIVE | EV_OCCUPIED); break;
//     case ST_IDLE:    xEventGroupSetBits(g_ev, EV_SESSION_ACTIVE | EV_IDLE);     break;
//     case ST_BREAK:   xEventGroupSetBits(g_ev, EV_BREAK_TIME);                   break;
//     default: break;
//     }

//     if (ns == ST_WORKING && !manual) xTimerReset(t_idle, 0);   /* phiên thủ công: không dùng PIR để tạo IDLE */
//     else                             xTimerStop(t_idle, 0);

//     xTaskNotify(h_alert, (uint32_t)ns | ((uint32_t)err << 8), eSetValueWithOverwrite);

//     static const char *names[] = { "READY", "WORKING", "IDLE", "BREAK", "ERROR" };
//     ESP_LOGI(TAG, "State: %s -> %s%s", names[prev], names[ns], manual ? " (manual)" : "");
// }

// static void session_task(void *arg)
// {
//     set_state(g_oled_ok ? ST_READY : ST_ERROR, g_oled_ok ? ERR_NONE : ERR_OLED, false);

//     sdg_event_t e;
//     while (1) {
//         if (xQueueReceive(q_events, &e, portMAX_DELAY) != pdTRUE) continue;
//         int64_t now = now_us();

//         switch (e.type) {
//         case EVT_PIR_MOTION:
//             switch (s_state) {
//             case ST_READY:
//                 if (g_cfg.auto_start && now >= s_lockout_until_us) set_state(ST_WORKING, ERR_NONE, false);
//                 break;
//             case ST_WORKING:
//                 if (!s_manual) { xTimerReset(t_idle, 0); xEventGroupSetBits(g_ev, EV_OCCUPIED); }
//                 break;
//             case ST_IDLE:    /* quay lại bàn -> tiếp tục phiên đang tạm dừng */
//                 set_state(ST_WORKING, ERR_NONE, false);
//                 break;
//             default: break;  /* BREAK / ERROR: bỏ qua PIR */
//             }
//             break;

//         case EVT_BUTTON:
//             switch (s_state) {
//             case ST_READY:
//                 set_state(ST_WORKING, ERR_NONE, true);           /* START thủ công */
//                 break;
//             case ST_WORKING:
//             case ST_IDLE:
//                 ESP_LOGI(TAG, "Phien ket thuc, lam viec %us", (unsigned)g_status.worked_s);
//                 s_lockout_until_us = now + (int64_t)SDG_STOP_LOCKOUT_S * 1000000LL;
//                 set_state(ST_READY, ERR_NONE, false);             /* STOP */
//                 break;
//             case ST_BREAK:                                        /* bỏ qua phần nghỉ còn lại */
//                 s_lockout_until_us = now + (int64_t)SDG_STOP_LOCKOUT_S * 1000000LL;
//                 set_state(ST_READY, ERR_NONE, false);
//                 break;
//             case ST_ERROR:                                        /* xác nhận lỗi */
//                 set_state(ST_READY, ERR_NONE, false);
//                 break;
//             default: break;
//             }
//             break;

//         case EVT_IDLE_TIMEOUT:
//             /* t_idle đang chạy lại = đã có chuyển động mới sau khi hết hạn -> bỏ qua sự kiện cũ */
//             if (s_state == ST_WORKING && !s_manual && !xTimerIsTimerActive(t_idle))
//                 set_state(ST_IDLE, ERR_NONE, false);
//             break;

//         case EVT_BREAK_DUE:                                       /* BREAK ưu tiên cao hơn thủ công và PIR */
//             if (s_state == ST_WORKING) set_state(ST_BREAK, ERR_NONE, false);
//             break;

//         case EVT_BREAK_DONE:
//             if (s_state == ST_BREAK) set_state(ST_READY, ERR_NONE, false);
//             break;

//         case EVT_SESSION_ABANDON:
//             if (s_state == ST_IDLE) set_state(ST_READY, ERR_NONE, false);
//             break;

//         case EVT_FAULT:
//             set_state(ST_ERROR, (sdg_err_t)e.arg, false);
//             break;

//         case EVT_FAULT_CLEARED:
//             if (s_state == ST_ERROR && s_err == ERR_PIR_STUCK) set_state(ST_READY, ERR_NONE, false);
//             break;

//         default: break;
//         }
//     }
// }

// /* ============================ ReminderTask ============================
//  * Được t_tick (1 s) đánh thức bằng Task Notification. Đếm giây theo Event Group:
//  *   BREAK_TIME -> đếm nghỉ; IDLE -> đếm idle; SESSION_ACTIVE -> đếm làm việc. */
// static void reminder_task(void *arg)
// {
//     while (1) {
//         uint32_t n = ulTaskNotifyTake(pdTRUE, portMAX_DELAY);   /* n = số tick (gộp nếu bị trễ) */
//         EventBits_t b = xEventGroupGetBits(g_ev);
//         bool due = false, done = false, abandon = false;

//         xSemaphoreTake(g_status_mtx, portMAX_DELAY);
//         if (b & EV_BREAK_TIME) {
//             g_status.break_s += n;
//             done = g_status.break_s >= g_cfg.break_s;
//         } else if (b & EV_IDLE) {
//             g_status.idle_s += n;
//             abandon = g_status.idle_s >= g_cfg.abandon_s;
//         } else if (b & EV_SESSION_ACTIVE) {
//             g_status.worked_s += n;
//             due = g_status.worked_s >= g_cfg.work_s;
//         }
//         xSemaphoreGive(g_status_mtx);

//         if (due)     post_event(EVT_BREAK_DUE, 0);
//         if (done)    post_event(EVT_BREAK_DONE, 0);
//         if (abandon) post_event(EVT_SESSION_ABANDON, 0);
//     }
// }

// /* ============================ AlertTask ============================
//  * Nhận Task Notification khi đổi trạng thái, chạy mẫu LED/còi theo chu kỳ 100 ms. */
// static void alert_task(void *arg)
// {
//     sdg_state_t st = ST_READY;
//     sdg_err_t err = ERR_NONE;
//     int64_t since = now_us();
//     uint32_t val;

//     while (1) {
//         if (xTaskNotifyWait(0, UINT32_MAX, &val, pdMS_TO_TICKS(100)) == pdTRUE) {
//             st = (sdg_state_t)(val & 0xFF);
//             err = (sdg_err_t)((val >> 8) & 0xFF);
//             since = now_us();
//             buzzer_set(false);
//         }
//         int64_t age_ms = (now_us() - since) / 1000;

//         switch (st) {
//         case ST_READY:   rgb_set(0, 0, 255);   buzzer_set(false); break;
//         case ST_WORKING: rgb_set(0, 255, 0);   buzzer_set(false); break;
//         case ST_IDLE:    rgb_set(255, 170, 0); buzzer_set(false); break;   /* vàng (tinh chỉnh kênh G nếu LED ra màu cam) */
//         case ST_BREAK:
//             rgb_set(255, 0, 0);
//             buzzer_set(age_ms < SDG_BREAK_BEEP_MS && (age_ms % 1000) < 250);   /* bíp 250 ms mỗi giây */
//             break;
//         case ST_ERROR:
//             if ((age_ms % 600) < 300) rgb_set(255, 0, 0); else rgb_set(0, 0, 0);
//             buzzer_set(age_ms < SDG_ERROR_BEEP_MS && (age_ms % 1000) < 100);   /* bíp ngắn dồn dập */
//             (void)err;
//             break;
//         default: break;
//         }
//     }
// }

// /* ============================ DisplayTask ============================ */
// static void fmt_time(char *out, size_t n, uint32_t s)
// {
//     if (s >= 3600) snprintf(out, n, "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)((s % 3600) / 60), (unsigned)(s % 60));
//     else           snprintf(out, n, "%02u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
// }

// static uint32_t remain(uint32_t limit, uint32_t cur) { return limit > cur ? limit - cur : 0; }
// static int      pct(uint32_t cur, uint32_t limit)    { return limit ? (int)((uint64_t)cur * 100 / limit) : 0; }

// static void render(const sdg_status_t *s)
// {
//     char big[16], t[16], line[40];

//     switch (s->state) {
//     case ST_READY:
//         ssd1306_text_center(0, "READY", 2);
//         fmt_time(big, sizeof big, g_cfg.work_s);
//         ssd1306_text_center(3, big, 2);
//         ssd1306_text_center(5, "WORK TIME", 1);
//         ssd1306_text_center(7, "MOVE OR PRESS BUTTON", 1);
//         break;

//     case ST_WORKING:
//         ssd1306_text_center(0, "WORKING", 2);
//         fmt_time(big, sizeof big, s->worked_s);
//         ssd1306_text_center(3, big, 2);
//         fmt_time(t, sizeof t, remain(g_cfg.work_s, s->worked_s));
//         snprintf(line, sizeof line, "BREAK IN %s", t);
//         ssd1306_text_center(5, line, 1);
//         ssd1306_text_center(6, s->manual ? "MODE: MANUAL" : "MODE: AUTO", 1);
//         ssd1306_bar(0, 57, 128, 7, pct(s->worked_s, g_cfg.work_s));
//         break;

//     case ST_IDLE:
//         ssd1306_text_center(0, "IDLE", 2);
//         fmt_time(big, sizeof big, s->worked_s);
//         ssd1306_text_center(3, big, 2);
//         ssd1306_text_center(5, "PAUSED - NO MOTION", 1);
//         fmt_time(t, sizeof t, remain(g_cfg.abandon_s, s->idle_s));
//         snprintf(line, sizeof line, "AUTO END IN %s", t);
//         ssd1306_text_center(6, line, 1);
//         ssd1306_bar(0, 57, 128, 7, pct(s->worked_s, g_cfg.work_s));
//         break;

//     case ST_BREAK:
//         ssd1306_text_center(0, "BREAK TIME", 2);
//         fmt_time(big, sizeof big, remain(g_cfg.break_s, s->break_s));
//         ssd1306_text_center(3, big, 2);
//         ssd1306_text_center(5, "STAND UP & STRETCH", 1);
//         ssd1306_text_center(6, "PRESS BTN TO SKIP", 1);
//         ssd1306_bar(0, 57, 128, 7, pct(s->break_s, g_cfg.break_s));
//         break;

//     case ST_ERROR:
//     default:
//         ssd1306_text_center(0, "ERROR", 2);
//         ssd1306_text_center(4, s->err == ERR_PIR_STUCK ? "PIR STUCK HIGH" : "OLED FAULT", 1);
//         ssd1306_text_center(6, "PRESS BTN TO CLEAR", 1);
//         break;
//     }
// }

// /* Chỉ DisplayTask truy cập bus I2C nên không cần mutex I2C. */
// static void display_task(void *arg)
// {
//     int fail = 0;
//     bool fault_sent = false;

//     while (1) {
//         sdg_status_t s;
//         xSemaphoreTake(g_status_mtx, portMAX_DELAY);
//         s = g_status;
//         xSemaphoreGive(g_status_mtx);

//         ssd1306_clear();
//         render(&s);
//         if (ssd1306_flush() == ESP_OK) {
//             fail = 0;
//         } else if (++fail >= 5 && !fault_sent) {
//             post_event(EVT_FAULT, ERR_OLED);
//             fault_sent = true;
//         }
//         vTaskDelay(pdMS_TO_TICKS(250));
//     }
// }

// /* ================================ app_main ================================ */
// void app_main(void)
// {
//     esp_err_t err = nvs_flash_init();
//     if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
//         ESP_ERROR_CHECK(nvs_flash_erase());
//         err = nvs_flash_init();
//     }
//     ESP_ERROR_CHECK(err);
//     config_load();

//     g_status_mtx = xSemaphoreCreateMutex();
//     g_btn_sem    = xSemaphoreCreateBinary();
//     q_events     = xQueueCreate(16, sizeof(sdg_event_t));
//     g_ev         = xEventGroupCreate();
//     configASSERT(g_status_mtx && g_btn_sem && q_events && g_ev);

//     memset(&g_status, 0, sizeof g_status);
//     g_status.state = ST_READY;

//     rgb_init();
//     gpio_setup();
//     g_oled_ok = (ssd1306_init(PIN_OLED_SDA, PIN_OLED_SCL, OLED_I2C_ADDR, OLED_I2C_FREQ_HZ) == ESP_OK);
//     if (!g_oled_ok) ESP_LOGE(TAG, "OLED khong phan hoi -> vao trang thai ERROR (nhan nut de bo qua)");

//     t_tick = xTimerCreate("tick", pdMS_TO_TICKS(1000), pdTRUE, NULL, tick_cb);
//     t_idle = xTimerCreate("idle", pdMS_TO_TICKS(g_cfg.idle_timeout_s * 1000), pdFALSE, NULL, idle_cb);
//     configASSERT(t_tick && t_idle);

//     xTaskCreate(alert_task,    "AlertTask",    2048, NULL, 4, &h_alert);
//     xTaskCreate(reminder_task, "ReminderTask", 2048, NULL, 4, &h_reminder);
//     xTaskCreate(sensor_task,   "SensorTask",   2048, NULL, 5, NULL);
//     if (g_oled_ok) xTaskCreate(display_task, "DisplayTask", 4096, NULL, 3, NULL);
//     xTaskCreate(session_task,  "SessionTask",  3072, NULL, 5, NULL);   /* tạo sau cùng: cần h_alert */

//     xTimerStart(t_tick, 0);
//     ESP_LOGI(TAG, "Smart Desk Guardian started");
// }




/*
 * SMART DESK GUARDIAN - ESP32-C3 + FreeRTOS
 * ESP-IDF >= 5.2 (compatible with ESP-IDF 6.0)
 *
 * 5 Tasks:
 *   SensorTask, SessionTask, ReminderTask,
 *   DisplayTask, AlertTask
 *
 * Queue:
 *   q_events (SensorTask / ReminderTask / Timer -> SessionTask)
 *
 * Semaphore:
 *   g_btn_sem (GPIO ISR -> SensorTask)
 *
 * Software Timers:
 *   t_tick (1 second)
 *   t_idle (one-shot idle timeout)
 *
 * Mutex:
 *   g_status_mtx
 *
 * Event Group:
 *   OCCUPIED / IDLE / BREAK_TIME / SESSION_ACTIVE
 *
 * Task Notification:
 *   SessionTask -> AlertTask
 *   t_tick -> ReminderTask
 *
 * NVS:
 *   Work / Break / Idle / Abandon / Auto-start
 *
 * Priority:
 *   ERROR > BREAK > MANUAL > PIR
 */

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"
#include "freertos/timers.h"

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "nvs_flash.h"
#include "nvs.h"

#include "config.h"
#include "ssd1306.h"
#include "ws2812.h"

static const char *TAG = "SDG";

/* ============================================================
 * DATA TYPES
 * ============================================================ */

typedef enum {
    ST_READY,
    ST_WORKING,
    ST_IDLE,
    ST_BREAK,
    ST_ERROR
} sdg_state_t;

typedef enum {
    ERR_NONE,
    ERR_OLED,
    ERR_PIR_STUCK
} sdg_err_t;

typedef enum {
    EVT_PIR_MOTION,
    EVT_BUTTON,
    EVT_IDLE_TIMEOUT,
    EVT_BREAK_DUE,
    EVT_BREAK_DONE,
    EVT_SESSION_ABANDON,
    EVT_FAULT,
    EVT_FAULT_CLEARED
} evt_type_t;

typedef struct {
    evt_type_t type;
    int32_t arg;
} sdg_event_t;

typedef struct {
    uint32_t work_s;
    uint32_t break_s;
    uint32_t idle_timeout_s;
    uint32_t abandon_s;
    uint8_t auto_start;
} sdg_config_t;

typedef struct {
    sdg_state_t state;
    sdg_err_t err;

    bool manual;

    uint32_t worked_s;
    uint32_t break_s;
    uint32_t idle_s;

} sdg_status_t;

/* ============================================================
 * EVENT GROUP BITS
 * ============================================================ */

#define EV_OCCUPIED        (1 << 0)
#define EV_IDLE            (1 << 1)
#define EV_BREAK_TIME      (1 << 2)
#define EV_SESSION_ACTIVE  (1 << 3)

/* ============================================================
 * GLOBAL VARIABLES
 * ============================================================ */

static sdg_config_t g_cfg;
static sdg_status_t g_status;

static SemaphoreHandle_t g_status_mtx;
static SemaphoreHandle_t g_btn_sem;

static QueueHandle_t q_events;

static EventGroupHandle_t g_ev;

static TaskHandle_t h_alert;
static TaskHandle_t h_reminder;

static TimerHandle_t t_tick;
static TimerHandle_t t_idle;

static bool g_oled_ok;

/* ============================================================
 * TIME
 * ============================================================ */

static inline int64_t now_us(void)
{
    return esp_timer_get_time();
}

/* ============================================================
 * EVENT QUEUE
 * ============================================================ */

static void post_event(evt_type_t t, int32_t arg)
{
    sdg_event_t e = {
        .type = t,
        .arg = arg
    };

    if (xQueueSend(q_events, &e, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Event queue full! Event=%d dropped", (int)t);
    }
}

/* ============================================================
 * NVS CONFIGURATION
 * ============================================================ */

static void cfg_write(nvs_handle_t h)
{
    nvs_set_u32(h, "work_s", g_cfg.work_s);
    nvs_set_u32(h, "break_s", g_cfg.break_s);
    nvs_set_u32(h, "idle_s", g_cfg.idle_timeout_s);
    nvs_set_u32(h, "aband_s", g_cfg.abandon_s);

    nvs_set_u8(h, "auto", g_cfg.auto_start);

    nvs_commit(h);
}

static void config_load(void)
{
    g_cfg = (sdg_config_t) {
        DEF_WORK_S,
        DEF_BREAK_S,
        DEF_IDLE_S,
        DEF_ABANDON_S,
        DEF_AUTO_START
    };

    nvs_handle_t h;

    if (nvs_open("sdg", NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "Cannot open NVS, using default config");
        return;
    }

    bool need_save = SDG_FORCE_DEFAULT_CONFIG;

#if !SDG_FORCE_DEFAULT_CONFIG

    uint32_t v;
    uint8_t b;

    if (nvs_get_u32(h, "work_s", &v) == ESP_OK && v)
        g_cfg.work_s = v;
    else
        need_save = true;

    if (nvs_get_u32(h, "break_s", &v) == ESP_OK && v)
        g_cfg.break_s = v;
    else
        need_save = true;

    if (nvs_get_u32(h, "idle_s", &v) == ESP_OK && v)
        g_cfg.idle_timeout_s = v;
    else
        need_save = true;

    if (nvs_get_u32(h, "aband_s", &v) == ESP_OK && v)
        g_cfg.abandon_s = v;
    else
        need_save = true;

    if (nvs_get_u8(h, "auto", &b) == ESP_OK)
        g_cfg.auto_start = b;
    else
        need_save = true;

#endif

    if (need_save)
        cfg_write(h);

    nvs_close(h);

    ESP_LOGI(TAG,
        "Config: work=%us break=%us idle=%us abandon=%us auto=%u",
        (unsigned)g_cfg.work_s,
        (unsigned)g_cfg.break_s,
        (unsigned)g_cfg.idle_timeout_s,
        (unsigned)g_cfg.abandon_s,
        (unsigned)g_cfg.auto_start
    );
}

/* ============================================================
 * HARDWARE
 * ============================================================ */

static void IRAM_ATTR button_isr(void *arg)
{
    BaseType_t hp = pdFALSE;

    xSemaphoreGiveFromISR(g_btn_sem, &hp);

    if (hp)
        portYIELD_FROM_ISR();
}

static void gpio_setup(void)
{
    gpio_config_t pir = {
        .pin_bit_mask = 1ULL << PIN_PIR,
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
    };

    ESP_ERROR_CHECK(gpio_config(&pir));

    gpio_config_t btn = {
        .pin_bit_mask = 1ULL << PIN_BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };

    ESP_ERROR_CHECK(gpio_config(&btn));

    gpio_config_t buz = {
        .pin_bit_mask = 1ULL << PIN_BUZZER,
        .mode = GPIO_MODE_OUTPUT,
    };

    ESP_ERROR_CHECK(gpio_config(&buz));

    gpio_set_level(PIN_BUZZER, !BUZZER_ACTIVE_LEVEL);

    ESP_ERROR_CHECK(gpio_install_isr_service(0));

    ESP_ERROR_CHECK(
        gpio_isr_handler_add(PIN_BUTTON, button_isr, NULL)
    );
}

static void rgb_init(void)
{
    ESP_ERROR_CHECK(ws2812_init(PIN_LED_DATA));

    ws2812_set(0, 0, 0);
}

static void rgb_set(uint8_t r, uint8_t g, uint8_t b)
{
    static uint32_t last = 0xFFFFFFFF;

    uint32_t key =
        ((uint32_t)r << 16) |
        ((uint32_t)g << 8) |
        b;

    if (key == last)
        return;

    last = key;

    ws2812_set(
        (uint8_t)(r * LED_BRIGHTNESS_PCT / 100),
        (uint8_t)(g * LED_BRIGHTNESS_PCT / 100),
        (uint8_t)(b * LED_BRIGHTNESS_PCT / 100)
    );
}

static void buzzer_set(bool on)
{
    gpio_set_level(
        PIN_BUZZER,
        on ? BUZZER_ACTIVE_LEVEL : !BUZZER_ACTIVE_LEVEL
    );
}

/* ============================================================
 * SOFTWARE TIMERS
 * ============================================================ */

static void tick_cb(TimerHandle_t t)
{
    if (h_reminder)
        xTaskNotifyGive(h_reminder);
}

static void idle_cb(TimerHandle_t t)
{
    post_event(EVT_IDLE_TIMEOUT, 0);
}

/* ============================================================
 * SENSOR TASK
 *
 * BUTTON:
 *   ISR -> Binary Semaphore -> Debounce -> EVT_BUTTON
 *
 * PIR:
 *   Poll every 100 ms
 *   Log only when GPIO level changes
 *   Post motion event every 1 second while HIGH
 *
 * PIR STUCK:
 *   Detect continuously HIGH signal
 * ============================================================ */

static void sensor_task(void *arg)
{
    const int64_t boot_us = now_us();

    int64_t last_post_us = 0;
    int64_t high_since_us = 0;

    bool fault_sent = false;

    /* NEW: Track previous PIR level */
    int last_pir_level = -1;

    ESP_LOGI(TAG, "SensorTask started");

    while (1) {

        /* ---------------- BUTTON ---------------- */

        if (xSemaphoreTake(
                g_btn_sem,
                pdMS_TO_TICKS(SDG_PIR_POLL_MS)
            ) == pdTRUE) {

            vTaskDelay(
                pdMS_TO_TICKS(SDG_BTN_DEBOUNCE_MS)
            );

            while (xSemaphoreTake(g_btn_sem, 0) == pdTRUE) {
                /* Clear bouncing interrupts */
            }

            if (gpio_get_level(PIN_BUTTON) == 0) {
                ESP_LOGI(TAG, "Button pressed");

                post_event(EVT_BUTTON, 0);
            }
        }

        /* ---------------- PIR WARM-UP ---------------- */

        int64_t now = now_us();

        if (now - boot_us <
            (int64_t)SDG_PIR_WARMUP_S * 1000000LL) {

            continue;
        }

        /* ---------------- READ PIR ---------------- */

        int pir_level = gpio_get_level(PIN_PIR);

        /*
         * NEW:
         * Log only when PIR signal changes.
         *
         * UNKNOWN -> HIGH
         * UNKNOWN -> LOW
         * LOW -> HIGH
         * HIGH -> LOW
         */

        if (pir_level != last_pir_level) {

            ESP_LOGI(
                TAG,
                "PIR state changed: %s -> %s",
                last_pir_level == -1 ? "UNKNOWN" :
                    (last_pir_level ? "HIGH" : "LOW"),
                pir_level ? "HIGH" : "LOW"
            );

            last_pir_level = pir_level;
        }

        /* ---------------- PIR HIGH ---------------- */

        if (pir_level) {

            if (now - last_post_us >= 1000000LL) {

                post_event(EVT_PIR_MOTION, 0);

                last_post_us = now;
            }

            if (high_since_us == 0) {

                high_since_us = now;

            } else if (
                !fault_sent &&
                now - high_since_us >=
                (int64_t)SDG_PIR_STUCK_S * 1000000LL
            ) {

                ESP_LOGE(TAG, "PIR stuck HIGH!");

                post_event(EVT_FAULT, ERR_PIR_STUCK);

                fault_sent = true;
            }

        } else {

            /* ---------------- PIR LOW ---------------- */

            high_since_us = 0;

            if (fault_sent) {

                ESP_LOGI(TAG, "PIR signal recovered");

                post_event(EVT_FAULT_CLEARED, 0);

                fault_sent = false;
            }
        }
    }
}

/* ============================================================
 * SESSION TASK - STATE MACHINE
 * ============================================================ */

static sdg_state_t s_state = ST_READY;
static sdg_err_t s_err = ERR_NONE;

static bool s_manual = false;

static int64_t s_lockout_until_us = 0;

static void set_state(
    sdg_state_t ns,
    sdg_err_t err,
    bool manual
)
{
    sdg_state_t prev = s_state;

    s_state = ns;
    s_err = err;
    s_manual = manual;

    xSemaphoreTake(g_status_mtx, portMAX_DELAY);

    g_status.state = ns;
    g_status.err = err;
    g_status.manual = manual;

    g_status.idle_s = 0;

    if (ns == ST_READY || ns == ST_ERROR) {
        g_status.worked_s = 0;
        g_status.break_s = 0;
    }

    if (ns == ST_BREAK)
        g_status.break_s = 0;

    if (ns == ST_WORKING && prev == ST_READY)
        g_status.worked_s = 0;

    xSemaphoreGive(g_status_mtx);

    /* EVENT GROUP */

    xEventGroupClearBits(
        g_ev,
        EV_OCCUPIED |
        EV_IDLE |
        EV_BREAK_TIME |
        EV_SESSION_ACTIVE
    );

    switch (ns) {

    case ST_WORKING:
        xEventGroupSetBits(
            g_ev,
            EV_SESSION_ACTIVE | EV_OCCUPIED
        );
        break;

    case ST_IDLE:
        xEventGroupSetBits(
            g_ev,
            EV_SESSION_ACTIVE | EV_IDLE
        );
        break;

    case ST_BREAK:
        xEventGroupSetBits(g_ev, EV_BREAK_TIME);
        break;

    default:
        break;
    }

    /* IDLE TIMER */

    if (ns == ST_WORKING && !manual)
        xTimerReset(t_idle, 0);
    else
        xTimerStop(t_idle, 0);

    /* ALERT TASK NOTIFICATION */

    xTaskNotify(
        h_alert,
        (uint32_t)ns | ((uint32_t)err << 8),
        eSetValueWithOverwrite
    );

    static const char *names[] = {
        "READY",
        "WORKING",
        "IDLE",
        "BREAK",
        "ERROR"
    };

    ESP_LOGI(
        TAG,
        "State: %s -> %s%s",
        names[prev],
        names[ns],
        manual ? " (manual)" : ""
    );
}

static void session_task(void *arg)
{
    set_state(
        g_oled_ok ? ST_READY : ST_ERROR,
        g_oled_ok ? ERR_NONE : ERR_OLED,
        false
    );

    sdg_event_t e;

    while (1) {

        if (xQueueReceive(
                q_events,
                &e,
                portMAX_DELAY
            ) != pdTRUE) {

            continue;
        }

        int64_t now = now_us();

        switch (e.type) {

        case EVT_PIR_MOTION:

            switch (s_state) {

            case ST_READY:

                if (
                    g_cfg.auto_start &&
                    now >= s_lockout_until_us
                ) {
                    ESP_LOGI(TAG, "PIR detected -> AUTO START");

                    set_state(ST_WORKING, ERR_NONE, false);
                }

                break;

            case ST_WORKING:

                if (!s_manual) {

                    xTimerReset(t_idle, 0);

                    xEventGroupSetBits(
                        g_ev,
                        EV_OCCUPIED
                    );
                }

                break;

            case ST_IDLE:

                ESP_LOGI(TAG, "PIR detected -> RESUME SESSION");

                set_state(ST_WORKING, ERR_NONE, false);

                break;

            default:
                break;
            }

            break;

        case EVT_BUTTON:

            switch (s_state) {

            case ST_READY:

                ESP_LOGI(TAG, "Manual START");

                set_state(ST_WORKING, ERR_NONE, true);

                break;

            case ST_WORKING:
            case ST_IDLE:

                ESP_LOGI(
                    TAG,
                    "Session stopped, worked=%us",
                    (unsigned)g_status.worked_s
                );

                s_lockout_until_us =
                    now +
                    (int64_t)SDG_STOP_LOCKOUT_S * 1000000LL;

                set_state(ST_READY, ERR_NONE, false);

                break;

            case ST_BREAK:

                ESP_LOGI(TAG, "Break skipped");

                s_lockout_until_us =
                    now +
                    (int64_t)SDG_STOP_LOCKOUT_S * 1000000LL;

                set_state(ST_READY, ERR_NONE, false);

                break;

            case ST_ERROR:

                ESP_LOGI(TAG, "Error acknowledged");

                set_state(ST_READY, ERR_NONE, false);

                break;

            default:
                break;
            }

            break;

        case EVT_IDLE_TIMEOUT:

            if (
                s_state == ST_WORKING &&
                !s_manual &&
                !xTimerIsTimerActive(t_idle)
            ) {

                ESP_LOGI(TAG, "No motion -> IDLE");

                set_state(ST_IDLE, ERR_NONE, false);
            }

            break;

        case EVT_BREAK_DUE:

            if (s_state == ST_WORKING) {

                ESP_LOGI(TAG, "Work time reached -> BREAK");

                set_state(ST_BREAK, ERR_NONE, false);
            }

            break;

        case EVT_BREAK_DONE:

            if (s_state == ST_BREAK) {

                ESP_LOGI(TAG, "Break completed");

                set_state(ST_READY, ERR_NONE, false);
            }

            break;

        case EVT_SESSION_ABANDON:

            if (s_state == ST_IDLE) {

                ESP_LOGI(TAG, "Session abandoned");

                set_state(ST_READY, ERR_NONE, false);
            }

            break;

        case EVT_FAULT:

            ESP_LOGE(TAG, "FAULT detected: %ld", (long)e.arg);

            set_state(ST_ERROR, (sdg_err_t)e.arg, false);

            break;

        case EVT_FAULT_CLEARED:

            if (
                s_state == ST_ERROR &&
                s_err == ERR_PIR_STUCK
            ) {

                ESP_LOGI(TAG, "PIR fault cleared");

                set_state(ST_READY, ERR_NONE, false);
            }

            break;

        default:
            break;
        }
    }
}

/* ============================================================
 * REMINDER TASK
 * ============================================================ */

static void reminder_task(void *arg)
{
    ESP_LOGI(TAG, "ReminderTask started");

    while (1) {

        uint32_t n = ulTaskNotifyTake(
            pdTRUE,
            portMAX_DELAY
        );

        EventBits_t b = xEventGroupGetBits(g_ev);

        bool due = false;
        bool done = false;
        bool abandon = false;

        xSemaphoreTake(g_status_mtx, portMAX_DELAY);

        if (b & EV_BREAK_TIME) {

            g_status.break_s += n;

            done = g_status.break_s >= g_cfg.break_s;

        } else if (b & EV_IDLE) {

            g_status.idle_s += n;

            abandon =
                g_status.idle_s >= g_cfg.abandon_s;

        } else if (b & EV_SESSION_ACTIVE) {

            g_status.worked_s += n;

            due =
                g_status.worked_s >= g_cfg.work_s;
        }

        xSemaphoreGive(g_status_mtx);

        if (due)
            post_event(EVT_BREAK_DUE, 0);

        if (done)
            post_event(EVT_BREAK_DONE, 0);

        if (abandon)
            post_event(EVT_SESSION_ABANDON, 0);
    }
}

/* ============================================================
 * ALERT TASK
 * ============================================================ */

static void alert_task(void *arg)
{
    sdg_state_t st = ST_READY;
    sdg_err_t err = ERR_NONE;

    int64_t since = now_us();

    uint32_t val;

    ESP_LOGI(TAG, "AlertTask started");

    while (1) {

        if (
            xTaskNotifyWait(
                0,
                UINT32_MAX,
                &val,
                pdMS_TO_TICKS(100)
            ) == pdTRUE
        ) {

            st = (sdg_state_t)(val & 0xFF);

            err = (sdg_err_t)((val >> 8) & 0xFF);

            since = now_us();

            buzzer_set(false);
        }

        int64_t age_ms =
            (now_us() - since) / 1000;

        switch (st) {

        case ST_READY:

            rgb_set(0, 0, 255);

            buzzer_set(false);

            break;

        case ST_WORKING:

            rgb_set(0, 255, 0);

            buzzer_set(false);

            break;

        case ST_IDLE:

            rgb_set(255, 170, 0);

            buzzer_set(false);

            break;

        case ST_BREAK:

            rgb_set(255, 0, 0);

            buzzer_set(
                age_ms < SDG_BREAK_BEEP_MS &&
                (age_ms % 1000) < 250
            );

            break;

        case ST_ERROR:

            if ((age_ms % 600) < 300)
                rgb_set(255, 0, 0);
            else
                rgb_set(0, 0, 0);

            buzzer_set(
                age_ms < SDG_ERROR_BEEP_MS &&
                (age_ms % 1000) < 100
            );

            (void)err;

            break;

        default:
            break;
        }
    }
}

/* ============================================================
 * DISPLAY TASK
 * ============================================================ */

static void fmt_time(
    char *out,
    size_t n,
    uint32_t s
)
{
    if (s >= 3600) {

        snprintf(
            out,
            n,
            "%u:%02u:%02u",
            (unsigned)(s / 3600),
            (unsigned)((s % 3600) / 60),
            (unsigned)(s % 60)
        );

    } else {

        snprintf(
            out,
            n,
            "%02u:%02u",
            (unsigned)(s / 60),
            (unsigned)(s % 60)
        );
    }
}

static uint32_t remain(
    uint32_t limit,
    uint32_t cur
)
{
    return limit > cur ? limit - cur : 0;
}

static int pct(
    uint32_t cur,
    uint32_t limit
)
{
    return limit ?
        (int)((uint64_t)cur * 100 / limit) :
        0;
}

static void render(const sdg_status_t *s)
{
    char big[16];
    char t[16];
    char line[40];

    switch (s->state) {

    case ST_READY:

        ssd1306_text_center(0, "READY", 2);

        fmt_time(big, sizeof big, g_cfg.work_s);

        ssd1306_text_center(3, big, 2);

        ssd1306_text_center(5, "WORK TIME", 1);

        ssd1306_text_center(7, "MOVE OR PRESS BUTTON", 1);

        break;

    case ST_WORKING:

        ssd1306_text_center(0, "WORKING", 2);

        fmt_time(big, sizeof big, s->worked_s);

        ssd1306_text_center(3, big, 2);

        fmt_time(
            t,
            sizeof t,
            remain(g_cfg.work_s, s->worked_s)
        );

        snprintf(line, sizeof line, "BREAK IN %s", t);

        ssd1306_text_center(5, line, 1);

        ssd1306_text_center(
            6,
            s->manual ? "MODE: MANUAL" : "MODE: AUTO",
            1
        );

        ssd1306_bar(
            0,
            57,
            128,
            7,
            pct(s->worked_s, g_cfg.work_s)
        );

        break;

    case ST_IDLE:

        ssd1306_text_center(0, "IDLE", 2);

        fmt_time(big, sizeof big, s->worked_s);

        ssd1306_text_center(3, big, 2);

        ssd1306_text_center(5, "PAUSED - NO MOTION", 1);

        fmt_time(
            t,
            sizeof t,
            remain(g_cfg.abandon_s, s->idle_s)
        );

        snprintf(line, sizeof line, "AUTO END IN %s", t);

        ssd1306_text_center(6, line, 1);

        ssd1306_bar(
            0,
            57,
            128,
            7,
            pct(s->worked_s, g_cfg.work_s)
        );

        break;

    case ST_BREAK:

        ssd1306_text_center(0, "BREAK TIME", 2);

        fmt_time(
            big,
            sizeof big,
            remain(g_cfg.break_s, s->break_s)
        );

        ssd1306_text_center(3, big, 2);

        ssd1306_text_center(5, "STAND UP & STRETCH", 1);

        ssd1306_text_center(6, "PRESS BTN TO SKIP", 1);

        ssd1306_bar(
            0,
            57,
            128,
            7,
            pct(s->break_s, g_cfg.break_s)
        );

        break;

    case ST_ERROR:

    default:

        ssd1306_text_center(0, "ERROR", 2);

        ssd1306_text_center(
            4,
            s->err == ERR_PIR_STUCK ?
                "PIR STUCK HIGH" :
                "OLED FAULT",
            1
        );

        ssd1306_text_center(6, "PRESS BTN TO CLEAR", 1);

        break;
    }
}

static void display_task(void *arg)
{
    int fail = 0;

    bool fault_sent = false;

    ESP_LOGI(TAG, "DisplayTask started");

    while (1) {

        sdg_status_t s;

        xSemaphoreTake(g_status_mtx, portMAX_DELAY);

        s = g_status;

        xSemaphoreGive(g_status_mtx);

        ssd1306_clear();

        render(&s);

        if (ssd1306_flush() == ESP_OK) {

            fail = 0;

        } else if (++fail >= 5 && !fault_sent) {

            ESP_LOGE(TAG, "OLED communication failure");

            post_event(EVT_FAULT, ERR_OLED);

            fault_sent = true;
        }

        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

/* ============================================================
 * APP MAIN
 * ============================================================ */

void app_main(void)
{
    /* ---------------- NVS INIT ---------------- */

    esp_err_t err = nvs_flash_init();

    if (
        err == ESP_ERR_NVS_NO_FREE_PAGES ||
        err == ESP_ERR_NVS_NEW_VERSION_FOUND
    ) {

        ESP_ERROR_CHECK(nvs_flash_erase());

        err = nvs_flash_init();
    }

    ESP_ERROR_CHECK(err);

    config_load();

    /* ---------------- CREATE RTOS OBJECTS ---------------- */

    g_status_mtx = xSemaphoreCreateMutex();

    g_btn_sem = xSemaphoreCreateBinary();

    q_events = xQueueCreate(
        16,
        sizeof(sdg_event_t)
    );

    g_ev = xEventGroupCreate();

    configASSERT(
        g_status_mtx &&
        g_btn_sem &&
        q_events &&
        g_ev
    );

    memset(&g_status, 0, sizeof g_status);

    g_status.state = ST_READY;

    /* ---------------- HARDWARE INIT ---------------- */

    rgb_init();

    gpio_setup();

    g_oled_ok = (
        ssd1306_init(
            PIN_OLED_SDA,
            PIN_OLED_SCL,
            OLED_I2C_ADDR,
            OLED_I2C_FREQ_HZ
        ) == ESP_OK
    );

    if (!g_oled_ok) {

        ESP_LOGE(
            TAG,
            "OLED not responding -> ERROR state"
        );
    }

    /* ---------------- CREATE TIMERS ---------------- */

    t_tick = xTimerCreate(
        "tick",
        pdMS_TO_TICKS(1000),
        pdTRUE,
        NULL,
        tick_cb
    );

    t_idle = xTimerCreate(
        "idle",
        pdMS_TO_TICKS(g_cfg.idle_timeout_s * 1000),
        pdFALSE,
        NULL,
        idle_cb
    );

    configASSERT(t_tick && t_idle);

    /* ---------------- CREATE TASKS ---------------- */

    xTaskCreate(
        alert_task,
        "AlertTask",
        2048,
        NULL,
        4,
        &h_alert
    );

    xTaskCreate(
        reminder_task,
        "ReminderTask",
        2048,
        NULL,
        4,
        &h_reminder
    );

    xTaskCreate(
        sensor_task,
        "SensorTask",
        2048,
        NULL,
        5,
        NULL
    );

    if (g_oled_ok) {

        xTaskCreate(
            display_task,
            "DisplayTask",
            4096,
            NULL,
            3,
            NULL
        );
    }

    xTaskCreate(
        session_task,
        "SessionTask",
        3072,
        NULL,
        5,
        NULL
    );

    /* ---------------- START TIMERS ---------------- */

    xTimerStart(t_tick, 0);

    ESP_LOGI(TAG, "==================================");

    ESP_LOGI(TAG, "SMART DESK GUARDIAN STARTED");

    ESP_LOGI(TAG, "ESP32-C3 + FreeRTOS");

    ESP_LOGI(TAG, "PIR warm-up: %d seconds",
             SDG_PIR_WARMUP_S);

    ESP_LOGI(TAG, "Auto start: %s",
             g_cfg.auto_start ? "ENABLED" : "DISABLED");

    ESP_LOGI(TAG, "==================================");
}
