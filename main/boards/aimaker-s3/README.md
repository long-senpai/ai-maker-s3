# AI Maker S3 (ESP32-S3 N16R8 breadboard combo)

ESP32-S3 N16R8 + INMP441 + MAX98357A + 1.3" I2C OLED + TTP223 touch sensor.

Do **not** follow the vendor wiring sheet: it uses classic-ESP32 pins that are
missing or reserved for flash/PSRAM on ESP32-S3 N16R8.

| Part | Pin | ESP32-S3 |
|---|---|---|
| INMP441 | WS / SCK / SD | GPIO4 / GPIO5 / GPIO6 |
| INMP441 | L/R | GND |
| INMP441 | VDD / GND | 3V3 / GND |
| MAX98357A | DIN / BCLK / LRC | GPIO7 / GPIO15 / GPIO16 |
| MAX98357A | VIN / GND | 5V / GND (SD left open) |
| OLED 1.3" | SDA / SCL | GPIO41 / GPIO42 |
| OLED 1.3" | VCC / GND | 3V3 / GND |
| TTP223 | I/O | GPIO47 (hold to talk, active high) |
| TTP223 | VCC / GND | 3V3 / GND |

BOOT button (GPIO0): click to toggle chat; click during startup to enter Wi-Fi config.

## Build

```bash
python scripts/build.py aimaker-s3 --name aimaker-s3          # SH1106 OLED (most 1.3" modules)
python scripts/build.py aimaker-s3 --name aimaker-s3-ssd1306  # if the 1.3" module is SSD1306
```
