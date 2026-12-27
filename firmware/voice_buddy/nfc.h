#pragma once
// PN532 V3 NFC reader (I2C, 7-bit 0x24) for belly-to-belly bumps between deskbots.
// Shares the servo I2C bus Wire1 (SDA GPIO18 / SCL GPIO16, 100 kHz) with the PCA9685 (0x40); every Wire1 transaction
// is wrapped in servo::busLock()/busUnlock(). servo::begin() must run first (it starts Wire1 and creates the mutex).
// Self-contained PN532 host protocol (NXP UM0701-02): normal information frames, ACK, GetFirmwareVersion, SAMConfiguration,
// RFConfiguration, InListPassiveTarget, InDataExchange. No external NFC library.
// Each robot carries an NTAG213 sticker written with its name ("mina" / "haru" / "tony", raw ASCII or an NDEF text record).
// Anti-collision: the RF field is only on for one short poll, then off for a randomized 160..299 ms gap, so two readers
// facing each other take turns instead of jamming each other. A bot ignores a tag carrying its own name.
// If no PN532 answers at boot, NFC stays disabled (no task), like the servo driver when no PCA9685 is found.
#include <Arduino.h>
#include "servo.h"
#include "ota.h"      // ota::inProgress
#include "voice.h"    // voice::otaBusy

#ifndef BOT_NFC_ID
#define BOT_NFC_ID "mina"
#endif

namespace nfc {
enum Peer : uint8_t { PEER_NONE = 0, PEER_UNKNOWN, PEER_MINA, PEER_HARU, PEER_TONY };
static const char *peerName(Peer p) {
  switch (p) { case PEER_MINA: return "mina"; case PEER_HARU: return "haru"; case PEER_TONY: return "tony";
               case PEER_UNKNOWN: return "unknown"; default: return "none"; }
}
static const uint8_t ADDR = 0x24;
static bool present = false, running = false;
static volatile uint32_t polls = 0, tagsSeen = 0, bumps = 0, ioErr = 0;
static portMUX_TYPE evMux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint8_t evPeer = PEER_NONE;
static uint32_t lastBump = 0; static bool hadBump = false;
static const uint32_t COOLDOWN_MS = 3000;

static Peer selfPeer() {
  const char *s = BOT_NFC_ID;
  if (!strcasecmp(s, "mina")) return PEER_MINA;
  if (!strcasecmp(s, "haru")) return PEER_HARU;
  if (!strcasecmp(s, "tony")) return PEER_TONY;
  return PEER_NONE;
}

// ---- low-level I2C (each call = one locked transaction) ----
static bool i2cWrite(const uint8_t *d, size_t n) {
  if (!servo::busLock(pdMS_TO_TICKS(300))) { ioErr++; return false; }
  TwoWire &w = servo::wire();
  w.beginTransmission(ADDR); w.write(d, n);
  bool ok = w.endTransmission() == 0;
  servo::busUnlock();
  if (!ok) ioErr++;
  return ok;
}
static int i2cRead(uint8_t *d, size_t n) {   // returns bytes read
  if (!servo::busLock(pdMS_TO_TICKS(300))) { ioErr++; return -1; }
  TwoWire &w = servo::wire();
  int got = w.requestFrom((int)ADDR, (int)n);
  int i = 0; while (i < got && i < (int)n && w.available()) d[i++] = (uint8_t)w.read();
  while (w.available()) w.read();
  servo::busUnlock();
  return i;
}
static bool ready() { uint8_t s = 0; return i2cRead(&s, 1) == 1 && (s & 0x01); }
static bool waitReady(uint32_t timeoutMs) {
  uint32_t t0 = millis();
  for (;;) { if (ready()) return true; if (millis() - t0 >= timeoutMs) return false; delay(2); }
}
static bool probe() {
  if (!servo::busLock(pdMS_TO_TICKS(300))) return false;
  TwoWire &w = servo::wire();
  w.beginTransmission(ADDR); bool ok = w.endTransmission() == 0;
  servo::busUnlock();
  return ok;
}

// ---- frames ----
static const uint8_t ACK[6] = { 0x00, 0x00, 0xFF, 0x00, 0xFF, 0x00 };

// Reads one frame (after the leading RDY byte) into f. Returns frame length, 0 on failure.
static int readFrame(uint8_t *f, size_t cap) {
  uint8_t raw[72];
  size_t n = cap + 1; if (n > sizeof(raw)) n = sizeof(raw);
  int got = i2cRead(raw, n);
  if (got < 7) return 0;
  int len = got - 1;
  memcpy(f, raw + 1, len);
  return len;
}
static bool isAck(const uint8_t *f, int n) { return n >= 6 && memcmp(f, ACK, 6) == 0; }

// Sends a command (cmd[0] = command code) and checks the ACK. Does not read the response.
static bool sendCmd(const uint8_t *cmd, size_t n) {
  uint8_t fr[40];
  if (n + 8 > sizeof(fr)) return false;
  uint8_t len = (uint8_t)(n + 1), sum = 0xD4;
  fr[0] = 0x00; fr[1] = 0x00; fr[2] = 0xFF; fr[3] = len; fr[4] = (uint8_t)(0x100 - len); fr[5] = 0xD4;
  for (size_t i = 0; i < n; i++) { fr[6 + i] = cmd[i]; sum += cmd[i]; }
  fr[6 + n] = (uint8_t)(0x100 - sum); fr[7 + n] = 0x00;
  for (int attempt = 0; attempt < 2; attempt++) {
    if (!i2cWrite(fr, n + 8)) { delay(5); continue; }
    if (!waitReady(150)) { delay(5); continue; }
    uint8_t f[72]; int fl = readFrame(f, 8);
    if (isAck(f, fl)) return true;
    delay(5);
  }
  return false;
}
// Reads the response frame; checks framing, TFI D5 and response code cmd+1. Returns payload length after the
// response code (copied to out), or -1.
static int readResp(uint8_t cmd, uint8_t *out, size_t cap, uint32_t timeoutMs, size_t frameCap = 40) {
  if (!waitReady(timeoutMs)) return -1;
  uint8_t f[72]; int fl = readFrame(f, frameCap);
  if (fl < 8 || f[0] != 0x00 || f[1] != 0x00 || f[2] != 0xFF) return -1;
  uint8_t len = f[3];
  if ((uint8_t)(len + f[4]) != 0 || len < 2 || (int)len + 6 > fl) return -1;
  if (f[5] != 0xD5 || f[6] != (uint8_t)(cmd + 1)) return -1;
  uint8_t sum = 0; for (int i = 0; i < len; i++) sum += f[5 + i];
  if ((uint8_t)(sum + f[5 + len]) != 0) return -1;
  int plen = len - 2;
  if (plen > (int)cap) plen = (int)cap;
  memcpy(out, f + 7, plen);
  return plen;
}
static int transact(const uint8_t *cmd, size_t n, uint8_t *out, size_t cap, uint32_t timeoutMs, size_t frameCap = 40) {
  if (!sendCmd(cmd, n)) return -1;
  return readResp(cmd[0], out, cap, timeoutMs, frameCap);
}
static void abortCmd() { i2cWrite(ACK, 6); delay(2); }   // host ACK frame aborts the command in progress

static bool rfField(bool on) {
  uint8_t c[3] = { 0x32, 0x01, (uint8_t)(on ? 0x01 : 0x00) };   // CfgItem 1: bit0 RF on/off, bit1 AutoRFCA (off)
  uint8_t r[4];
  return transact(c, 3, r, sizeof(r), 150) >= 0;
}

// Case-insensitive search of the 16 user bytes for a bot name (matches raw ASCII and NDEF text records).
static bool containsCI(const uint8_t *d, size_t n, const char *needle) {
  size_t m = strlen(needle);
  for (size_t i = 0; i + m <= n; i++) {
    size_t j = 0; while (j < m && tolower(d[i + j]) == tolower((unsigned char)needle[j])) j++;
    if (j == m) return true;
  }
  return false;
}
static Peer classify(const uint8_t *d, size_t n) {
  if (containsCI(d, n, "mina")) return PEER_MINA;
  if (containsCI(d, n, "haru")) return PEER_HARU;
  if (containsCI(d, n, "tony")) return PEER_TONY;
  return PEER_UNKNOWN;
}

static void post(Peer p) {
  portENTER_CRITICAL(&evMux); evPeer = (uint8_t)p; portEXIT_CRITICAL(&evMux);
}
// Called by loop(): true once per bump, with the peer that was read.
static bool pollEvent(Peer &out) {
  uint8_t p;
  portENTER_CRITICAL(&evMux); p = evPeer; evPeer = PEER_NONE; portEXIT_CRITICAL(&evMux);
  out = (Peer)p; return p != PEER_NONE;
}
// Serial/debug testing without NFC hardware: inject a bump event (cooldown bypassed).
static void simulate(Peer p) { if (p != PEER_NONE) { bumps++; post(p); } }
static bool enabled() { return present; }

static void handleTag(const uint8_t *data, bool readOk, const uint8_t *uid, uint8_t uidLen) {
  tagsSeen++;
  Peer p = readOk ? classify(data, 16) : PEER_UNKNOWN;
  char u[24] = ""; size_t k = 0;
  for (uint8_t i = 0; i < uidLen && i < 7; i++) k += snprintf(u + k, sizeof(u) - k, "%02X", uid[i]);
  if (p != PEER_UNKNOWN && p == selfPeer()) {
    static uint32_t lastOwnLog = 0;
    if (!lastOwnLog || millis() - lastOwnLog > 10000) { Serial.printf("nfc: ignored own tag (uid %s)\n", u); lastOwnLog = millis() | 1; }
    return;
  }
  uint32_t now = millis();
  if (hadBump && now - lastBump < COOLDOWN_MS) return;
  hadBump = true; lastBump = now; bumps++;
  char txt[17] = "";
  if (readOk) for (int i = 0; i < 16; i++) txt[i] = (data[i] >= 32 && data[i] < 127) ? (char)data[i] : '.';
  Serial.printf("nfc: tag uid %s %s \"%s\" -> %s\n", u, readOk ? "data" : "unreadable", txt, peerName(p));
  post(p);
}

// One duty-cycled poll: RF on -> InListPassiveTarget -> (read pages 4..7) -> RF off.
static void pollOnce() {
  polls++;
  rfField(true);
  uint8_t c[3] = { 0x4A, 0x01, 0x00 };           // 1 target, 106 kbps ISO14443A
  if (!sendCmd(c, 3)) { rfField(false); return; }
  uint8_t r[32];
  int n = readResp(0x4A, r, sizeof(r), 250);
  if (n < 0) { abortCmd(); rfField(false); return; }   // response: NbTg Tg ATQA(2) SAK NFCIDLen NFCID[]
  if (n >= 6 && r[0] >= 1) {
    uint8_t uidLen = r[5]; if (uidLen > 7 || 6 + uidLen > n) uidLen = 0;
    uint8_t uid[7]; memcpy(uid, r + 6, uidLen);
    uint8_t rd[4] = { 0x40, 0x01, 0x30, 0x04 };  // InDataExchange: READ 16 bytes from page 4 (pages 4..7)
    uint8_t d[24];
    int m = transact(rd, 4, d, sizeof(d), 250);
    bool ok = m >= 17 && d[0] == 0x00;           // status byte + 16 data bytes
    handleTag(d + 1, ok, uid, uidLen);
  }
  rfField(false);
}

static void task(void *) {
  for (;;) {
    if (ota::inProgress || voice::otaBusy) { delay(200); continue; }
    pollOnce();
    delay(160 + (esp_random() % 140));
  }
}

static void begin() {
  if (!servo::busReady()) { Serial.println("nfc: Wire1 not started - NFC disabled"); return; }
  bool ack = probe();
  uint8_t gv = 0x02, v[8];
  int n = -1;
  for (int i = 0; i < 3 && n < 4; i++) { n = transact(&gv, 1, v, sizeof(v), 200); if (n < 4) delay(50); }
  if (n < 4 || v[0] != 0x32) {
    Serial.printf("nfc: no PN532 at 0x24 on SDA18/SCL16 - NFC disabled (probe %s, fw reply %d)\n", ack ? "ack" : "nack", n);
    return;
  }
  present = true;
  Serial.printf("nfc: PN532 found at 0x24, IC 0x%02X firmware %u.%u support 0x%02X; this bot's tag id \"%s\"\n", v[0], v[1], v[2], v[3], BOT_NFC_ID);
  uint8_t sam[4] = { 0x14, 0x01, 0x14, 0x00 }, r[4];
  bool samOk = transact(sam, 4, r, sizeof(r), 300) >= 0;
  uint8_t mr[5] = { 0x32, 0x05, 0xFF, 0x01, 0x01 };   // MaxRetries: MxRtyPassiveActivation = 1 retry (default 0xFF = forever)
  bool mrOk = transact(mr, 5, r, sizeof(r), 200) >= 0;
  bool offOk = rfField(false);
  Serial.printf("nfc: SAMConfiguration %s, MaxRetries %s, RF off %s\n", samOk ? "ok" : "FAILED", mrOk ? "ok" : "FAILED", offOk ? "ok" : "FAILED");
  if (!samOk) { Serial.println("nfc: SAMConfiguration failed - NFC disabled"); present = false; return; }
  xTaskCreatePinnedToCore(task, "nfc", 8192, nullptr, 1, nullptr, 1);   // core 1, prio 1: never on the audio path
  running = true;
  Serial.println("nfc: belly-bump polling started (RF duty-cycled, 160..299 ms random gaps)");
}
}  // namespace nfc
