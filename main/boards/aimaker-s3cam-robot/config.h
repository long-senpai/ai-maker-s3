#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

// AI Maker S3 CAM Robot
// ESP32-S3 N16R8 CAM (OV5640) + TFT 1.8" ST7735 (mat) + OLED 0.91" (chu) + INMP441 + MAX98357A
// + mach dong co 2 kenh + TOF050C + 4 LED + TTP223.

#include <sdkconfig.h>
#include <driver/gpio.h>

// Phien ban san pham (trang nap heybot.store), doc lap voi PROJECT_VER cua xiaozhi
#define PRODUCT_NAME    "AI Maker Robot V2"
#define PRODUCT_VERSION "1.3.0"

#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

// INMP441 (L/R -> GND)
#define AUDIO_I2S_MIC_GPIO_WS   GPIO_NUM_1
#define AUDIO_I2S_MIC_GPIO_SCK  GPIO_NUM_2
#define AUDIO_I2S_MIC_GPIO_DIN  GPIO_NUM_42
// MAX98357A
#define AUDIO_I2S_SPK_GPIO_DOUT GPIO_NUM_39
#define AUDIO_I2S_SPK_GPIO_BCLK GPIO_NUM_40
#define AUDIO_I2S_SPK_GPIO_LRCK GPIO_NUM_41

// TTP223 (han jumper A: binh thuong muc cao) thay nut BOOT: cham de noi chuyen
#define BOOT_BUTTON_GPIO        GPIO_NUM_0

// Camera tren mach
#define CAMERA_PIN_D0 GPIO_NUM_11
#define CAMERA_PIN_D1 GPIO_NUM_9
#define CAMERA_PIN_D2 GPIO_NUM_8
#define CAMERA_PIN_D3 GPIO_NUM_10
#define CAMERA_PIN_D4 GPIO_NUM_12
#define CAMERA_PIN_D5 GPIO_NUM_18
#define CAMERA_PIN_D6 GPIO_NUM_17
#define CAMERA_PIN_D7 GPIO_NUM_16
#define CAMERA_PIN_XCLK GPIO_NUM_15
#define CAMERA_PIN_PCLK GPIO_NUM_13
#define CAMERA_PIN_VSYNC GPIO_NUM_6
#define CAMERA_PIN_HREF GPIO_NUM_7
#define CAMERA_PIN_SIOC GPIO_NUM_5
#define CAMERA_PIN_SIOD GPIO_NUM_4
#define CAMERA_PIN_PWDN GPIO_NUM_NC
#define CAMERA_PIN_RESET GPIO_NUM_NC
#define XCLK_FREQ_HZ 20000000

// 1 = cach dau cu: CS man -> 45, RES -> 21, BLK -> 38 (chua co OLED/TOF/LED).
//     An toan ca khi da dau lai (cac chan do chi bo trong).
// 0 = cach dau moi: CS -> GND, RES + BLK -> 3V3; 21/38 cho I2C, 45 cho LED.
#define ROBOT_LEGACY_LCD_WIRING 0

// TFT 1.8" ST7735 128x160 (SPI)
#define DISPLAY_MOSI_PIN      GPIO_NUM_20
#define DISPLAY_CLK_PIN       GPIO_NUM_19
#define DISPLAY_DC_PIN        GPIO_NUM_47
#if ROBOT_LEGACY_LCD_WIRING
#define DISPLAY_RST_PIN       GPIO_NUM_21
#define DISPLAY_CS_PIN        GPIO_NUM_45
#define DISPLAY_BACKLIGHT_PIN GPIO_NUM_38
#else
// CS phai co GPIO: noi thang GND thi man khong dong bo lai duoc va dung o man trang
#define DISPLAY_RST_PIN       GPIO_NUM_NC
#define DISPLAY_CS_PIN        GPIO_NUM_45
#define DISPLAY_BACKLIGHT_PIN GPIO_NUM_NC
#endif
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false
// 1 = man 1.54" IPS ST7789 240x240 (8 chan, co CS), cung chan voi man 1.8"; thong so lay tu ban kit tft240
#if CONFIG_AIMAKER_ROBOT_TFT240
#define ROBOT_TFT240 1
#else
#define ROBOT_TFT240 0
#endif
#if ROBOT_TFT240
#define DISPLAY_SPI_MODE      0       // co chan CS: mode 0 (man khong CS moi can mode 3)
#define DISPLAY_INVERT_COLOR  true    // IPS: dao mau moi dung
#define DISPLAY_PCLK_HZ       (20 * 1000 * 1000)
#else
#define DISPLAY_SPI_MODE      0
#define DISPLAY_INVERT_COLOR  false
#define DISPLAY_PCLK_HZ       (40 * 1000 * 1000)
#endif
// 1 = ban thu man 1.44" ST7735 128x128 (cung chan), thong so giong ban kit tft144
#ifndef ROBOT_TFT144
#if CONFIG_AIMAKER_ROBOT_TFT144
#define ROBOT_TFT144 1
#else
#define ROBOT_TFT144 0
#endif
#endif
#ifndef ROBOT_TFT144_PROBE
#define ROBOT_TFT144_PROBE 0
#endif
#if ROBOT_TFT240
#define DISPLAY_RGB_ORDER     LCD_RGB_ELEMENT_ORDER_RGB
// ST7789 co RAM 240x320: xoay huong nao thi lech 80 px theo huong do (do tren man that, ban kit)
#define DISPLAY_ROT           1
#define DISPLAY_GAP_TABLE     {{0, 80}, {80, 0}, {0, 0}, {0, 0}}
#define DISPLAY_OFFSET_X      80
#define DISPLAY_OFFSET_Y      0
#elif ROBOT_TFT144
#define DISPLAY_RGB_ORDER     LCD_RGB_ELEMENT_ORDER_BGR
// Huong mac dinh (bang xoay ST7735, xem ApplyLcdRot) va do lech tung huong (do tren man green tab)
#define DISPLAY_ROT           2
#define DISPLAY_GAP_TABLE     {{2, 3}, {3, 2}, {2, 1}, {1, 2}}
#define DISPLAY_OFFSET_X      2
#define DISPLAY_OFFSET_Y      1
#else
#define DISPLAY_ROT           -1
#define DISPLAY_GAP_TABLE     {{0, 0}, {0, 0}, {0, 0}, {0, 0}}
#define DISPLAY_RGB_ORDER     LCD_RGB_ELEMENT_ORDER_RGB
#define DISPLAY_OFFSET_X      0
#define DISPLAY_OFFSET_Y      0
#endif
// 1 = man ngang 160x128, 0 = man doc 128x160
#define DISPLAY_LANDSCAPE 1
#if ROBOT_TFT240
#define DISPLAY_WIDTH   240
#define DISPLAY_HEIGHT  240
#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y false
#define DISPLAY_SWAP_XY false
#elif ROBOT_TFT144
#define DISPLAY_WIDTH   128
#define DISPLAY_HEIGHT  128
#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y true
#define DISPLAY_SWAP_XY true
#elif DISPLAY_LANDSCAPE
#define DISPLAY_WIDTH   160
#define DISPLAY_HEIGHT  128
#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y true
#define DISPLAY_SWAP_XY true
#else
#define DISPLAY_WIDTH   128
#define DISPLAY_HEIGHT  160
#define DISPLAY_MIRROR_X true
#define DISPLAY_MIRROR_Y true
#define DISPLAY_SWAP_XY false
#endif

// I2C rieng cho OLED 0.91" (0x3C) + TOF050C (0x29). Khong dung chung bus camera (OV5640 = 0x3C).
// Khong dat I2C len GPIO45: dien tro keo len lam sai dien ap flash luc khoi dong.
#if ROBOT_LEGACY_LCD_WIRING
#define ROBOT_I2C_SDA         GPIO_NUM_NC
#define ROBOT_I2C_SCL         GPIO_NUM_NC
#else
#define ROBOT_I2C_SDA         GPIO_NUM_38
#define ROBOT_I2C_SCL         GPIO_NUM_21
#endif

// Mach dong co (L298N / MX1508), PWM tren chan IN
#define MOTOR_LEFT_IN1_GPIO   GPIO_NUM_14
#define MOTOR_LEFT_IN2_GPIO   GPIO_NUM_3
#define MOTOR_RIGHT_IN3_GPIO  GPIO_NUM_46
#define MOTOR_RIGHT_IN4_GPIO  GPIO_NUM_48

// 4 LED thuong (moi LED 1 dien tro 330R), sang/nhay theo trang thai
// GPIO45 da dung cho CS man -> LED noi thang 3V3 qua dien tro (sang lien tuc)
#define ROBOT_LED_GPIO        GPIO_NUM_NC

// Cam bien TOF: 0 = tat, 1 = dung khi co vat can phia truoc, 2 = dung o mep ban
#define TOF_GUARD_MODE        1
#define TOF_OBSTACLE_MM       100
#define TOF_EDGE_MM           60

#endif  // _BOARD_CONFIG_H_
