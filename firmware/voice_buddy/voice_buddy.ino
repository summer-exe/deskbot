// Deskbot voice firmware (phase 1) for Waveshare ESP32-S3-Touch-AMOLED-1.75.
// Face loop + tilt (convex-lens) + dizzy-on-shake from face_loop, plus a Grok Voice realtime session ("Mina")
// using the on-board ES7210 mics and ES8311 speaker. Face shows conversation states.
#include <Arduino.h>
#include "Arduino_GFX_Library.h"
#include "face.h"
#include <Wire.h>
#include "SensorQMI8658.hpp"
#ifndef ENABLE_NTFY
#define ENABLE_NTFY 0   // optional ntfy.sh work-status feed: set 1 and create ntfy_topic.txt (see README)
#endif
#ifndef TLS_PSRAM
#define TLS_PSRAM 1     // route mbedTLS allocations >= 4 KB (record buffers) to PSRAM; core is built INTERNAL_MEM_ALLOC
#endif
#include "mbedtls/platform.h"
#include "esp_heap_caps.h"
#include "voice.h"
#include "ntfy.h"          // work state + direct ntfy.sh client
#include "ota.h"           // Wi-Fi HTTP OTA + mDNS on port 8080
#ifndef BOT_NFC_ID
#define BOT_NFC_ID "mina"  // this bot's NFC belly-tag name (own tag is ignored)
#endif
#include "nfc.h"           // PN532 belly-bump reader on the shared servo bus Wire1 (SDA18/SCL16)
#include "narrowfont.h"    // Roboto Condensed 18 px, 4-bit alpha, proportional (gen_font.py)
SET_LOOP_TASK_STACK_SIZE(16 * 1024);   // render + overlays + long status printf exceeded the default 8 KB

// ---- display rotation ----
// The face is rendered in a logical frame and rotated 90 deg CLOCKWISE when pushed to the panel, so the
// USB-C port (on the panel's native LEFT side, seen from the front) ends up at the bottom of the face.
// Logical (lx, ly) -> panel (465 - ly, lx). Set to 0 to restore the original orientation.
#define DISPLAY_ROT_CW90 1

// ---- IMU -> screen axis mapping ----
// Panel mapping (face_loop): screen X = -accel Y, screen Y = +accel X.
// With the 90 deg CW rotation the logical axes are: logical X (right) = panel down = +accel X,
// logical Y (down) = panel left = +accel Y. Roll is computed from the same accel vector, so it follows.
#if DISPLAY_ROT_CW90
#define AXIS_SWAP_XY 0
#define AXIS_SIGN_X  (+1)
#define AXIS_SIGN_Y  (+1)
#else
#define AXIS_SWAP_XY 1
#define AXIS_SIGN_X  (-1)
#define AXIS_SIGN_Y  (+1)
#endif
#define SHAKE_DIZZY  1
#define SHAKE_THRESH 8.f
#define IMU_HZ       200
#define QSPI_HZ      40000000
#define TILT_LOG     0      // 1: print the old 10 Hz tilt/IMU debug line

#define LCD_SDIO0 4
#define LCD_SDIO1 5
#define LCD_SDIO2 6
#define LCD_SDIO3 7
#define LCD_SCLK 38
#define LCD_CS 12
#define LCD_RESET 39
#define LCD_WIDTH 466
#define LCD_HEIGHT 466
#define IIC_SDA 15
#define IIC_SCL 14

Arduino_DataBus *bus = new Arduino_ESP32QSPI(LCD_CS, LCD_SCLK, LCD_SDIO0, LCD_SDIO1, LCD_SDIO2, LCD_SDIO3);
Arduino_CO5300 *gfx = new Arduino_CO5300(bus, LCD_RESET, 0, LCD_WIDTH, LCD_HEIGHT, 6, 0, 0, 0);

static uint16_t *buf = nullptr;
#if DISPLAY_ROT_CW90
static uint16_t *rotBuf = nullptr;   // rotated copy of the region being pushed (panel order)
// Push a logical-frame region (x, y, w, h) rotated 90 deg CW onto the panel.
// Callers pass even x, even w and even y; h must be even too (band push adds one row) so the panel
// window stays even-aligned (CO5300).
static void pushRotCW90(int x, int y, const uint16_t *src, int w, int h) {
  const int N = LCD_WIDTH;
  int px0 = N - (y + h), px1 = N - y;          // panel columns [px0, px1); even when y and h are even
  int qw = px1 - px0, qh = w;                  // panel rows [x, x + w)
  for (int r = 0; r < qh; r++) {
    int lx = x + r;                            // panel row -> logical x
    uint16_t *o = rotBuf + r * qw;
    for (int c = 0; c < qw; c++) {
      int ly = N - 1 - (px0 + c);              // panel column -> logical y
      o[c] = src[(ly - y) * w + (lx - x)];
    }
  }
  gfx->draw16bitRGBBitmap(px0, x, rotBuf, qw, qh);
}
#define PUSH_DISPLAY(x, y, b, w, h) pushRotCW90((x), (y), (b), (w), (h))
#else
#define PUSH_DISPLAY(x, y, b, w, h) gfx->draw16bitRGBBitmap((x), (y), (b), (w), (h))
#endif
static face::Anim anim;
static face::Tilt tilt;
static SensorQMI8658 qmi;
static bool imuOk = false;
static int dizzyIdx = -1, pIdle = 0, pJoy = -1, pSkeptical = -1, pUnimpressed = -1, pSleepy = -1, pShifty = -1, pStartled = -1;

static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
struct Shared { float ox, oy, rot, drift; bool moving; float tx, ty, roll, tox, toy, gyro, gw[3], gb[3], acc[3], base[3]; uint32_t imuUs; volatile bool dizzy; };
static Shared sh = {};

static void imuTask(void *) {
  const TickType_t period = pdMS_TO_TICKS(1000 / IMU_HZ);
  TickType_t last = xTaskGetTickCount();
  float gw[3] = {0, 0, 0}, shakeE = 0; uint32_t lastShake = 0, prev = micros();
  for (;;) {
    vTaskDelayUntil(&last, period ? period : 1);
    uint32_t t0 = micros(); float ax, ay, az, gx, gy, gz;
    bool gOk = qmi.getGyroscope(gx, gy, gz);
    bool aOk = qmi.getAccelerometer(ax, ay, az);
    uint32_t t1 = micros();
    if (gOk) { gw[0] = gx; gw[1] = gy; gw[2] = gz; }
    float dt = (t1 - prev) / 1e6f; prev = t1;
    bool dz = false;
    if (aOk) {
      float sx = AXIS_SWAP_XY ? ay : ax, sy = AXIS_SWAP_XY ? ax : ay;
      tilt.update(AXIS_SIGN_X * sx, AXIS_SIGN_Y * sy, az, gw[0], gw[1], gw[2], dt);
#if SHAKE_DIZZY
      float m = sqrtf(ax * ax + ay * ay + az * az) - 1.f;
      shakeE = shakeE * 0.95f + m * m;
      uint32_t ms = millis();
      if (shakeE > SHAKE_THRESH * 2 && tilt.gyro > 250.f && ms - lastShake > 3000) { dz = true; lastShake = ms; shakeE = 0; }
#endif
    }
    portENTER_CRITICAL(&mux);
    sh.ox = tilt.ox; sh.oy = tilt.oy; sh.rot = tilt.r * 0.0174533f; sh.drift = tilt.driftScale; sh.moving = tilt.moving;
    sh.tx = tilt.tx; sh.ty = tilt.ty; sh.roll = tilt.roll; sh.tox = tilt.tox; sh.toy = tilt.toy; sh.gyro = tilt.gyro;
    sh.gw[0] = gw[0]; sh.gw[1] = gw[1]; sh.gw[2] = gw[2]; sh.gb[0] = tilt.gbx; sh.gb[1] = tilt.gby; sh.gb[2] = tilt.gbz;
    if (aOk) { sh.acc[0] = ax; sh.acc[1] = ay; sh.acc[2] = az; }
    sh.base[0] = tilt.bx; sh.base[1] = tilt.by; sh.base[2] = tilt.bz; sh.imuUs = t1 - t0; if (dz) sh.dizzy = true;
    portEXIT_CRITICAL(&mux);
  }
}

static int poseIdx(const char *prefix) { for (int i = 0; i < NPOSES; i++) if (!strncmp(POSES[i].name, prefix, strlen(prefix))) return i; return -1; }

#if TLS_PSRAM
static void *tlsCalloc(size_t n, size_t sz) {
  if (n && sz > SIZE_MAX / n) return nullptr;
  size_t t = n * sz; void *p = nullptr;
  if (t >= 4096) p = heap_caps_calloc(1, t, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = heap_caps_calloc(1, t, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!p) p = heap_caps_calloc(1, t, MALLOC_CAP_8BIT);
  return p;
}
static void tlsFree(void *p) { heap_caps_free(p); }
#endif

void setup() {
#if TLS_PSRAM
  mbedtls_platform_set_calloc_free(tlsCalloc, tlsFree);   // before any TLS session exists
#endif
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);
  Serial.setTxTimeoutMs(0);   // never block a task on USB serial when no host is reading
  if (!gfx->begin(QSPI_HZ)) Serial.println("gfx->begin() failed!");
  gfx->fillScreen(RGB565_BLACK);
  gfx->setBrightness(255);
  buf = (uint16_t *)ps_malloc(LCD_WIDTH * LCD_HEIGHT * 2);
  if (!buf) buf = (uint16_t *)malloc(LCD_WIDTH * LCD_HEIGHT * 2);
  if (!buf) { Serial.println("framebuffer alloc failed"); while (1) delay(1000); }
#if DISPLAY_ROT_CW90
  rotBuf = (uint16_t *)ps_malloc(LCD_WIDTH * LCD_HEIGHT * 2);
  if (!rotBuf) { Serial.println("rotation buffer alloc failed"); while (1) delay(1000); }
  Serial.println("display: rotated 90 deg CW (USB-C at bottom)");
#endif
  face::rng = esp_random();
  dizzyIdx = poseIdx("dizzy"); pJoy = poseIdx("joy"); pSkeptical = poseIdx("skeptical"); pUnimpressed = poseIdx("unimpressed");
  pSleepy = poseIdx("sleepy"); pShifty = poseIdx("shifty"); pStartled = poseIdx("startled"); pIdle = poseIdx("idle");
  anim.skipPose = dizzyIdx;
  Wire.begin(IIC_SDA, IIC_SCL);
  Wire.setClock(400000);
  // audio codecs first: nothing else touches I2C yet (IMU task starts below)
  bool aok = audio::begin();
  if (!qmi.begin(Wire, QMI8658_L_SLAVE_ADDRESS, IIC_SDA, IIC_SCL)) {
    Serial.println("ERROR: QMI8658 not found - running without tilt");
  } else {
    Wire.setClock(400000);
    qmi.configAccelerometer(SensorQMI8658::ACC_RANGE_4G, SensorQMI8658::ACC_ODR_1000Hz, SensorQMI8658::LPF_MODE_0);
    qmi.enableAccelerometer();
    qmi.configGyroscope(SensorQMI8658::GYR_RANGE_512DPS, SensorQMI8658::GYR_ODR_896_8Hz, SensorQMI8658::LPF_MODE_3);
    qmi.enableGyroscope();
    imuOk = true; Serial.println("QMI8658 ok");
    sh.drift = 1.f;
    xTaskCreatePinnedToCore(imuTask, "imu", 4096, nullptr, 3, nullptr, 0);
  }
  servo::begin();     // I2C scans (internal bus read-only) + PCA9685 on its own bus Wire1 SDA18/SCL16; nothing driven at boot; task core 1 prio 1
  nfc::begin();       // PN532 at 0x24 on the same Wire1 bus (shared via servo bus mutex); disabled cleanly if absent; task core 1 prio 1
  if (aok) xTaskCreatePinnedToCore(audio::task, "audio", 8192, nullptr, 6, nullptr, 0);
  else { strlcpy(voice::errMsg, "audio init", sizeof(voice::errMsg)); voice::setState(VS_ERROR); }
  // prio 3 > loop()'s 1: the socket is drained as soon as data arrives (at equal prio, render+push (~30 ms/frame) delayed reads,
  // and with lwIP's fixed 5.7 KB TCP window any late read stalls the sender -> downlink fell to ~8 kB/s < 32 kB/s real time).
  // The task blocks (delay/socket waits) whenever idle, so the face still gets the rest of core 1.
  xTaskCreatePinnedToCore(voice::task, "voice", 12288, nullptr, 3, nullptr, 1);
  summary::begin();   // session transcript webhook: core 1, prio 1 (never on the audio path)
  xTaskCreatePinnedToCore(ota::task, "ota", 8192, nullptr, 1, nullptr, 1);   // Wi-Fi OTA HTTP server: core 1, prio 1
  // work-status feed: core 1, prio 1 (= loop). NOT core 0: its TLS handshake (RSA chain verify, seconds of CPU) at prio 1 on core 0
  // starved IDLE0 next to the audio task and tripped the task watchdog (only IDLE0 is watched). Audio (core 0, prio 6) is untouched.
#if ENABLE_NTFY
  xTaskCreatePinnedToCore(work::task, "ntfy", 8192, nullptr, 1, nullptr, 1);
#endif
  anim.segStart = millis();
  Serial.printf("voice_buddy started, heap %u psram %u\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
}

// Apply conversation state to the face. Tilt/shake are applied on top in every state.
static uint16_t faceColor = face::WHITE85;
static float mouthOpen = 0;
static void applyState(uint32_t t) {
  VState s = voice::state;
  anim.lockPose = -1; anim.gazeLock = false; anim.eyeScale = 1.f; faceColor = face::WHITE85;
  float talk = 0;
  switch (s) {
    case VS_BOOT: case VS_CONNECTING:
      anim.lockPose = pSleepy; anim.gazeLock = true; anim.tgx = 70.f * sinf(t * 0.0025f); anim.tgy = 0; break;   // waking up, scanning
    case VS_LISTENING:
      anim.lockPose = pIdle; anim.gazeLock = true; anim.tgx = 0; anim.tgy = 0; anim.eyeScale = 1.12f; break;  // attentive, looking at you
    case VS_THINKING:
      anim.lockPose = pShifty; anim.gazeLock = true; anim.tgx = 40.f; anim.tgy = -30.f; break;                // eyes up and aside
    case VS_TALKING:
      anim.lockPose = pIdle; anim.gazeLock = true; anim.tgx = 0; anim.tgy = 0;
      talk = audio::level; anim.eyeScale = 1.f + 0.05f * talk; break;
    case VS_DONE:
      anim.lockPose = pJoy; break;
    case VS_ERROR:
      anim.lockPose = pUnimpressed; break;                                     // normal colours; the error text shows in the status band
    default:                                                                                                  // idle: work status or original loop
      if (!voice::wsOpen) {
        work::Snap w = work::snapshot();
        switch (w.st) {
          case work::W_THINKING: anim.lockPose = pShifty; anim.gazeLock = true; anim.tgx = -40.f; anim.tgy = -35.f; break;
          case work::W_TYPING:   anim.lockPose = pIdle; anim.gazeLock = true; anim.tgx = 30.f * sinf(t * 0.004f); anim.tgy = 40.f; anim.eyeScale = 0.95f; break;
          case work::W_WAIT:     anim.lockPose = pSleepy; break;
          case work::W_DONE:     if (t - w.at < 2500) anim.lockPose = pJoy; break;    // brief joy, then idle; text clears at 10 s
          default: break;
        }
      }
      break;
  }
  mouthOpen += (talk - mouthOpen) * (talk > mouthOpen ? 0.7f : 0.3f);
  if (s != VS_TALKING) mouthOpen *= 0.8f;
}

// ---- NFC belly-bump reaction: ~2.6 s face overlay on top of whatever applyState() chose, then back to normal ----
static const uint32_t BUMP_MS = 2600, BUMP_STARTLE_MS = 350;
static bool bumpActive = false; static uint32_t bumpAt = 0; static nfc::Peer bumpPeer = nfc::PEER_NONE;
static void bellyBump(nfc::Peer p) {
  bumpActive = true; bumpAt = millis(); bumpPeer = p;
  const char *e0 = nullptr, *e1 = nullptr;
  switch (p) {
    case nfc::PEER_MINA:   // joy + cheerful wave with both arms
      e0 = servo::request(0, servo::A_WAVE); e1 = servo::request(1, servo::A_WAVE);
      Serial.println("nfc: belly bump -> mina"); break;
    case nfc::PEER_HARU:   // joy + playful wave (ch0) and raise (ch1)
      e0 = servo::request(0, servo::A_WAVE); e1 = servo::request(1, servo::A_RAISE);
      Serial.println("nfc: belly bump -> haru"); break;
    case nfc::PEER_TONY:   // joy + crisp salute (ch0) and raise (ch1)
      e0 = servo::request(0, servo::A_SALUTE); e1 = servo::request(1, servo::A_RAISE);
      Serial.println("nfc: belly bump -> tony"); break;
    default:               // unknown / blank sticker: startled blink, then joy + both arms raise
      e0 = servo::request(0, servo::A_RAISE); e1 = servo::request(1, servo::A_RAISE);
      Serial.println("nfc: belly bump -> unknown"); break;
  }
  if (e0 || e1) Serial.printf("nfc: arms ch0 %s, ch1 %s (face reaction still plays)\n", e0 ? e0 : "queued", e1 ? e1 : "queued");
}
static void applyBumpOverlay(uint32_t t) {
  if (!bumpActive) return;
  uint32_t el = t - bumpAt;
  if (el >= BUMP_MS) { bumpActive = false; return; }
  if (bumpPeer == nfc::PEER_UNKNOWN && el < BUMP_STARTLE_MS) { if (pStartled >= 0) anim.lockPose = pStartled; }
  else if (pJoy >= 0) anim.lockPose = pJoy;
}

static int px0 = 0, py0 = 0, px1 = 0, py1 = 0;
// ---- privacy / listening dot: fixed screen-space overlay (not part of the face transform) ----
#define DOT_CX 233            // top-center; at y=44 the round panel's visible half-width is ~130 px
#define DOT_CY 44
#define DOT_R  7              // 14 px diameter
#define DOT_COLOR 0x07E0      // solid green (RGB565)
#define DOT_X0 (DOT_CX - DOT_R - 2)   // 18x18 square at even x/y/width (fill() writes 32-bit pixel pairs)
#define DOT_Y0 (DOT_CY - DOT_R - 1)
#define DOT_X1 (DOT_X0 + 18)
#define DOT_Y1 (DOT_Y0 + 18)
static bool dotShown = false; static uint32_t dotDraws = 0;
// ---- work-status text band: fixed screen-space overlay below the dot (dot ends y 46; band y 60..80), inside the circle (half-width >= 156 px there)
#define BAND_X0 80
#define BAND_W  306
#define BAND_Y0 60
#define BAND_H  (NF_H + 2)    // 21 px: 19 px glyph box + 1 px margin top/bottom
static uint8_t band[BAND_W * BAND_H] __attribute__((aligned(4)));    // alpha 0..15, 0 = transparent
static uint16_t *bandPush = nullptr;
static uint32_t bandSig = 0; static bool bandHas = false; static uint32_t bandDraws = 0, bandLastSeq = 0xFFFFFFFF;
static int asciiOf(const char *in, char *out, int cap) {   // UTF-8 -> printable ASCII ('?' per non-ASCII code point)
  int n = 0; for (const unsigned char *p = (const unsigned char *)in; *p && n < cap - 1; p++) {
    if (*p < 0x80) out[n++] = (*p >= 32) ? *p : ' '; else if ((*p & 0xC0) != 0x80) out[n++] = '?'; }
  out[n] = 0; return n;
}
static int textWidth(const char *txt, int len) {   // proportional width in px (pen in 1/16 px)
  int pen = 0; for (int i = 0; i < len; i++) { unsigned char ch = (unsigned char)txt[i]; if (ch < 32 || ch > 126) ch = '?'; pen += NF_GLYPH[ch - 32].adv16; }
  return (pen + 8) / 16;
}
static void bandRender(const char *txt, int len, int off) {   // off: scroll offset in px (0 = centered/static); text is pure white
  memset(band, 0, sizeof(band));
  int textW = textWidth(txt, len); bool scroll = textW > BAND_W;
  int period = textW + 40;
  for (int copy = 0; copy < (scroll ? 2 : 1); copy++) {
    int x0 = scroll ? (copy * period - off) : (BAND_W - textW) / 2;
    int pen = 0;
    for (int i = 0; i < len; i++) {
      unsigned char ch = (unsigned char)txt[i]; if (ch < 32 || ch > 126) ch = '?';
      const NFGlyph &g = NF_GLYPH[ch - 32];
      int gx = x0 + (pen + 8) / 16 + g.xo; pen += g.adv16;
      if (gx + g.w <= 0 || gx >= BAND_W || !g.w) continue;
      int bpr = (g.w + 1) / 2; const uint8_t *d = NF_DATA + g.off;
      for (int r = 0; r < NF_H; r++) for (int c = 0; c < g.w; c++) {
        uint8_t b = pgm_read_byte(d + r * bpr + c / 2), a = (c & 1) ? (b & 15) : (b >> 4);
        int x = gx + c; if (a && x >= 0 && x < BAND_W) { uint8_t &o = band[(1 + r) * BAND_W + x]; if (a > o) o = a; } }
    }
  }
}
static void bandFill(uint16_t *b, int w, int h, int ox, int oy) {   // composite band text on top of a face buffer region
  if (!bandHas) return;
  for (int y = max(BAND_Y0, oy); y < min(BAND_Y0 + BAND_H, oy + h); y++)
    for (int x = max(BAND_X0, ox); x < min(BAND_X0 + BAND_W, ox + w); x++) { uint8_t a = band[(y - BAND_Y0) * BAND_W + (x - BAND_X0)]; if (!a) continue;
      uint16_t &p = b[(y - oy) * w + (x - ox)];
      if (a >= 15) { p = 0xFFFF; continue; }                    // blend toward pure white (RGB565, native order)
      uint32_t r = p >> 11, g = (p >> 5) & 63, bl = p & 31;
      r += ((31 - r) * a + 7) / 15; g += ((63 - g) * a + 7) / 15; bl += ((31 - bl) * a + 7) / 15;
      p = (uint16_t)((r << 11) | (g << 5) | bl); }
}
static void dotFill(uint16_t *b, int w, int h, int ox, int oy) {   // composite the dot on top of a face buffer region
  for (int y = max(DOT_Y0, oy); y < min(DOT_Y1, oy + h); y++)
    for (int x = max(DOT_X0, ox); x < min(DOT_X1, ox + w); x++) {
      int dx = x - DOT_CX, dy = y - DOT_CY;
      if (dx * dx + dy * dy <= DOT_R * DOT_R + DOT_R) b[(y - oy) * w + (x - ox)] = DOT_COLOR;
    }
}
static uint32_t frames = 0, fpsT0 = 0, lastLog = 0, accRender = 0, accPush = 0, accArea = 0, lastStatus = 0;

void loop() {
  uint32_t t = millis();
  Shared s;
  portENTER_CRITICAL(&mux); s = sh; sh.dizzy = false; portEXIT_CRITICAL(&mux);
  if (imuOk) {
    anim.fx = s.ox; anim.fy = s.oy; anim.rot = s.rot; anim.driftScale = s.drift;
    if (s.dizzy && dizzyIdx >= 0) anim.forcePose = dizzyIdx;
  }
  applyState(t);
  { nfc::Peer bp; if (nfc::pollEvent(bp)) bellyBump(bp); }
  applyBumpOverlay(t);
  uint32_t tr0 = micros();
  face::Eye L, R, M;
  face::frame(anim, t, L, R);
  bool showMouth = mouthOpen > 0.03f;
  if (showMouth) face::mouth(anim, mouthOpen, M);
  int x0 = 9999, y0 = 9999, x1 = -9999, y1 = -9999;
  face::bbox(L, x0, y0, x1, y1); face::bbox(R, x0, y0, x1, y1); if (showMouth) face::bbox(M, x0, y0, x1, y1);
  int nx0 = x0, ny0 = y0, nx1 = x1, ny1 = y1;
  if (px1 > px0) { x0 = min(x0, px0); y0 = min(y0, py0); x1 = max(x1, px1); y1 = max(y1, py1); }
  // dot: on a show/hide transition redraw its square (cleared to black, face + dot composited) in its own small push;
  // while shown, re-composite it whenever the face's dirty rect overlaps it, so the face never paints over it.
  // work-status band: rebuild when the message, state or scroll position changes; clear 10 s after "done"
  work::Snap ws = work::snapshot();
  if (ws.st == work::W_DONE && t - ws.at > 10000) { work::clearIfSeq(ws.seq); ws.st = work::W_NONE; ws.text[0] = 0; }
  char atxt[128]; int alen = (ws.st != work::W_NONE) ? asciiOf(ws.text, atxt, sizeof(atxt)) : 0;
  static bool errShown = false;   // voice error (e.g. xAI 403) overrides the work text until a connect succeeds
  bool errBand = voice::errMsg[0] && !voice::wsOpen;
  if (errBand) { alen = asciiOf(voice::errMsg, atxt, sizeof(atxt)); }
  if (errBand != errShown) { errShown = errBand; Serial.printf("error band: %s\n", errBand ? "shown" : "cleared"); }
  int atw = textWidth(atxt, alen);
  int boff = (atw > BAND_W) ? (int)((t / 25) % (uint32_t)(atw + 40)) : 0;   // ~40 px/s marquee
  uint32_t sig = ws.seq * 1000003u + (uint32_t)boff * 31u + (uint32_t)ws.st + (errBand ? 0x80000000u + (uint32_t)alen * 7919u : 0);
  bool bandChange = (sig != bandSig);
  if (bandChange) {
    bandSig = sig; bandHas = alen > 0;
    if (bandHas) bandRender(atxt, alen, boff); else memset(band, 0, sizeof(band));
  }
  bool wantDot = voice::sendingMic();
  bool dotChange = wantDot != dotShown;
  x0 = max(0, x0 - 1) & ~1; y0 = max(0, y0 - 1) & ~1;
  x1 = min(LCD_WIDTH, (x1 + 2) & ~1); y1 = min(LCD_HEIGHT, (y1 + 2) & ~1);
  int w = x1 - x0, h = y1 - y0;
  uint32_t tp0 = micros(), tp1 = tp0;
  if (w > 0 && h > 0) {
    memset(buf, 0, w * h * 2);
    face::fill(L, buf, w, h, x0, y0, faceColor);
    face::fill(R, buf, w, h, x0, y0, faceColor);
    if (showMouth) face::fill(M, buf, w, h, x0, y0, faceColor);
    if (wantDot) dotFill(buf, w, h, x0, y0);   // face rect overlapping the dot: keep the dot on top (no-op otherwise)
    bandFill(buf, w, h, x0, y0);               // same for the work-status text
    tp0 = micros();
    PUSH_DISPLAY(x0, y0, buf, w, h);
    tp1 = micros();
    accArea += w * h;
  }
  if (dotChange) {
    const int dw = DOT_X1 - DOT_X0, dh = DOT_Y1 - DOT_Y0;
    static uint16_t db[18 * 18] __attribute__((aligned(4)));
    memset(db, 0, sizeof(db));
    face::fill(L, db, dw, dh, DOT_X0, DOT_Y0, faceColor); face::fill(R, db, dw, dh, DOT_X0, DOT_Y0, faceColor);
    if (showMouth) face::fill(M, db, dw, dh, DOT_X0, DOT_Y0, faceColor);
    if (wantDot) dotFill(db, dw, dh, DOT_X0, DOT_Y0);
    PUSH_DISPLAY(DOT_X0, DOT_Y0, db, dw, dh);
    int lit = 0; for (int i = 0; i < dw * dh; i++) lit += db[i] == DOT_COLOR;
    dotShown = wantDot; dotDraws++;
    Serial.printf("dot: %s (overlay %dx%d at %d,%d, green px %d, ws %s session %s uplink %d)\n", wantDot ? "on" : "off", dw, dh, DOT_X0, DOT_Y0, lit,
                  voice::wsOpen ? "open" : "closed", voice::sessionReady ? "ready" : "-", (int)audio::uplinkEnabled);
  }
  if (bandChange) {   // own small push: black + face pixels in that strip + text on top (no stray pixels when it changes/clears)
#if DISPLAY_ROT_CW90
    const int bandPH = BAND_H + 1;   // 22 rows: BAND_H is 21 (odd); the extra row below is plain face/background
#else
    const int bandPH = BAND_H;
#endif
    if (!bandPush) bandPush = (uint16_t *)heap_caps_malloc(BAND_W * (BAND_H + 1) * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (bandPush) {
      memset(bandPush, 0, BAND_W * bandPH * 2);
      face::fill(L, bandPush, BAND_W, bandPH, BAND_X0, BAND_Y0, faceColor); face::fill(R, bandPush, BAND_W, bandPH, BAND_X0, BAND_Y0, faceColor);
      if (showMouth) face::fill(M, bandPush, BAND_W, bandPH, BAND_X0, BAND_Y0, faceColor);
      bandFill(bandPush, BAND_W, bandPH, BAND_X0, BAND_Y0);
      PUSH_DISPLAY(BAND_X0, BAND_Y0, bandPush, BAND_W, bandPH);
      bandDraws++;
      if (ws.seq != bandLastSeq) {   // log once per new message (not per scroll step)
        bandLastSeq = ws.seq; int lit = 0; for (int i = 0; i < BAND_W * BAND_H; i++) lit += band[i] != 0;
        Serial.printf("work: drew status band state=%s chars=%d scroll=%d text_px=%d face=%s\n", work::W_NAME[ws.st], alen, atw > BAND_W, lit,
                      voice::wsOpen ? "voice" : (ws.st == work::W_NONE ? "idle" : work::W_NAME[ws.st]));
      }
    }
  }
  px0 = nx0; py0 = ny0; px1 = nx1; py1 = ny1;
  accRender += tp0 - tr0; accPush += tp1 - tp0; frames++;
#if TILT_LOG
  if (t - lastLog >= 100) {
    Serial.printf("tilt %s %.1f %.1f roll %.1f gyro %.0f\n", imuOk ? (s.moving ? "MOVING" : "STILL") : "NOIMU", s.tx, s.ty, s.roll, s.gyro);
    lastLog = t;
  }
#endif
  // serial debug: 'd' = capture 3 s of raw 4-slot mic frames and print as base64
  if (Serial.available()) {
    int ch = Serial.read();
    static bool sPrefix = false;   // 's0' / 's1' = wiggle servo 0/1 locally (no voice session)
    if (sPrefix) { sPrefix = false;
      if (ch == '0' || ch == '1') { const char *e = servo::request(ch - '0', servo::A_WIGGLE); Serial.printf("serial: s%c wiggle -> %s\n", ch, e ? e : "queued"); } }
    else if (ch == 's') sPrefix = true;
    if (ch == 'm') { voice::testMotor = true; voice::testReq = true; }   // voice function-call test: injects "모터 0번 움직여봐"
    if (ch == 't') voice::testReq = true;
    if (ch == 'w') { voice::testShort = true; voice::testReq = true; }
    // NFC belly-bump simulation (works without a PN532): 'n' unknown, 'i' mina, 'h' haru, 'y' tony
    if (ch == 'n') { Serial.println("serial: n simulate bump unknown"); nfc::simulate(nfc::PEER_UNKNOWN); }
    if (ch == 'i') { Serial.println("serial: i simulate bump mina"); nfc::simulate(nfc::PEER_MINA); }
    if (ch == 'h') { Serial.println("serial: h simulate bump haru"); nfc::simulate(nfc::PEER_HARU); }
    if (ch == 'y') { Serial.println("serial: y simulate bump tony"); nfc::simulate(nfc::PEER_TONY); }
    if (ch == 'd' && !audio::dumpWant) {
      if (!audio::dumpBuf) audio::dumpBuf = (int16_t *)heap_caps_malloc(16000 * 3 * 8, MALLOC_CAP_SPIRAM);
      if (audio::dumpBuf) { audio::dumpFrames = 0; audio::dumpWant = 16000 * 3; Serial.println("dump: capturing 3 s"); }
    }
  }
  if (audio::dumpBuf && !audio::dumpWant && audio::dumpFrames) {
    Serial.setTxTimeoutMs(200);
    Serial.printf("DUMP_BEGIN %u\n", (unsigned)audio::dumpFrames);
    const uint8_t *p = (const uint8_t *)audio::dumpBuf; size_t n = audio::dumpFrames * 8; char line[4200]; size_t ol;
    for (size_t i = 0; i < n; i += 3072) { mbedtls_base64_encode((unsigned char *)line, sizeof(line), &ol, p + i, min((size_t)3072, n - i)); line[ol] = 0; Serial.println(line); }
    Serial.println("DUMP_END"); Serial.setTxTimeoutMs(0); audio::dumpFrames = 0;
  }
  if (t - lastStatus >= 2000) {
    float sec = (t - fpsT0) / 1000.f; float fps = sec > 0 ? frames / sec : 0;
    Serial.printf("status: %s fps %.0f render %uus push %uus | wifi %s rssi %d | ws %s session %s reconnects %u connected %us wakes %u gate %u%% dot %d es8311 %s ntfy %s/%u/%u | up %.1f kB/s (skip %u B) down %.1f kB/s play %u ms | underrun %u (tot %u) gap %ums (tot %ums) minbuf %dms netgap %ums sendmax %ums audloop %uus wr %uus late %u (tot %u) | "
                  "mic %.0f ref %.0f aec %.0f floor %.0f pass %u%% refclip %d updrop %d aec %uus/%dsmp | heap %u (min %u) psram %u\n",
      VS_NAME[voice::state], fps, frames ? (unsigned)(accRender / frames) : 0, frames ? (unsigned)(accPush / frames) : 0,
      WiFi.status() == WL_CONNECTED ? "up" : "down", WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0,
      voice::wsOpen ? "open" : "closed", voice::sessionReady ? "ready" : "-",
      (unsigned)voice::reconnects, (unsigned)voice::connectedSec(), (unsigned)audio::wakes, audio::stChunks ? (unsigned)(audio::stGate * 100 / audio::stChunks) : 0, (int)dotShown, audio::codecAttempt ? (audio::codecAttempt == 1 ? "ok@1" : audio::codecAttempt == 2 ? "ok@2" : audio::codecAttempt == 3 ? "ok@3" : audio::codecAttempt == 4 ? "ok@4" : "ok@5") : "FAIL", work::streamUp ? "up" : "down", (unsigned)work::rxMsgs, (unsigned)work::reconnects,
      voice::stUp / 1024.f / sec, (unsigned)voice::stUpSkip, voice::stDown / 1024.f / sec, (unsigned)(audio::play.used() / 32),
      (unsigned)audio::stUnderrun, (unsigned)audio::totUnderrun, (unsigned)audio::stStarveMs, (unsigned)audio::totStarveMs,
      audio::stPlayMinMs == 0xFFFFFFFF ? -1 : (int)audio::stPlayMinMs, (unsigned)voice::stDownGapMax, (unsigned)voice::stSendMaxMs,
      (unsigned)audio::stLoopMaxUs, (unsigned)audio::stWrMaxUs, (unsigned)audio::stI2sLate, (unsigned)audio::totI2sLate,
      audio::stMic, audio::stRef, audio::stOut, (float)audio::floorRms, audio::stChunks ? (unsigned)(audio::stPass * 100 / audio::stChunks) : 0, audio::stRefClip, audio::stUpDrop, (unsigned)audio::stAecUs, audio::chunk,
      (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getFreePsram());
    voice::stUp = voice::stDown = voice::stUpSkip = 0; audio::stMic = audio::stRef = audio::stOut = 0; audio::stRefClip = audio::stUnderrun = audio::stUpDrop = 0; audio::stPass = audio::stChunks = audio::stGate = 0;
    audio::stStarveMs = audio::stLoopMaxUs = audio::stWrMaxUs = audio::stI2sLate = 0; audio::stPlayMinMs = 0xFFFFFFFF; voice::stDownGapMax = voice::stSendMaxMs = 0;
    lastStatus = t; fpsT0 = t; frames = 0; accRender = accPush = accArea = 0;
  }
  uint32_t dt = millis() - t; if (dt < 16) delay(16 - dt);
}
