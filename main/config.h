#pragma once
/* =====================  SMART DESK GUARDIAN - CẤU HÌNH  ===================== */

/* ---- Chân GPIO (khớp bảng nối chân) ---- */
#define PIN_OLED_SDA   4
#define PIN_OLED_SCL   5
#define PIN_PIR        6
#define PIN_BUTTON     9      /* nối GPIO9 - nút - GND, dùng pull-up nội */
#define PIN_LED_DATA   8      /* WS2812 DIN. Dùng LED onboard của DevKitM-1 thì đổi thành 8 */
#define PIN_BUZZER     10

#define OLED_I2C_ADDR      0x3C
#define OLED_I2C_FREQ_HZ   400000

/* WS2812: độ sáng tối đa (%) - WS2812 rất chói, 15-30 là đủ dùng trong nhà */
#define LED_BRIGHTNESS_PCT 20
/* Buzzer active: 1 = mức cao thì kêu */
#define BUZZER_ACTIVE_LEVEL 1

/* ---- Chế độ DEMO: rút ngắn thời gian để test nhanh ---- */
#define SDG_DEMO_MODE      1

/* Nếu = 1: ghi đè NVS bằng giá trị mặc định bên dưới ở lần boot tới.
 * Quy trình đổi cấu hình: sửa số -> đặt =1 -> flash -> đặt lại =0 -> flash. */
#define SDG_FORCE_DEFAULT_CONFIG 1

#if SDG_DEMO_MODE
  #define DEF_WORK_S        30      /* thời gian làm việc trước khi nghỉ   */
  #define DEF_BREAK_S       10      /* thời gian nghỉ                      */
  #define DEF_IDLE_S        10      /* không có chuyển động -> IDLE        */
  #define DEF_ABANDON_S     30      /* IDLE quá lâu -> kết thúc phiên      */
  #define SDG_PIR_WARMUP_S  5
  #define SDG_STOP_LOCKOUT_S 5
  #define SDG_PIR_STUCK_S   300
#else
  #define DEF_WORK_S        (45 * 60)
  #define DEF_BREAK_S       (5 * 60)
  #define DEF_IDLE_S        (5 * 60)
  #define DEF_ABANDON_S     (10 * 60)
  #define SDG_PIR_WARMUP_S  60      /* HC-SR501 cần ~30-60 s để ổn định    */
  #define SDG_STOP_LOCKOUT_S 60
  #define SDG_PIR_STUCK_S   (2 * 3600)
#endif
#define DEF_AUTO_START      1         /* 1 = PIR tự bắt đầu phiên          */

/* ---- Thông số khác ---- */
#define SDG_PIR_POLL_MS        100
#define SDG_BTN_DEBOUNCE_MS    50
#define SDG_BREAK_BEEP_MS      10000  /* buzzer kêu trong 10 s đầu của BREAK */
#define SDG_ERROR_BEEP_MS      5000
