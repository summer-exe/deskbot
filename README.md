# Deskbot 👾

> **Work in progress.** The body CAD and the NFC "belly boop" feature are not final yet, so the code and files here will keep changing.

A tiny voice-controlled desk robot built on an ESP32-S3 round AMOLED display, with fluid animated eyes, Grok Voice conversation, and servo motion. From the "building a tiny office for my Bots" series.

![face animation](docs/face_animation.gif)

## Follow the build

- Instagram: [@summerr.exe](https://www.instagram.com/summerr.exe/)
- TikTok: [@summer_exe](https://www.tiktok.com/@summer_exe)
- YouTube: [@summerrexe](https://www.youtube.com/@summerrexe)

Episodes:
- [Let's build a deskbot together (TikTok)](https://www.tiktok.com/@summer_exe/video/7716382574347685138)
- [Let's build a deskbot together (YouTube)](https://www.youtube.com/shorts/icjl83v12TI)

## What's inside

| Folder | Contents |
| --- | --- |
| `firmware/face_loop` | Standalone eye animation demo (no network, no keys) |
| `firmware/voice_buddy` | Full firmware: animated face + Grok Voice + servo control |
| `firmware/servo_snippet` | PCA9685 servo helper and voice tool definition |
| `firmware/ble_rssi_test` | Bluetooth signal-strength test between two boards |
| `hardware/fritzing` | Wiring diagram (`.fzz`) and custom Fritzing parts |
| `cad` | Body files (coming soon) |

## Hardware

- Waveshare ESP32-S3-Touch-AMOLED-1.75
- PCA9685 16-channel servo driver + 2× MG90S servos
- 1S LiPo + fixed 5 V boost converter (servo power only, never from the board's 3.3 V)
- PN532 NFC reader + NTAG stickers (planned)
- [cad/](cad/): WIP: printable STLs and a STEP; vendor models excluded, see [cad/README.md](cad/README.md).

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

Edit `firmware/voice_buddy/persona.txt` / `persona.h` to give your robot its own personality.

## Credits

Some Fritzing parts come from the community: PCA9685 (adafruit), LiPo (John De Cristofaro), PN532 (LizaVerhaert and WesleySmits). Credit stays in each part file.

## License

[Apache 2.0](LICENSE) for the code, Fritzing files and CAD. You can use, modify and share it; please keep the [NOTICE](NOTICE) credit. Third-party Fritzing parts keep their own licenses.

Making a video using or about this project? A credit to [@summerr.exe](https://www.instagram.com/summerr.exe/) / [@summer_exe](https://www.tiktok.com/@summer_exe) would be really appreciated 💜
