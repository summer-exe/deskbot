#pragma once
// PCA9685 servo control (channels 0/1) on its OWN I2C bus: Wire1 (I2C port 1), SDA GPIO18 / SCL GPIO16 (expansion header
// pins 7/8), 100 kHz. The board's internal bus (Wire, SDA 15 / SCL 14: codecs, PMIC, touch, IMU, expander) is not touched here.
// On this bus the PCA may sit at its default 0x40 (no ES7210 here), so 0x40..0x7F are accepted. Identification reads registers
// this driver never writes (SUBADR1 0x02 = 0xE2, ALLCALLADR 0x05 = 0xE0), so it also works after an ESP-only reset when the PCA
// kept its configured MODE1/PRE_SCALE. 0x70 (all-call) is only a presence hint.
// Conservative limits for unconfirmed servos (likely MG90S): 1500 us center, 1200..1800 us (about +/-30 deg), never endpoints.
// Nothing is driven at boot; the chip is configured on the first command; outputs are released (full OFF) after each move.
// Wire1 is shared with the PN532 NFC reader (0x24): use busLock()/busUnlock() around every Wire1 transaction.
#include <Wire.h>

namespace servo {
#define SERVO_SDA 18
#define SERVO_SCL 16
static TwoWire &bus = Wire1;
// Shared-bus mutex: the PN532 NFC reader (nfc.h) sits on the same Wire1 bus (0x24). Every Wire1 transaction in this
// driver and in nfc.h is wrapped in busLock()/busUnlock() so multi-byte transactions never interleave.
static SemaphoreHandle_t busMtx = nullptr;
static bool busLock(TickType_t t = pdMS_TO_TICKS(250)) { return !busMtx || xSemaphoreTake(busMtx, t) == pdTRUE; }
static void busUnlock() { if (busMtx) xSemaphoreGive(busMtx); }
static TwoWire &wire() { return bus; }
static const uint16_t US_CENTER = 1500, US_MIN = 1200, US_MAX = 1800;
static const float US_PER_DEG = 10.0f;            // ~MG90S; +/-30 deg = +/-300 us
static const int MAX_DEG = 30;
static uint8_t addr = 0;                          // 0 = no usable PCA9685
static bool allCallSeen = false, inited = false;
static volatile uint32_t i2cErr = 0, moves = 0;
static volatile bool busy = false;
// Cute belly-bump motions (all within the same 1200..1800 us / +/-30 deg limits):
//   A_RAISE  smooth raise to +30 deg, hold ~1.2 s, smooth return to center
//   A_WAVE   raise to +30 deg, 2 quick waves (+30 <-> +8 deg), return to center
//   A_SALUTE crisp raise to +30 deg, hold ~1.0 s, return to center
enum Act : uint8_t { A_WIGGLE, A_CENTER, A_ANGLE, A_RAISE, A_WAVE, A_SALUTE };
static const char *actName(Act a) {
  switch (a) { case A_WIGGLE: return "wiggle"; case A_CENTER: return "center"; case A_ANGLE: return "angle";
               case A_RAISE: return "raise"; case A_WAVE: return "wave"; case A_SALUTE: return "salute"; }
  return "?";
}
struct Cmd { uint8_t ch; Act act; int8_t deg; };
static QueueHandle_t q = nullptr;
static char lastResult[96] = "";

static bool wr(uint8_t a, uint8_t r, const uint8_t *d, size_t n) {
  if (!busLock()) { i2cErr++; return false; }
  bus.beginTransmission(a); bus.write(r); for (size_t i = 0; i < n; i++) bus.write(d[i]);
  uint8_t e = bus.endTransmission(); busUnlock(); if (e) i2cErr++; return e == 0;
}
static int rd(uint8_t a, uint8_t r) {
  if (!busLock()) { i2cErr++; return -1; }
  bus.beginTransmission(a); bus.write(r);
  if (bus.endTransmission(false)) { busUnlock(); i2cErr++; return -1; }
  if (bus.requestFrom((int)a, 1) != 1) { busUnlock(); i2cErr++; return -1; }
  int v = bus.read(); busUnlock(); return v;
}
static bool looksLikePca(uint8_t a) { return rd(a, 0x02) == 0xE2 && rd(a, 0x05) == 0xE0; }   // SUBADR1, ALLCALLADR (never written)
static void scanBus(TwoWire &w, const char *name, uint8_t *found, int &nf) {   // address-only probes
  char list[200] = ""; size_t n = 0; nf = 0;
  bool lk = (&w == &bus) ? busLock(pdMS_TO_TICKS(1000)) : true;   // internal Wire is not shared with NFC
  for (uint8_t a = 1; a < 127; a++) { w.beginTransmission(a); if (w.endTransmission() == 0) { found[nf++] = a; n += snprintf(list + n, sizeof(list) - n, " 0x%02X", a); } }
  if (lk && &w == &bus) busUnlock();
  Serial.printf("i2c: scan %s found %d:%s\n", name, nf, nf ? list : " none");
}

// Boot: scan both buses and identify. Address-only probes and register READS only; nothing is written to any device here.
static bool busOk = false;
static bool busReady() { return busOk; }
static void scan() {
  uint8_t found[128]; int nf = 0;
  if (!busMtx) busMtx = xSemaphoreCreateMutex();
  scanBus(Wire, "internal SDA15/SCL14", found, nf);                 // read-only, for the log
  busOk = bus.begin(SERVO_SDA, SERVO_SCL, 100000);
  if (!busOk) { Serial.println("servo: Wire1 begin on SDA18/SCL16 failed - servo control disabled"); return; }
  bus.setTimeOut(20);
  scanBus(bus, "servo SDA18/SCL16 @100kHz", found, nf);
  for (int i = 0; i < nf; i++) if (found[i] == 0x70) allCallSeen = true;
  for (int i = 0; i < nf && !addr; i++) {
    uint8_t a = found[i]; if (a < 0x40 || a > 0x7F || a == 0x70) continue;
    if (looksLikePca(a)) addr = a;
  }
  if (addr) Serial.printf("servo: PCA9685 at 0x%02X on SDA18/SCL16 (SUBADR1/ALLCALLADR ok, MODE1 0x%02X, prescale %d), all-call 0x70 %s; ch 0/1, 50 Hz, %u..%u us\n",
                          addr, rd(addr, 0x00), rd(addr, 0xFE), allCallSeen ? "seen" : "absent", US_MIN, US_MAX);
  else Serial.printf("servo: no PCA9685 on SDA18/SCL16 (%s) - servo control disabled\n", allCallSeen ? "0x70 answers but no register signature" : "no 0x70 all-call");
}

static bool init() {
  if (inited) return true;
  uint8_t sleep = 0x31;                         // AI | SLEEP | ALLCALL
  uint8_t pre = 121;                            // 25 MHz / (4096 * 50 Hz) - 1 = 121.07
  uint8_t wake = 0x21;                          // AI | ALLCALL, oscillator on
  uint8_t mode2 = 0x04;                         // totem-pole outputs
  uint8_t off[4] = { 0, 0, 0, 0x10 };           // ch0/ch1 full OFF before wake (no pulse)
  bool ok = wr(addr, 0x00, &sleep, 1) && wr(addr, 0xFE, &pre, 1) && wr(addr, 0x01, &mode2, 1) &&
            wr(addr, 0x06, off, 4) && wr(addr, 0x0A, off, 4) && wr(addr, 0x00, &wake, 1);
  delay(2);                                     // oscillator start (>500 us)
  int p = rd(addr, 0xFE);
  Serial.printf("servo: PCA9685 init %s (prescale %d, i2c errors %lu)\n", ok && p == 121 ? "ok" : "FAILED", p, (unsigned long)i2cErr);
  inited = ok && p == 121; return inited;
}
static bool pulse(uint8_t ch, uint16_t us) {    // us = 0 -> release (full OFF)
  uint8_t d[4];
  if (!us) { d[0] = 0; d[1] = 0; d[2] = 0; d[3] = 0x10; }
  else {
    if (us < US_MIN) us = US_MIN; if (us > US_MAX) us = US_MAX;
    uint16_t t = (uint16_t)(((uint32_t)us * 4096UL + 9994UL) / 19988UL);   // period = 4096 * 122 / 25 MHz = 19.988 ms (50.03 Hz)
    d[0] = 0; d[1] = 0; d[2] = t & 0xFF; d[3] = (t >> 8) & 0x0F;
  }
  return wr(addr, (uint8_t)(0x06 + 4 * ch), d, 4);
}
static uint16_t usFor(int deg) { if (deg > MAX_DEG) deg = MAX_DEG; if (deg < -MAX_DEG) deg = -MAX_DEG; return (uint16_t)(US_CENTER + deg * US_PER_DEG); }

// Per-channel motion player. Both channels are stepped from the same 20 ms tick, so a command for ch0 and one for
// ch1 queued back-to-back run at the same time (both arms move together) instead of one after the other.
struct Step { int16_t deg; uint16_t ms; bool ramp; };   // ramp: glide from the previous angle over ms; else jump and hold ms
static const Step K_WIGGLE[] = { {0, 350, false}, {25, 450, false}, {-25, 550, false}, {0, 400, false} };
static const Step K_CENTER[] = { {0, 600, false} };
static const Step K_RAISE[]  = { {30, 450, true}, {30, 1200, false}, {0, 450, true} };
static const Step K_WAVE[]   = { {30, 400, true}, {8, 160, true}, {30, 160, true}, {8, 160, true}, {30, 160, true}, {30, 250, false}, {0, 400, true} };
static const Step K_SALUTE[] = { {30, 160, true}, {30, 1000, false}, {0, 300, true} };
struct Chan {
  bool active = false, ok = true, custom = false;
  const Step *seq = nullptr; uint8_t n = 0, i = 0;
  Step one = {0, 600, false};           // A_ANGLE single step
  Act act = A_WIGGLE;
  int16_t from = 0, cur = 0;
  uint32_t stepT0 = 0, t0 = 0, e0 = 0, lastUpd = 0;
};
static Chan cs[2];
static QueueHandle_t qc[2] = { nullptr, nullptr };

static void startCmd(uint8_t ch, const Cmd &c) {
  Chan &m = cs[ch];
  m.act = c.act; m.custom = false; m.i = 0; m.from = 0; m.cur = 0;
  switch (c.act) {
    case A_WIGGLE: m.seq = K_WIGGLE; m.n = 4; break;
    case A_CENTER: m.seq = K_CENTER; m.n = 1; break;
    case A_RAISE:  m.seq = K_RAISE;  m.n = 3; break;
    case A_WAVE:   m.seq = K_WAVE;   m.n = 7; break;
    case A_SALUTE: m.seq = K_SALUTE; m.n = 3; break;
    default:       m.one = { (int16_t)c.deg, 600, false }; m.seq = &m.one; m.n = 1; m.custom = true; break;
  }
  m.t0 = m.stepT0 = m.lastUpd = millis(); m.e0 = i2cErr;
  m.ok = init();
  if (m.ok && !m.seq[0].ramp) { m.ok = pulse(ch, usFor(m.seq[0].deg)); m.cur = m.seq[0].deg; Serial.printf("servo: ch%u -> %u us\n", ch, usFor(m.seq[0].deg)); }
  m.active = true; busy = true;
}
static void finishCmd(uint8_t ch) {
  Chan &m = cs[ch];
  pulse(ch, 0);                                  // release: no holding current / buzz
  moves++;
  const char *an = actName(m.act);
  snprintf(lastResult, sizeof(lastResult), "ch%u %s %s", ch, an, m.ok ? "ok" : "failed");
  Serial.printf("servo: ch%u %s %s in %lu ms, released (i2c errors this move %lu, total %lu)\n", ch, an, m.ok ? "done" : "FAILED",
                (unsigned long)(millis() - m.t0), (unsigned long)(i2cErr - m.e0), (unsigned long)i2cErr);
  m.active = false;
  busy = cs[0].active || cs[1].active;
}
static void stepChan(uint8_t ch, uint32_t now) {
  Chan &m = cs[ch];
  if (!m.active) return;
  if (!m.ok) { finishCmd(ch); return; }
  const Step &st = m.seq[m.i];
  if (st.ramp) {
    if (now - m.lastUpd >= 20 || now - m.stepT0 >= st.ms) {
      m.lastUpd = now;
      float u = st.ms ? (float)(now - m.stepT0) / st.ms : 1.f; if (u > 1.f) u = 1.f;
      u = u * u * (3.f - 2.f * u);                // smoothstep ease in/out
      int16_t d = (int16_t)lroundf(m.from + (st.deg - m.from) * u);
      if (d != m.cur || u >= 1.f) { m.cur = d; if (!pulse(ch, usFor(d))) { m.ok = false; finishCmd(ch); return; } }
    }
  }
  if (now - m.stepT0 >= st.ms) {
    m.from = st.deg; m.i++;
    if (m.i >= m.n) { finishCmd(ch); return; }
    m.stepT0 = now; m.lastUpd = now;
    const Step &nx = m.seq[m.i];
    if (!nx.ramp) { m.cur = nx.deg; if (!pulse(ch, usFor(nx.deg))) { m.ok = false; finishCmd(ch); return; } Serial.printf("servo: ch%u -> %u us\n", ch, usFor(nx.deg)); }
  }
}
static void task(void *) {
  for (;;) {
    for (uint8_t ch = 0; ch < 2; ch++) {
      Cmd c;
      if (!cs[ch].active && qc[ch] && xQueueReceive(qc[ch], &c, 0) == pdTRUE) startCmd(ch, c);
    }
    uint32_t now = millis();
    stepChan(0, now); stepChan(1, now);
    vTaskDelay(pdMS_TO_TICKS(cs[0].active || cs[1].active ? 10 : 15));
  }
}
// Validates and queues a move. Returns nullptr on success, or an error string.
static const char *request(int ch, Act act, int deg = 0) {
  if (!addr) return busOk ? "no PCA9685 found on the servo I2C bus (SDA18/SCL16)" : "servo I2C bus failed to start";
  if (ch != 0 && ch != 1) return "only channels 0 and 1 are wired";
  Cmd c = { (uint8_t)ch, act, (int8_t)(deg > MAX_DEG ? MAX_DEG : deg < -MAX_DEG ? -MAX_DEG : deg) };
  if (!qc[ch] || xQueueSend(qc[ch], &c, 0) != pdTRUE) return "servo queue busy";
  return nullptr;
}
static void begin() {
  scan();
  qc[0] = xQueueCreate(4, sizeof(Cmd)); qc[1] = xQueueCreate(4, sizeof(Cmd));   // one queue per channel: ch0 + ch1 run together
  xTaskCreatePinnedToCore(task, "servo", 4096, nullptr, 1, nullptr, 1);   // core 1, prio 1: never on the audio path
}
}  // namespace servo
