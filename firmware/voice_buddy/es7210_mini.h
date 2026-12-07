// Minimal ES7210 (4-ch ADC) init for the Waveshare ESP32-S3-Touch-AMOLED-1.75, slave mode, 16-bit TDM.
// Register sequence ported 1:1 from Espressif esp_codec_dev device/es7210/es7210.c (open -> set_fs -> enable),
// which is what the board's maintained BSP (firmware/brookesia .../esp32_s3_touch_amoled_1_75.c) calls with
// mic_selected = MIC1|MIC2|MIC3 (MIC3 = ES8311 analog playback reference). 3+ mics => TDM mode (reg 0x12 = 0x02).
#pragma once
#include <Wire.h>
namespace es7210 {
static const uint8_t ADDR = 0x40;   // 7-bit (HARDWARE_REFERENCE.md)
static bool wr(uint8_t r, uint8_t v) { Wire.beginTransmission(ADDR); Wire.write(r); Wire.write(v); return Wire.endTransmission() == 0; }
static int rd(uint8_t r) { Wire.beginTransmission(ADDR); Wire.write(r); if (Wire.endTransmission(false)) return -1;
  if (Wire.requestFrom((int)ADDR, 1) != 1) return -1; return Wire.read(); }
static bool upd(uint8_t r, uint8_t mask, uint8_t v) { int o = rd(r); if (o < 0) return false; return wr(r, (o & ~mask) | (v & mask)); }
// gain enum per es7210: 0..10 = 0..30 dB in 3 dB steps, 11=33, 12=34.5, 13=36, 14=37.5
static uint8_t gainCode(float db) { db += 0.5f; if (db < 33) return db < 3 ? 0 : (uint8_t)(db / 3); if (db < 34.5f) return 10; if (db < 36) return 12; if (db < 37) return 13; return 14; }
static const uint8_t MIC1 = 1, MIC2 = 2, MIC3 = 4, MIC4 = 8;
static bool micSelect(uint8_t sel, uint8_t g) {
  bool ok = true;
  for (int i = 0; i < 4; i++) ok &= upd(0x43 + i, 0x10, 0x00);
  ok &= wr(0x4B, 0xff); ok &= wr(0x4C, 0xff);
  if (sel & MIC1) { ok &= upd(0x01, 0x0b, 0); ok &= wr(0x4B, 0x00); ok &= upd(0x43, 0x10, 0x10); ok &= upd(0x43, 0x0f, g); }
  if (sel & MIC2) { ok &= upd(0x01, 0x0b, 0); ok &= wr(0x4B, 0x00); ok &= upd(0x44, 0x10, 0x10); ok &= upd(0x44, 0x0f, g); }
  if (sel & MIC3) { ok &= upd(0x01, 0x15, 0); ok &= wr(0x4C, 0x00); ok &= upd(0x45, 0x10, 0x10); ok &= upd(0x45, 0x0f, g); }
  if (sel & MIC4) { ok &= upd(0x01, 0x15, 0); ok &= wr(0x4C, 0x00); ok &= upd(0x46, 0x10, 0x10); ok &= upd(0x46, 0x0f, g); }
  int n = !!(sel & MIC1) + !!(sel & MIC2) + !!(sel & MIC3) + !!(sel & MIC4);
  ok &= wr(0x12, n >= 3 ? 0x02 : 0x00);   // TDM when >= 3 mics
  return ok;
}
static bool setGain(uint8_t physMask, float db) {
  uint8_t g = gainCode(db); bool ok = true;
  for (int i = 0; i < 4; i++) if (physMask & (1 << i)) ok &= upd(0x43 + i, 0x0f, g);
  return ok;
}
// sel: physical mics. Returns false on any I2C failure.
static bool begin(uint8_t sel, float micDb, float refDb) {
  bool ok = true;
  // ---- open ----
  ok &= wr(0x00, 0xff); ok &= wr(0x00, 0x41); ok &= wr(0x01, 0x3f);
  ok &= wr(0x09, 0x30); ok &= wr(0x0A, 0x30);
  ok &= wr(0x23, 0x2a); ok &= wr(0x22, 0x0a); ok &= wr(0x20, 0x0a); ok &= wr(0x21, 0x2a);
  ok &= upd(0x08, 0x01, 0x00);                     // slave
  ok &= wr(0x40, 0x43); ok &= wr(0x41, 0x70); ok &= wr(0x42, 0x70);   // analog on, mic bias 2.87 V
  ok &= wr(0x07, 0x20); ok &= wr(0x02, 0xc1);
  ok &= micSelect(sel, gainCode(30.f));
  int off = rd(0x01); if (off < 0) return false;
  // ---- set_fs: 16-bit (4 ch with mask => not halved), I2S normal format; slave => no clock coeffs ----
  int r11 = rd(0x11); if (r11 < 0) return false;
  r11 = (r11 & 0x1f) | 0x60; ok &= wr(0x11, r11);
  r11 = rd(0x11); ok &= wr(0x11, r11 & 0xfc);
  // ---- enable (es7210_start) ----
  ok &= wr(0x01, (uint8_t)off); ok &= wr(0x06, 0x00); ok &= wr(0x40, 0x43);
  ok &= wr(0x47, 0x08); ok &= wr(0x48, 0x08); ok &= wr(0x49, 0x08); ok &= wr(0x4A, 0x08);
  ok &= micSelect(sel, gainCode(30.f));
  ok &= wr(0x40, 0x43); ok &= wr(0x00, 0x71); ok &= wr(0x00, 0x41);
  // ---- gains (BSP uses 24 dB on MIC1|MIC2|MIC3) ----
  ok &= setGain(MIC1 | MIC2, micDb); ok &= setGain(MIC3, refDb);
  return ok;
}
}  // namespace es7210
