# AI Maker S3 Web Mic

Same hardware and wiring as [aimaker-s3](../aimaker-s3/README.md). The
INMP441 is the normal microphone ("Hi ESP" wake word, TTP223 touch, BOOT
button). While the phone holds the talk button on the web page served by the
board, the phone's microphone replaces the INMP441; releasing it switches back.
Without a working INMP441 the board still works through the phone.

1. Connect the board to Wi-Fi as usual.
2. The board advertises itself over mDNS as `aimaker.local`, reads its IP
   address aloud (a beep marks each dot) and shows both on the OLED.
   Long-press BOOT to hear the IP again.
3. On a phone in the same Wi-Fi, open `https://aimaker.local` (or
   `https://<ip>` if the phone cannot resolve `.local`), accept the certificate
   warning (the board uses a self-signed certificate), and allow the microphone.
4. Hold the "Giữ để nói" button, speak, release.

## Build

```bash
python scripts/build.py aimaker-s3-webmic --name aimaker-s3-webmic --language vi-VN
```
