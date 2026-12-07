// Face engine shared by firmware and host preview. Pure C++, no Arduino deps.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "poses.h"

namespace face {
static const int S = 466, C = 233;
static const float R = 218.f, RM = 1.4f * 218.f, SC = 1.35f, GAZE_MAX = 105.f;
static const uint16_t WHITE85 = 0xDEDB;  // RGB565 ~ (218,218,218), matches Haru's W

static inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static inline float smooth(float u) { u = clampf(u, 0, 1); return u * u * (3 - 2 * u); }
// easeOutBack (c=1.7) as in poses.py, overshoot capped so thin shapes can't invert
static inline float easeBack(float u) {
  u = clampf(u, 0, 1); const float c = 1.7f; float t = u - 1;
  return clampf(1 + (c + 1) * t * t * t + c * t * t, 0.f, 1.08f);
}
static inline void lens(float &x, float &y) {
  float r = sqrtf(x * x + y * y); if (r < 1e-6f) return;
  float rr = R * sinf(fminf(r, RM) * (float)M_PI / (2 * RM)); x *= rr / r; y *= rr / r;
}

struct Eye { float p[NPTS][2]; };

static uint32_t rng = 12345;
static inline float frand() { rng = rng * 1664525u + 1013904223u; return (rng >> 8) * (1.0f / 16777216.f); }

// ---- animation state ----
struct Anim {
  int cur = 0, nxt = 0; uint32_t segStart = 0; bool morphing = false;
  uint32_t holdMs = 1700;
  float gx = 0, gy = 0, g0x = 0, g0y = 0, g1x = 0, g1y = 0; uint32_t gStart = 0, gDur = 470, gHold = 1000;
  uint32_t nextBlink = 2000, blinkStart = 0; bool blinking = false;
  float rot = 0;             // face roll (rad) about face center, pre-lens
  float fx = 0, fy = 0;      // tilt offset, pre-lens px, set by Float::step
  float driftScale = 1.f;    // 0..1, random gaze drift strength
  int skipPose = -1;         // pose excluded from the normal loop (dizzy)
  int forcePose = -1;        // >=0: jump to this pose next (e.g. dizzy on shake)
  // ---- voice_buddy extensions (defaults keep the original face_loop behaviour) ----
  int lockPose = -1;         // >=0: hold this pose instead of cycling (conversation states)
  bool gazeLock = false;     // true: gaze eases toward (tgx,tgy) instead of random drift
  float tgx = 0, tgy = 0;    // locked gaze target, pre-lens px
  float eyeScale = 1.f, curScale = 1.f;  // eye size multiplier (eased)
  float outOx = 0, outOy = 0, outSy = 1.f; // last frame's applied offset (after shrink-to-fit) and blink squash
};
static const uint32_t MORPH_MS = 260, BLINK_MS = 180;

// Build both eyes (screen coords, centered at 0,0 before C offset) at time t ms.
static void frame(Anim &a, uint32_t t, Eye &L, Eye &Rr) {
  // pose sequence
  if (a.forcePose >= 0 && !a.morphing) {
    a.nxt = a.forcePose; a.forcePose = -1; a.morphing = true; a.segStart = t;
  }
  if (a.lockPose >= 0 && !a.morphing && a.cur != a.lockPose && (a.cur != a.skipPose || t - a.segStart > a.holdMs)) {
    a.nxt = a.lockPose; a.morphing = true; a.segStart = t;   // dizzy still finishes its hold first
  }
  if (!a.morphing && t - a.segStart > a.holdMs) {
    if (a.lockPose < 0) {
      a.nxt = (a.cur + 1) % NPOSES; if (a.nxt == a.skipPose) a.nxt = (a.nxt + 1) % NPOSES; a.morphing = true; a.segStart = t;
    } else a.segStart = t;
  }
  float u = 1.f;
  if (a.morphing) {
    u = easeBack((t - a.segStart) / (float)MORPH_MS);
    if (t - a.segStart >= MORPH_MS) { a.cur = a.nxt; a.morphing = false; a.segStart = t; a.holdMs = 1500 + (uint32_t)(frand() * 500); u = 1.f; }
  }
  const Pose &A = POSES[a.cur], &B = POSES[a.morphing ? a.nxt : a.cur];
  // gaze drift: smoothstep between random targets
  if (a.gazeLock) {
    a.gx += (a.tgx - a.gx) * 0.12f; a.gy += (a.tgy - a.gy) * 0.12f;
    a.g0x = a.g1x = a.gx; a.g0y = a.g1y = a.gy; a.gStart = t; a.gDur = 1; a.gHold = 400;
  } else if (t - a.gStart > a.gDur + a.gHold) {
    a.g0x = a.gx; a.g0y = a.gy; a.gStart = t;
    bool center = frand() < 0.35f;
    a.g1x = center ? 0 : (frand() * 2 - 1) * GAZE_MAX; a.g1y = center ? 0 : (frand() * 2 - 1) * 35.f;
    a.gDur = 270 + (uint32_t)(frand() * 330); a.gHold = 530 + (uint32_t)(frand() * 1200);  // 1.5x quicker glances
  }
  if (!a.gazeLock) {
    float gu = smooth((t - a.gStart) / (float)a.gDur);
    a.gx = a.g0x + (a.g1x - a.g0x) * gu; a.gy = a.g0y + (a.g1y - a.g0y) * gu;
  }
  a.curScale += (a.eyeScale - a.curScale) * 0.15f;
  const float es = a.curScale;
  // total pre-lens offset = scaled drift + float, then hard-limit so no point exceeds RM
  float ox = a.gx * a.driftScale + a.fx, oy = a.gy * a.driftScale + a.fy;
  // blink: vertical squash about eye center, never below 8%
  float sy = 1.f;
  if (!a.blinking && t > a.nextBlink) { a.blinking = true; a.blinkStart = t; }
  if (a.blinking) {
    float b = (t - a.blinkStart) / (float)BLINK_MS;
    if (b >= 1) { a.blinking = false; a.nextBlink = t + 2000 + (uint32_t)(frand() * 4000); }
    else sy = 1.f - 0.92f * sinf(b * (float)M_PI);
  }
  sy = clampf(sy, 0.08f, 1.f);
  static float raw[2][NPTS][2];
  float cr = cosf(a.rot), sr = sinf(a.rot);
  for (int e = 0; e < 2; e++) {
    const float (*pa)[2] = e ? A.R : A.L; const float (*pb)[2] = e ? B.R : B.L;
    const float *ca = e ? A.rc : A.lc, *cb = e ? B.rc : B.lc;
    float cx = ca[0] + (cb[0] - ca[0]) * u, cy = ca[1] + (cb[1] - ca[1]) * u;
    for (int i = 0; i < NPTS; i++) {
      float x = pa[i][0] + (pb[i][0] - pa[i][0]) * u, y = pa[i][1] + (pb[i][1] - pa[i][1]) * u;
      y *= sy;
      float X0 = cx * SC + x * SC * es, Y0 = cy * SC + y * SC * es;
      raw[e][i][0] = X0 * cr - Y0 * sr; raw[e][i][1] = X0 * sr + Y0 * cr;
    }
  }
  // shrink offset (binary search) until every point stays within RM (lens edge = R-218 margin)
  float k = 1.f;
  for (int it = 0; it < 8; it++) {
    float mx = 0;
    for (int e = 0; e < 2; e++) for (int i = 0; i < NPTS; i++) {
      float X = raw[e][i][0] + ox * k, Y = raw[e][i][1] + oy * k; float r2 = X * X + Y * Y; if (r2 > mx) mx = r2; }
    if (mx <= RM * RM) break; k *= 0.85f;
  }
  a.outOx = ox * k; a.outOy = oy * k; a.outSy = sy;
  for (int e = 0; e < 2; e++) { Eye &E = e ? Rr : L;
    for (int i = 0; i < NPTS; i++) { float X = raw[e][i][0] + ox * k, Y = raw[e][i][1] + oy * k;
      lens(X, Y); E.p[i][0] = X + C; E.p[i][1] = Y + C; } }
}

// ---- direct tilt: offset follows tilt vs RESTING baseline, held while tilted ----
struct Tilt {
  float FAST_TAU = 0.01f;     // s
  float BASE_TAU = 0.6f;      // s, baseline adaptation (only while STILL / re-baseline)
  float DEADZONE = 1.5f;      // deg
  float GAIN = 8.f;           // px per deg
  float MAXOFF = 150.f;       // px (shrink-to-fit still applies)
  float ROLL_MAX = 20.f;      // deg
  float GYRO_MOVE = 25.f, GYRO_QUIET = 10.f;   // dps (bias-corrected)
  float TILT_MOVE = 4.f;      // deg
  float STEADY = 0.04f;       // g
  float STILL_S = 0.8f, REBASE_S = 3.f;
  float K = 400.f, D = 24.f;  // moving spring: w=20 rad/s, zeta 0.6 (quick slide, little slosh)
  float KH = 100.f, DH = 20.f;// ease home when STILL (~0.4 s, critically damped)
  float bx = 0, by = 0, bz = 1, fx = 0, fy = 0, fz = 1; bool init = false;
  float gbx = 0, gby = 0, gbz = 0; float calT = 0; int calN = 0; bool calDone = false;
  float gyro = 0; bool moving = false, rebasing = false; float quiet = 0, steadyT = 0;
  float tx = 0, ty = 0, roll = 0, tox = 0, toy = 0, tr = 0, tiltMag = 0;
  float ox = 0, oy = 0, vx = 0, vy = 0, r = 0, vr = 0, driftScale = 1.f;
  void update(float ax, float ay, float az, float wx, float wy, float wz, float dt) {
    if (dt > 0.05f) dt = 0.05f; if (dt <= 0) dt = 0.005f;
    float an = sqrtf(ax*ax+ay*ay+az*az);
    bool valid = an > 0.3f && an < 3.f;
    if (valid) { ax /= an; ay /= an; az /= an; }
    if (!init) { if (!valid) return; fx = bx = ax; fy = by = ay; fz = bz = az; init = true; }
    if (!calDone) { gbx += wx; gby += wy; gbz += wz; calN++; calT += dt;
      if (calT >= 0.5f) { gbx /= calN; gby /= calN; gbz /= calN; calDone = true; } }
    float cx = wx - (calDone ? gbx : 0), cy = wy - (calDone ? gby : 0), cz = wz - (calDone ? gbz : 0);
    gyro = calDone ? sqrtf(cx*cx+cy*cy+cz*cz) : 0;
    float steadyErr = 1.f;
    if (valid) {
      steadyErr = sqrtf((ax-fx)*(ax-fx)+(ay-fy)*(ay-fy)+(az-fz)*(az-fz));
      float kf = 1 - expf(-dt / FAST_TAU); fx += kf*(ax-fx); fy += kf*(ay-fy); fz += kf*(az-fz);
    }
    float fn = sqrtf(fx*fx+fy*fy+fz*fz)+1e-6f, bn = sqrtf(bx*bx+by*by+bz*bz)+1e-6f;
    float ux = fx/fn, uy = fy/fn, uz = fz/fn, vbx = bx/bn, vby = by/bn, vbz = bz/bn;
    tx = asinf(clampf(ux - vbx, -1, 1)) * 57.2958f; ty = asinf(clampf(uy - vby, -1, 1)) * 57.2958f;
    tiltMag = acosf(clampf(ux*vbx + uy*vby + uz*vbz, -1, 1)) * 57.2958f;
    float pf = sqrtf(ux*ux+uy*uy), pb = sqrtf(vbx*vbx+vby*vby);
    float rr = atan2f(vbx*uy - vby*ux, vbx*ux + vby*uy) * 57.2958f;
    float w = clampf((fminf(pf, pb) - 0.25f) * 4.f, 0, 1);
    roll = rr * w;
    // ---- state machine ----
    bool quietNow = gyro < GYRO_QUIET && steadyErr < STEADY;
    if (!moving) {
      if (gyro > GYRO_MOVE || tiltMag > TILT_MOVE) { moving = true; quiet = steadyT = 0; rebasing = false; }
    } else {
      if (quietNow && tiltMag < TILT_MOVE) quiet += dt; else quiet = 0;
      if (gyro < GYRO_QUIET) steadyT += dt; else { steadyT = 0; rebasing = false; }
      if (steadyT > REBASE_S) rebasing = true;           // held/set down steady at a new pose: re-baseline
      if (quiet > STILL_S) { moving = false; rebasing = false; }
    }
    if (!moving || rebasing) {
      float kb = 1 - expf(-dt / BASE_TAU); bx += kb*(fx-bx); by += kb*(fy-by); bz += kb*(fz-bz);
    }
    // ---- targets ----
    tox = toy = tr = 0;
    if (moving) {
      float m = sqrtf(tx*tx+ty*ty), keep = m > DEADZONE ? (m - DEADZONE) / m : 0;
      tox = tx * keep * GAIN; toy = ty * keep * GAIN;
      float om = sqrtf(tox*tox+toy*toy); if (om > MAXOFF) { tox *= MAXOFF/om; toy *= MAXOFF/om; }
      float ra = fabsf(roll); tr = clampf(ra > DEADZONE ? copysignf(ra - DEADZONE, roll) : 0, -ROLL_MAX, ROLL_MAX);
    }
    float k_ = moving ? K : KH, d_ = moving ? D : DH;
    // semi-implicit Euler with substeps for stiff spring stability
    int ns = dt > 0.004f ? (int)ceilf(dt / 0.004f) : 1; float h = dt / ns;
    for (int s = 0; s < ns; s++) {
      vx += (k_*(tox-ox) - d_*vx)*h; ox += vx*h;
      vy += (k_*(toy-oy) - d_*vy)*h; oy += vy*h;
      vr += (k_*(tr-r) - d_*vr)*h;   r += vr*h;
    }
    if (!moving && calDone && gyro < GYRO_QUIET) { float kg = 1 - expf(-dt / 3.f);
      gbx += kg*(wx-gbx); gby += kg*(wy-gby); gbz += kg*(wz-gbz); }
    float home = sqrtf(ox*ox+oy*oy) + fabsf(r) * 2;
    float dtarget = (moving || home > 3.f) ? 0.f : 1.f;
    driftScale += (dtarget - driftScale) * (1 - expf(-dt / (dtarget > driftScale ? 0.4f : 0.08f)));
  }
};


// Mouth (voice_buddy): ellipse below the eyes, same roll/offset/lens as the eyes. open 0..1.
static void mouth(const Anim &a, float open, Eye &M) {
  const float mx = 0.f, my = 92.f;                       // pre-scale, eye centers are at y=0
  float hw = 24.f + 6.f * open, hh = 2.5f + 20.f * open;  // half width / half height, pre-scale
  float cr = cosf(a.rot), sr = sinf(a.rot);
  for (int i = 0; i < NPTS; i++) {
    float th = i * 2.f * (float)M_PI / NPTS;
    float X0 = (mx + hw * cosf(th)) * SC, Y0 = (my + hh * sinf(th)) * SC;
    float X = X0 * cr - Y0 * sr + a.outOx, Y = X0 * sr + Y0 * cr + a.outOy;
    lens(X, Y); M.p[i][0] = X + C; M.p[i][1] = Y + C;
  }
}

static void bbox(const Eye &E, int &x0, int &y0, int &x1, int &y1) {
  for (int i = 0; i < NPTS; i++) {
    int xa = (int)floorf(E.p[i][0]), ya = (int)floorf(E.p[i][1]);
    if (xa < x0) x0 = xa; if (ya < y0) y0 = ya; if (xa + 1 > x1) x1 = xa + 1; if (ya + 1 > y1) y1 = ya + 1;
  }
}

// Nonzero-winding scanline fill into buf (bw x bh) whose top-left is screen (ox,oy).
static void fill(const Eye &E, uint16_t *buf, int bw, int bh, int ox, int oy, uint16_t col, int stride = 0) {
  if (!stride) stride = bw;
  float ymin = 1e9f, ymax = -1e9f;
  for (int i = 0; i < NPTS; i++) { ymin = fminf(ymin, E.p[i][1]); ymax = fmaxf(ymax, E.p[i][1]); }
  int r0 = (int)floorf(ymin) - oy, r1 = (int)ceilf(ymax) - oy + 1;
  if (r0 < 0) r0 = 0; if (r1 > bh) r1 = bh;
  float xs[NPTS]; int8_t dir[NPTS]; const uint32_t c2 = ((uint32_t)col << 16) | col;
  for (int row = r0; row < r1; row++) {
    float y = oy + row + 0.5f; int n = 0;
    for (int i = 0; i < NPTS; i++) {
      const float *p = E.p[i], *q = E.p[(i + 1) % NPTS];
      if ((p[1] <= y) != (q[1] <= y)) {
        xs[n] = p[0] + (y - p[1]) * (q[0] - p[0]) / (q[1] - p[1]); dir[n] = q[1] > p[1] ? 1 : -1; n++;
      }
    }
    for (int i = 1; i < n; i++) { float vx = xs[i]; int8_t vd = dir[i]; int j = i - 1;
      while (j >= 0 && xs[j] > vx) { xs[j + 1] = xs[j]; dir[j + 1] = dir[j]; j--; } xs[j + 1] = vx; dir[j + 1] = vd; }
    int w = 0; uint16_t *line = buf + row * stride;
    for (int i = 0; i + 1 < n; i++) {
      w += dir[i]; if (!w) continue;
      int a = (int)(xs[i] - ox + 0.5f), b = (int)(xs[i + 1] - ox + 0.5f);   // xs>=0 region; clamp below
      if (a < 0) a = 0; if (b > bw) b = bw;
      if (b <= a) continue;   // span fully outside this box (e.g. the other eye) -- was the stray-pixel bug
      uint16_t *d = line + a; int cnt = b - a;
      if (cnt > 0 && ((uintptr_t)d & 2)) { *d++ = col; cnt--; }
      uint32_t *d32 = (uint32_t *)d; for (int k = cnt >> 1; k > 0; k--) *d32++ = c2;
      if (cnt & 1) *(uint16_t *)d32 = col;
    }
  }
}
}  // namespace face
