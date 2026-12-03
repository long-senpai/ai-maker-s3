# AI Maker S3

Firmware trợ lý AI nói tiếng Việt cho ESP32-S3, phát triển từ [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) (giấy phép MIT). Tài liệu gốc: [README_en.md](README_en.md).

| Sản phẩm | Board | Build |
|---|---|---|
| Kit AI S3 (loa để bàn) | `aimaker-s3-webmic` | `aimaker-s3-webmic`, `-tft18`, `-tft144`, `-tft240`, `-ssd1306` |
| Robot V1 | `aimaker-s3-webmic` | `aimaker-robot`, `-tft18`, `-tft144`, `-tft240`, `-ssd1306` |
| Robot V2 (có camera) | `aimaker-s3cam-robot` | `aimaker-s3cam-robot`, `-tft144`, `-tft240`, `-oled13` |

Sơ đồ chân nằm trong `main/boards/<board>/config.h`.

## Build

Cần Docker và openssl:

```bash
scripts/aimaker_build.sh aimaker-s3-webmic aimaker-s3-webmic
scripts/aimaker_build.sh aimaker-s3-webmic aimaker-robot --wake-word hiesp
scripts/aimaker_build.sh aimaker-s3cam-robot aimaker-s3cam-robot-tft240 --wake-word hiesp
```

Nạp `build/merged-binary.bin` vào địa chỉ `0x0`.

## Khóa riêng

Repo không chứa khóa nào. Chứng chỉ HTTPS cho trang web của board được tự sinh ở lần build đầu. Muốn dùng nhạc Zing MP3 hoặc radio, chép `main/boards/common/aimaker_secrets_local.h.example` thành `aimaker_secrets_local.h` rồi điền khóa và địa chỉ máy chủ của bạn. File này đã nằm trong `.gitignore`.
