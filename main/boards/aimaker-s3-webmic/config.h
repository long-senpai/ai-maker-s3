#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

// Product release, independent of the xiaozhi base version (PROJECT_VER),
// which stays unchanged because the OTA server compares against it.
#if CONFIG_AIMAKER_ROBOT
#define PRODUCT_NAME    "AI Maker Robot"
#define PRODUCT_VERSION "1.2.1"
#else
#define PRODUCT_NAME    "AI Maker S3"
#define PRODUCT_VERSION "1.4.4-music"
#endif

// AI Maker Shop combo: ESP32-S3 N16R8 + INMP441 + MAX98357A + OLED 1.3" + TTP223.
// NOTE: the vendor wiring sheet uses classic-ESP32 pins (GPIO22/25-27/32/33) that do
// not exist or are reserved for flash/PSRAM on ESP32-S3 N16R8. Use the pins below.

#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

// INMP441 (L/R tied to GND -> left channel)
#define AUDIO_I2S_MIC_GPIO_WS   GPIO_NUM_4
#define AUDIO_I2S_MIC_GPIO_SCK  GPIO_NUM_5
#define AUDIO_I2S_MIC_GPIO_DIN  GPIO_NUM_6

// MAX98357A
#define AUDIO_I2S_SPK_GPIO_DOUT GPIO_NUM_7
#define AUDIO_I2S_SPK_GPIO_BCLK GPIO_NUM_15
#define AUDIO_I2S_SPK_GPIO_LRCK GPIO_NUM_16

#define BUILTIN_LED_GPIO        GPIO_NUM_48
#define BOOT_BUTTON_GPIO        GPIO_NUM_0
// TTP223 outputs HIGH while touched (default jumper setting)
#if CONFIG_AIMAKER_ROBOT
#define TOUCH_BUTTON_GPIO       GPIO_NUM_17
#else
#define TOUCH_BUTTON_GPIO       GPIO_NUM_47
#endif

#if CONFIG_AIMAKER_ROBOT
// Robot car (KST copper-wire layout, see tutorial/robot): Mini L298N driver,
// OUT1-2 left wheel, OUT3-4 right wheel.
#define ROBOT_LEFT_IN1   GPIO_NUM_11
#define ROBOT_LEFT_IN2   GPIO_NUM_12
#define ROBOT_RIGHT_IN1  GPIO_NUM_13
#define ROBOT_RIGHT_IN2  GPIO_NUM_14
// TOF050C (VL6180X) edge sensor on its own I2C bus, looking down at the front
#define ROBOT_TOF_SDA    GPIO_NUM_1
#define ROBOT_TOF_SCL    GPIO_NUM_2
// Decorative LEDs (through 220 ohm to GND)
#define ROBOT_LED1       GPIO_NUM_38
#define ROBOT_LED2       GPIO_NUM_18
#endif

// Man mau TFT 1.8" ST7735 128x160 (SPI), nam ngang 160x128.
#if !CONFIG_AIMAKER_ROBOT
// Kit: dung khi khong co OLED hoac chon trong cai dat
#define TFT_MOSI_PIN    GPIO_NUM_11   // SDA tren man
#define TFT_CLK_PIN     GPIO_NUM_12   // SCL tren man
#define TFT_DC_PIN      GPIO_NUM_10
#define TFT_CS_PIN      GPIO_NUM_9
#define TFT_RST_PIN     GPIO_NUM_13
#define TFT_BL_PIN      GPIO_NUM_14
#else
// Robot: 11-14 la motor. SDA/SCL cua man dung lai chan OLED (41/42, doi duoc tren trang Cai dat),
// 4 chan con lai mac dinh nhu duoi (cung doi duoc). Chi dung khi chon man mau.
#define ROBOT_TFT_DC     GPIO_NUM_40
#define ROBOT_TFT_CS     GPIO_NUM_39
#define ROBOT_TFT_RST    GPIO_NUM_21
#define ROBOT_TFT_BL     GPIO_NUM_47
#endif
#define TFT_WIDTH       160
#define TFT_HEIGHT      128
#define TFT_MIRROR_X    false
#define TFT_MIRROR_Y    true
#define TFT_SWAP_XY     true
// Man 1.44" ST7735S 128x128 (green tab): cung chan, BGR. Huong mac dinh 2, do lech theo huong
// (do tren man that, xem TftFace::EnableRotation)
#define TFT144_SIZE     128
#if CONFIG_AIMAKER_ROBOT
#define TFT144_ROT      1   // robot: mat nam ngang (do tren man that 27/11)
#else
#define TFT144_ROT      2
#endif
#define TFT144_GAPS     {{2, 3}, {3, 2}, {2, 1}, {1, 2}}
// 1.3" IPS ST7789 240x240 (7 chan GND VCC SCL SDA RES DC BLK, khong co CS): cung chan voi man 1.8"
#define TFT240_SIZE     240
#define TFT240_INVERT   true
#define TFT240_ROT      1   // mat nam ngang dung chieu (do tren man that 30/11, board 5)
// lech theo huong (kTab trong tft_face.h): lat truc 320 (MY) thi +80 o dia chi hang (y, hoac x khi swap)
#define TFT240_GAPS     {{0, 80}, {80, 0}, {0, 0}, {0, 0}}

// OLED 1.3" I2C
// Bé Bot lessons: UART to the CYD 2.8" screen (cyd-display)
#define CYD_UART_NUM  UART_NUM_1
#define CYD_TX_PIN    GPIO_NUM_39
#define CYD_RX_PIN    GPIO_NUM_40
#define CYD_BAUD      921600

#define DISPLAY_SDA_PIN GPIO_NUM_41
#define DISPLAY_SCL_PIN GPIO_NUM_42
#define DISPLAY_WIDTH   128

#if CONFIG_OLED_SSD1306_128X32
#define DISPLAY_HEIGHT  32
#elif CONFIG_OLED_SSD1306_128X64
#define DISPLAY_HEIGHT  64
#elif CONFIG_OLED_SH1106_128X64
#define DISPLAY_HEIGHT  64
#define SH1106
#else
#error "OLED display type is not selected"
#endif

#define DISPLAY_MIRROR_X true
#define DISPLAY_MIRROR_Y true

#endif // _BOARD_CONFIG_H_
