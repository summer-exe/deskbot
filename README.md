# Deskbot 👾

> **Work in progress.** The body CAD is not final yet, so the files here will keep changing. NFC belly-bump firmware is in `firmware/voice_buddy`; the printed belly pocket is still pending.

A tiny voice-controlled desk robot built on an ESP32-S3 round AMOLED display, with fluid animated eyes, Grok Voice conversation, and servo motion. From the "building a tiny office for my Bots" series.

![face animation](docs/face_animation.gif)

## Follow the build

- Instagram: [@summerr.exe](https://www.instagram.com/summerr.exe/)
- TikTok: [@summer_exe](https://www.tiktok.com/@summer_exe)
- YouTube: [@summerrexe](https://www.youtube.com/@summerrexe)

## Episodes

**Ep 1: building a tiny office for my Bots 👾**
- [Instagram](https://www.instagram.com/p/DeLLYoLvdRG/)
- [TikTok](https://www.tiktok.com/@summer_exe/video/7693736739608825096)
- [YouTube](https://www.youtube.com/shorts/VFrT47wFsHA)

**Ep 2: giving my bots a voice 🗣️**
- [Instagram](https://www.instagram.com/p/DgoSkuoODFN/)
- [TikTok](https://www.tiktok.com/@summer_exe/video/7716382574347685138)
- [YouTube](https://www.youtube.com/shorts/icjl83v12TI)

## What's inside

| Folder | Contents |
| --- | --- |
| `firmware/face_loop` | Standalone eye animation demo (no network, no keys) |
| `firmware/voice_buddy` | Full firmware: animated face + Grok Voice + servo control + NFC belly-bump |
| `firmware/servo_snippet` | PCA9685 servo helper and voice tool definition |
| `firmware/ble_rssi_test` | Bluetooth signal-strength test between two boards |
| `hardware/fritzing` | Wiring diagram (`.fzz`) and custom Fritzing parts |
| [`cad`](cad/) | WIP printable STLs and assembly STEP (vendor models excluded, see [cad/README.md](cad/README.md)) |

## Hardware (BOM)

Approximate prices in USD, per robot, from AliExpress and Waveshare in Dec 2026 (converted at about ₩1,400 per US$). Pack-only items are shown per unit. Prices and listings change, so treat links as examples.

| Part | Qty | Approx. price | Link |
| --- | --- | --- | --- |
| Waveshare ESP32-S3-Touch-AMOLED-1.75 (standard, no GPS) | 1 | ~$29.99 | [Waveshare](https://www.waveshare.com/esp32-s3-touch-amoled-1.75.htm?sku=31261) |
| MG90S metal-gear micro servo (180°) | 2 | ~$1.50 | [AliExpress](https://www.aliexpress.com/item/1005008626768357.html) |
| PCA9685 16-ch PWM servo driver | 1 | ~$2.70 | [AliExpress](https://www.aliexpress.com/item/1005006211903220.html) |
| 3.7 V 3000 mAh protected LiPo, JST MX1.25 2-pin (Heltec PL103665) | 1 | ~$5.00 | [AliExpress](https://www.aliexpress.com/item/1005008721775874.html) |
| Fixed 5 V 3 A boost module (servo power) ¹ | 1 | ~$0.70 | [AliExpress](https://www.aliexpress.com/item/1005008585685142.html) |
| Power switch: any SPST rated ≥5 A DC ² | 1 | ~$0.65 | [What we used](https://www.aliexpress.com/item/1005009970943173.html) |
| 1000 µF, ≥10 V electrolytic cap across servo V+ | 1 | pennies | any |
| JST MX1.25 2-pin pigtail, 15 cm | 1 | ~$0.20 | [AliExpress](https://www.aliexpress.com/item/1005007277110532.html) |
| *NFC (WIP, optional):* PN532 NFC module V3 | 1 | ~$4.40 | [AliExpress](https://www.aliexpress.com/item/1005009007315353.html) |
| *NFC (WIP, optional):* NTAG213 sticker | 1 | ~$0.06 (50-pack ~$2.90) | [AliExpress](https://www.aliexpress.com/item/1005012491878841.html) |
| PLA filament | ~150–220 g max | ~$3–4.50 | estimate, solid-volume upper bound |
| Screws / heat-set inserts | TBD | TBD | final once the body CAD is locked |

**Core total: about US$42 per robot**, plus ~$3–4.50 of filament and ~$4.50 if you add NFC.

¹ The boost board's chip is unknown. Check it holds **≥4.6 V** on the 5 V rail with both servos stalled before trusting it; if it sags, use a stronger boost. Never power servos from the board's 3.3 V rail.
² Cheap switches often print an AC rating or an inflated banner number; AC ratings don't carry over to DC.

![wiring](docs/wiring.png)

## Build and flash

Tested with arduino-cli 1.5.1 and the esp32 core 3.3.10.

1. Install the libraries from Waveshare's [ESP32-S3-Touch-AMOLED-1.75 examples](https://www.waveshare.com/wiki/ESP32-S3-Touch-AMOLED-1.75) (`examples/arduino/libraries`).
2. For `voice_buddy`, copy `secrets.example.h` to `secrets.h` and fill in your Wi-Fi and [xAI API key](https://console.x.ai). `secrets.h` is git-ignored. Never commit it.
3. Compile and upload:

```bash
arduino-cli compile --upload -p <port> \
  --fqbn "esp32:esp32:esp32s3:FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,PSRAM=opi,CDCOnBoot=cdc" \
  --libraries <path-to-waveshare>/examples/arduino/libraries firmware/voice_buddy
```

`face_loop` needs no keys, so start there if you just want the eyes.

The voice firmware draws the face rotated **90° clockwise** so the USB-C port sits at the **bottom**. Tilt still follows the board: lean the robot and the eyes shift the same way they would with the port at the bottom. Set `DISPLAY_ROT_CW90` to `0` in `firmware/voice_buddy/voice_buddy.ino` to restore the original orientation.

Edit `firmware/voice_buddy/persona.txt` / `persona.h` to give your robot its own personality. Wake name, voice, and mDNS hostname live at the top of `firmware/voice_buddy/voice.h` (`BOT_WAKE_NAME`, `BOT_WAKE_NAME_KO`, `BOT_KEYTERMS`, `XAI_VOICE`, `OTA_HOSTNAME`). The robot replies only when the transcript mentions that wake name.

### Wi-Fi OTA updates

After the first USB flash, `voice_buddy` serves a small HTTP updater on port **8080** (mDNS name `deskbot.local` by default):

- `GET /info` — JSON with hostname, voice, IP, and free heap
- `POST /update` — multipart firmware upload; the board reboots on success

Find the device, then push a new app image (the `.bin` produced by the compile above, not a merged flash image):

```bash
curl http://<device-ip>:8080/info
curl -F "firmware=@<app>.bin" http://<device-ip>:8080/update
```

You can also use `http://deskbot.local:8080` when mDNS works on your network. During an update the voice WebSocket is closed so the upload is not competing with the realtime session. Keep USB flashing as a fallback if an OTA image fails to boot.

### NFC belly-bump

Optional PN532 V3 reader plus an NTAG213 sticker on each robot. When two bots bump bellies, the reader on one bot sees the other bot's sticker and plays a short face + arm reaction. If no PN532 is found at boot, NFC stays off and the rest of the firmware runs as usual.

**Wiring.** The PN532 shares the servo I2C bus with the PCA9685: **SDA GPIO 18**, **SCL GPIO 16**, **3.3 V VCC**, and **GND**. Do not use 5 V. On the PN532 V3, set the mode switches to I2C: **SEL0 = 1**, **SEL1 = 0**. The PCA9685 stays at `0x40`; the PN532 is `0x24`.

**Stickers.** Write `MINA`, `HARU`, or `TONY` onto an NTAG213 sticker with any phone NFC app (plain text or an NDEF Text record both work; matching is case-insensitive). A blank sticker also works: the bot treats it as an unknown bump. Set this robot's own tag name with `BOT_NFC_ID` in `firmware/voice_buddy/voice_buddy.ino` (default `"mina"`). A bot ignores a tag that carries its own name.

**Placement.** Stick each NTAG213 slightly offset from that robot's own PN532 coil so the reader is less likely to keep seeing its own sticker. Bump the two bellies together so the other robot's sticker passes over the coil.

Reactions last about 2.6 s: Mina gets a joy face and a dual-arm wave, Haru a joy face with wave + raise, Tony a joy face with salute + raise, and a blank or unknown tag a brief startled look then joy with both arms raised. Serial keys `n` / `i` / `h` / `y` simulate unknown / Mina / Haru / Tony bumps without NFC hardware.

## Credits

Some Fritzing parts come from the community: PCA9685 (adafruit), LiPo (John De Cristofaro), PN532 (LizaVerhaert and WesleySmits). Credit stays in each part file.

## License

[Apache 2.0](LICENSE) for the code, Fritzing files and CAD. You can use, modify and share it; please keep the [NOTICE](NOTICE) credit. Third-party Fritzing parts keep their own licenses.

Making a video using or about this project? A credit to [@summerr.exe](https://www.instagram.com/summerr.exe/) / [@summer_exe](https://www.tiktok.com/@summer_exe) would be really appreciated 💜
