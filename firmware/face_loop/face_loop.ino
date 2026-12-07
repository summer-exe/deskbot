// Desk-buddy face loop for Waveshare ESP32-S3-Touch-AMOLED-1.75 (CO5300 QSPI, 466x466).
// Display bus/pins/constructor from Waveshare examples/arduino/01_HelloWorld + Mylibrary/pin_config.h.
// IMU init from Waveshare examples/arduino/04_LVGL_QMI8658_ui (+ gyro per SensorLib QMI8658 examples).
#include <Arduino.h>
#include "Arduino_GFX_Library.h"
#include "face.h"
#include <Wire.h>
#include "SensorQMI8658.hpp"

// ---- IMU -> screen axis mapping (calibrate with Serial output) ----
// screen +X = right, +Y = down.
#define AXIS_SWAP_XY 1   // 1: use accel Y for screen X and accel X for screen Y
#define AXIS_SIGN_X  (-1)
#define AXIS_SIGN_Y  (+1)
#define SHAKE_DIZZY  1
#define SHAKE_THRESH 8.f  // accel-energy threshold; also needs corrected gyro > 250 dps
#define IMU_HZ       200
// QSPI clock: Waveshare examples use the Arduino_GFX default ESP32QSPI_FREQUENCY = 40 MHz.
// No official source for higher; try 80000000 only as an experiment.
#define QSPI_HZ      40000000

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
static face::Anim anim;
static face::Tilt tilt;
static SensorQMI8658 qmi;
static bool imuOk = false;
static int dizzyIdx = -1;

// ---- shared IMU -> render state (guarded by spinlock) ----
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
      shakeE = shakeE * 0.95f + m * m;   // decay tuned for 200 Hz (~same window as before)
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

void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);   // never block the render loop if the USB serial host is not reading
  if (!gfx->begin(QSPI_HZ)) Serial.println("gfx->begin() failed!");
  gfx->fillScreen(RGB565_BLACK);
  gfx->setBrightness(255);
  buf = (uint16_t *)ps_malloc(LCD_WIDTH * LCD_HEIGHT * 2);
  if (!buf) buf = (uint16_t *)malloc(LCD_WIDTH * LCD_HEIGHT * 2);
  if (!buf) { Serial.println("framebuffer alloc failed"); while (1) delay(1000); }
  face::rng = esp_random();
  for (int i = 0; i < NPOSES; i++) if (!strcmp(POSES[i].name, "dizzy")) dizzyIdx = i;
  anim.skipPose = dizzyIdx;
  Wire.begin(IIC_SDA, IIC_SCL);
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
    xTaskCreatePinnedToCore(imuTask, "imu", 4096, nullptr, 3, nullptr, 0);   // core 0; loop() runs on core 1
  }
  anim.segStart = millis();
  Serial.println("face_loop started");
}

// ---- render/push path restored from the first flash (c32b88a9): one union box, pad 1, even-aligned, 60 fps cap ----
static int px0 = 0, py0 = 0, px1 = 0, py1 = 0;  // previous eyes' bbox
static uint32_t frames = 0, fpsT0 = 0, lastLog = 0, accRender = 0, accPush = 0, accArea = 0;

void loop() {
  uint32_t t = millis();
  Shared s;
  portENTER_CRITICAL(&mux); s = sh; sh.dizzy = false; portEXIT_CRITICAL(&mux);   // one snapshot per frame
  if (imuOk) {
    anim.fx = s.ox; anim.fy = s.oy; anim.rot = s.rot; anim.driftScale = s.drift;
    if (s.dizzy && dizzyIdx >= 0) anim.forcePose = dizzyIdx;
  }
  uint32_t tr0 = micros();
  face::Eye L, R;
  face::frame(anim, t, L, R);
  int x0 = 9999, y0 = 9999, x1 = -9999, y1 = -9999;
  face::bbox(L, x0, y0, x1, y1); face::bbox(R, x0, y0, x1, y1);
  int nx0 = x0, ny0 = y0, nx1 = x1, ny1 = y1;
  if (px1 > px0) { x0 = min(x0, px0); y0 = min(y0, py0); x1 = max(x1, px1); y1 = max(y1, py1); }
  x0 = max(0, x0 - 1) & ~1; y0 = max(0, y0 - 1) & ~1;
  x1 = min(LCD_WIDTH, (x1 + 2) & ~1); y1 = min(LCD_HEIGHT, (y1 + 2) & ~1);
  int w = x1 - x0, h = y1 - y0;
  uint32_t tp0 = micros(), tp1 = tp0;
  if (w > 0 && h > 0) {
    memset(buf, 0, w * h * 2);
    face::fill(L, buf, w, h, x0, y0, face::WHITE85);
    face::fill(R, buf, w, h, x0, y0, face::WHITE85);
    tp0 = micros();
    gfx->draw16bitRGBBitmap(x0, y0, buf, w, h);
    tp1 = micros();
    accArea += w * h;
  }
  px0 = nx0; py0 = ny0; px1 = nx1; py1 = ny1;
  accRender += tp0 - tr0; accPush += tp1 - tp0; frames++;
  if (t - lastLog >= 100) {
    float sec = (t - fpsT0) / 1000.f; float fps = sec > 0 ? frames / sec : 0;
    Serial.printf("fps %.1f render %uus push %uus area %u | %s tilt %.1f %.1f roll %.1f off %.1f %.1f rot %.1f gyro %.0f gbias %.1f %.1f %.1f acc %.2f %.2f %.2f base %.2f %.2f %.2f\n",
      fps, (unsigned)(accRender / frames), (unsigned)(accPush / frames), (unsigned)(accArea / frames),
      imuOk ? (s.moving ? "MOVING" : "STILL") : "NOIMU", s.tx, s.ty, s.roll, anim.fx, anim.fy, s.rot * 57.2958f,
      s.gyro, s.gb[0], s.gb[1], s.gb[2], s.acc[0], s.acc[1], s.acc[2], s.base[0], s.base[1], s.base[2]);
    lastLog = t; fpsT0 = t; frames = 0; accRender = accPush = accArea = 0;
  }
  uint32_t dt = millis() - t; if (dt < 16) delay(16 - dt);  // ~60 fps cap, as in the first flash
}
