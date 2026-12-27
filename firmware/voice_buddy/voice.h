// Grok Voice realtime session (wss://api.x.ai/v1/realtime) for the deskbot.
// Binary transport, PCM16 16 kHz both ways, server VAD, Mina persona. Secrets come from secrets.h (generated, never logged).
#pragma once
#include <WiFi.h>
#include "ws.h"
#include "audio.h"
#include "certs.h"
#include "persona.h"
#include "secrets.h"
#include "summary.h"
#include "servo.h"

#define XAI_HOST          "api.x.ai"
#define XAI_MODEL         "grok-voice-latest"
// Easy-to-change identity defaults. Keep BOT_KEYTERMS in sync with the wake names.
#ifndef XAI_VOICE
#define XAI_VOICE         "eve"
#endif
#ifndef OTA_HOSTNAME
#define OTA_HOSTNAME      "deskbot"          // mDNS name: http://deskbot.local:8080
#endif
#ifndef BOT_WAKE_NAME
#define BOT_WAKE_NAME     "Mina"             // ASCII wake name (case-insensitive word match)
#endif
#ifndef BOT_WAKE_NAME_KO
#define BOT_WAKE_NAME_KO  "미나"             // optional extra substring; set to "" to disable
#endif
#ifndef BOT_KEYTERMS
#define BOT_KEYTERMS      "[\"Mina\",\"미나\"]"  // grok-transcribe hints for the wake names
#endif
#define IDLE_CLOSE_MS     15000   // close the socket after 15 s idle (no user speech, no reply playing) -- cost control
#define PREROLL_BYTES     (16000 * 2 * 3 / 2)   // keep 1.5 s of mic audio while closed, sent after (re)connect
#define UPLINK_BYTES      2048    // 64 ms per binary frame

enum VState : uint8_t { VS_BOOT, VS_CONNECTING, VS_IDLE, VS_LISTENING, VS_THINKING, VS_TALKING, VS_DONE, VS_ERROR };
static const char *VS_NAME[] = { "boot", "connecting", "idle", "listening", "thinking", "talking", "done", "error" };

namespace voice {
static volatile VState state = VS_BOOT;
static volatile uint32_t stateMs = 0;
static volatile bool wsOpen = false, sessionReady = false, otaBusy = false;
static volatile uint32_t stUp = 0, stDown = 0, stUpSkip = 0;   // bytes since last status
static uint32_t lastRx = 0;
static int lastHttp = 0; static char errMsg[96] = "";
static WsClient ws;
static char convId[64] = "";

static void setState(VState s) { if (state != s) { state = s; stateMs = millis(); Serial.printf("state: %s\n", VS_NAME[s]); } }

// ---------------- transcript hooks (phase 2: Page logging / ask_mina hand-off) ----------------
static String userText, minaText;
// Called once per finished turn with the final user transcript and Mina's spoken transcript.
// Phase 2: queue {millis, userText, minaText} here and POST it to the logging webhook / Page.
static void onTurnComplete(const String &user, const String &mina) {
  Serial.printf("turn: user=\"%s\" | mina=\"%s\"\n", user.c_str(), mina.c_str());
  summary::addTurn(user, mina);   // session transcript -> webhook on close
}
// Function tools (session.update "tools"). Outputs are queued here and sent, followed by ONE response.create,
// when the response that carried the call(s) is done (avoids "active response" errors; handles parallel calls).
static String pendingFnOut; static int pendingFnCount = 0;
static const char *findKey(const char *s, const char *key, const char *from);
static void jesc(String &o, const char *s);
static bool jstr(const char *s, const char *key, String &out, const char *from);
static void onFunctionCall(const String &name, const String &callId, const String &args) {
  String out;
  if (name == "move_servo") {
    const char *a = args.c_str();
    const char *pc = findKey(a, "channel", nullptr); int ch = pc ? atoi(*pc == '"' ? pc + 1 : pc) : -1;
    String act; jstr(a, "action", act, nullptr); if (!act.length()) act = "wiggle";
    const char *pd = findKey(a, "angle_deg", nullptr); int deg = pd ? (int)lroundf(atof(pd)) : 0;
    servo::Act sa = act == "center" ? servo::A_CENTER : act == "angle" ? servo::A_ANGLE : servo::A_WIGGLE;
    if (sa == servo::A_WIGGLE) act = "wiggle";
    int clamped = deg > servo::MAX_DEG ? servo::MAX_DEG : deg < -servo::MAX_DEG ? -servo::MAX_DEG : deg;
    const char *err = servo::request(ch, sa, clamped);
    Serial.printf("function_call: move_servo channel=%d action=%s angle_deg=%d -> %s\n", ch, act.c_str(), clamped, err ? err : "queued");
    if (err) { out = "{\"ok\":false,\"error\":\""; jesc(out, err); out += "\"}"; }
    else { out = "{\"ok\":true,\"channel\":" + String(ch) + ",\"action\":\"" + act + "\"";
           if (sa == servo::A_ANGLE) out += ",\"angle_deg\":" + String(clamped);
           out += ",\"note\":\"motion started (about 2 s), limited to +/-30 deg\"}"; }
  } else {
    Serial.printf("function_call: unknown tool %s\n", name.c_str());
    out = "{\"ok\":false,\"error\":\"unknown tool\"}";
  }
  String item = "{\"type\":\"conversation.item.create\",\"item\":{\"type\":\"function_call_output\",\"call_id\":\"";
  jesc(item, callId.c_str()); item += "\",\"output\":\""; jesc(item, out.c_str()); item += "\"}}";
  pendingFnOut += item; pendingFnOut += '\x01'; pendingFnCount++;
}

// ---------------- tiny JSON helpers (no allocation-heavy parser needed) ----------------
static const char *findKey(const char *s, const char *key, const char *from = nullptr) {
  char pat[48]; snprintf(pat, sizeof(pat), "\"%s\"", key);
  const char *p = strstr(from ? from : s, pat); if (!p) return nullptr;
  p += strlen(pat); while (*p == ' ' || *p == ':') p++; return p;
}
static void putUtf8(String &o, uint32_t cp) {
  if (cp < 0x80) o += (char)cp;
  else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
  else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
  else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
}
static bool jstr(const char *s, const char *key, String &out, const char *from = nullptr) {
  const char *p = findKey(s, key, from); out = ""; if (!p || *p != '"') return false; p++;
  while (*p && *p != '"') {
    if (*p == '\\' && p[1]) {
      p++;
      switch (*p) {
        case 'n': out += ' '; break; case 't': out += ' '; break; case 'r': break;
        case 'u': { uint32_t cp = strtoul(String(p + 1).substring(0, 4).c_str(), nullptr, 16); p += 4;
          if (cp >= 0xD800 && cp < 0xDC00 && p[1] == '\\' && p[2] == 'u') { uint32_t lo = strtoul(String(p + 3).substring(0, 4).c_str(), nullptr, 16); cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); p += 6; }
          putUtf8(out, cp); break; }
        default: out += *p;
      }
      p++;
    } else out += *p++;
  }
  return true;
}
// Top-level "type" (depth 1). Key order is not guaranteed: session.updated puts "session" (with nested "type"s) first.
static bool topType(const char *s, String &out) {
  int depth = 0; bool inStr = false; const char *keyStart = nullptr;
  for (const char *p = s; *p; p++) {
    char ch = *p;
    if (inStr) {
      if (ch == '\\' && p[1]) { p++; continue; }
      if (ch == '"') {
        inStr = false;
        if (depth == 1 && keyStart && (size_t)(p - keyStart) == 4 && !strncmp(keyStart, "type", 4)) {
          const char *q = p + 1; while (*q == ' ' || *q == ':') q++;
          if (*q == '"') { out = ""; for (q++; *q && *q != '"'; q++) out += *q; return true; }
        }
      }
      continue;
    }
    if (ch == '"') { inStr = true; keyStart = p + 1; }
    else if (ch == '{' || ch == '[') depth++;
    else if (ch == '}' || ch == ']') depth--;
  }
  return false;
}
static void jesc(String &o, const char *s) {
  for (; *s; s++) {
    char ch = *s;
    if (ch == '"' || ch == '\\') { o += '\\'; o += ch; }
    else if (ch == '\n') o += "\\n"; else if (ch == '\r') {} else if ((uint8_t)ch < 0x20) o += ' ';
    else o += ch;
  }
}

// Name-gated wake check: reply only when addressed by name (ASCII word boundary or optional extra substring).
static bool isAsciiWordChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}
static bool hasWord(const String &lo, const char *word) {
  const char *s = lo.c_str(); size_t wl = strlen(word);
  if (!wl) return false;
  for (const char *p = strstr(s, word); p; p = strstr(p + 1, word)) {
    bool leftOk  = (p == s) || !isAsciiWordChar(p[-1]);
    bool rightOk = !isAsciiWordChar(p[wl]);
    if (leftOk && rightOk) return true;
  }
  return false;
}
static void asciiLowerInPlace(String &s) {
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c >= 'A' && c <= 'Z') s.setCharAt(i, (char)(c + 32));
  }
}
static bool mentionsMyName(const String &raw) {
  if (!raw.length()) return false;
  if (BOT_WAKE_NAME_KO[0] && strstr(raw.c_str(), BOT_WAKE_NAME_KO) != nullptr) return true;
  String lo = raw; asciiLowerInPlace(lo);
  String name = BOT_WAKE_NAME; asciiLowerInPlace(name);
  return hasWord(lo, name.c_str());
}
static String lastAsrItemId;

static bool sendSessionUpdate() {
  String j; j.reserve(4096);
  j += "{\"type\":\"session.update\",\"session\":{\"voice\":\"" XAI_VOICE "\",\"instructions\":\"";
  jesc(j, MINA_INSTRUCTIONS);
  j += "\",\"turn_detection\":{\"type\":\"server_vad\",\"create_response\":false},\"reasoning\":{\"effort\":\"none\"},\"resumption\":{\"enabled\":true},"
       "\"audio\":{\"input\":{\"format\":{\"type\":\"audio/pcm\",\"rate\":16000},\"transport\":\"binary\","
       "\"transcription\":{\"model\":\"grok-transcribe\",\"keyterms\":" BOT_KEYTERMS "}},"
       "\"output\":{\"format\":{\"type\":\"audio/pcm\",\"rate\":16000},\"transport\":\"binary\"}},"
       "\"tools\":[{\"type\":\"function\",\"name\":\"move_servo\","
       "\"description\":\"Move one of the deskbot's two hobby servos (PCA9685 channel 0 or 1). Use when the user asks to move/test motor 0 or 1, "
       "e.g. '모터 0번 움직여봐' or 'move motor 1'. Default action is wiggle (center, +25, -25, center). Motion is limited to +/-30 degrees from center.\","
       "\"parameters\":{\"type\":\"object\",\"properties\":{"
       "\"channel\":{\"type\":\"integer\",\"enum\":[0,1],\"description\":\"Servo channel: 0 or 1\"},"
       "\"action\":{\"type\":\"string\",\"enum\":[\"wiggle\",\"center\",\"angle\"],\"description\":\"wiggle (default), center, or angle\"},"
       "\"angle_deg\":{\"type\":\"number\",\"description\":\"Only for action=angle: offset from center in degrees, -30..30\"}},"
       "\"required\":[\"channel\"]}}]}}";
  return ws.sendText(j.c_str(), j.length());
}

// ---------------- events ----------------
static volatile bool dropAudio = false, responseActive = false, hadSpeech = false, firstAudio = false;
static uint32_t lastActivity = 0, tStop = 0;
static volatile uint32_t lastSendMs = 0;
static volatile uint32_t stDownGapMax = 0, stSendMaxMs = 0, rsDownGapMax = 0, lastDownMs = 0;
static volatile bool testReq = false, testShort = false, testMotor = false;   // testMotor: serial 'm' = inject text "모터 0번 움직여봐"
   // testShort: serial 'w' = short webhook test turn   // serial 't': ask for a long spoken reply via a text turn (no mic/volume needed)
static uint32_t connects = 0, reconnects = 0, wsOpenedAt = 0;   // reconnects = successful connects after the first
static uint64_t connMsTotal = 0;                                 // closed-session connected time since boot
static volatile uint32_t sentFrames = 0;   // uplink frames sent on the current connection
static bool sendingMic() {   // privacy dot: socket open, session ready, uplink enabled, frames flowing (5 s stall => off)
  return wsOpen && sessionReady && audio::uplinkEnabled && sentFrames > 0 && millis() - lastSendMs < 5000;
}
static uint32_t connectedSec() { return (uint32_t)((connMsTotal + (wsOpen ? millis() - wsOpenedAt : 0)) / 1000); }

static void handleEvent(const char *js) {
  String type; if (!topType(js, type)) return;
  const char *t = type.c_str();
  if (!strcmp(t, "ping") || strstr(t, ".delta") || strstr(t, ".added") || !strcmp(t, "response.content_part.done") ||
      !strcmp(t, "response.output_item.done") || !strcmp(t, "conversation.item.input_audio_transcription.updated")) return;
  if (strcmp(t, "conversation.item.input_audio_transcription.completed")) Serial.printf("evt: %s\n", t);
  if (!strcmp(t, "session.updated")) {
    sessionReady = true; audio::uplinkEnabled = true; lastActivity = millis();
    if (state == VS_CONNECTING || state == VS_BOOT || state == VS_ERROR) setState(VS_IDLE);
  } else if (!strcmp(t, "conversation.created")) {
    const char *c = strstr(js, "\"conversation\""); String id;
    if (c && jstr(js, "id", id, c)) { if (!convId[0]) Serial.println("session: new conversation (resumable 30 min)"); else Serial.println("session: conversation resumed");
      strlcpy(convId, id.c_str(), sizeof(convId)); }
  } else if (!strcmp(t, "input_audio_buffer.speech_started")) {
    lastActivity = millis();
    if (audio::playing || audio::play.used()) { audio::flushPlay = true; Serial.println("barge-in: playback flushed"); }
    dropAudio = true; hadSpeech = true; userText = ""; setState(VS_LISTENING);
  } else if (!strcmp(t, "input_audio_buffer.speech_stopped")) {
    lastActivity = millis(); tStop = millis(); setState(VS_THINKING);
  } else if (!strcmp(t, "conversation.item.input_audio_transcription.completed")) {
    String x, iid; jstr(js, "transcript", x); jstr(js, "item_id", iid);
    if (iid.length() && iid == lastAsrItemId) return;
    if (iid.length()) lastAsrItemId = iid;
    userText = x; lastActivity = millis();
    if (!x.length()) { if (!responseActive && !audio::playing) setState(VS_IDLE); return; }
    if (mentionsMyName(x)) {
      Serial.printf("asr: \"%s\" -> MATCH (triggering response)\n", x.c_str());
      if (!responseActive) {
        static const char *rc = "{\"type\":\"response.create\"}";
        ws.sendText(rc, strlen(rc));
      }
    } else {
      Serial.printf("asr: \"%s\" -> ignored (not addressed)\n", x.c_str());
      if (!responseActive && !audio::playing) setState(VS_IDLE);
    }
  } else if (!strcmp(t, "response.created")) {
    dropAudio = false; responseActive = true; audio::drainAll = false; minaText = ""; firstAudio = true; lastRx = millis();
    audio::respStart = true; rsDownGapMax = 0; lastDownMs = 0;
    if (state != VS_TALKING) setState(VS_THINKING);
  } else if (!strcmp(t, "response.output_audio_transcript.done")) {
    jstr(js, "transcript", minaText);
  } else if (!strcmp(t, "response.function_call_arguments.done")) {
    String n, id, a; jstr(js, "name", n); jstr(js, "call_id", id); jstr(js, "arguments", a); onFunctionCall(n, id, a);
  } else if (!strcmp(t, "response.done")) {
    responseActive = false; audio::drainAll = true; lastActivity = millis();
    onTurnComplete(userText, minaText);
    if (pendingFnCount) {                    // tool outputs first, then a single response.create so Mina confirms
      int sent = 0, start = 0;
      for (int i = 0; i < (int)pendingFnOut.length(); i++) if (pendingFnOut[i] == '\x01') {
        String one = pendingFnOut.substring(start, i); if (ws.sendText(one.c_str(), one.length())) sent++; start = i + 1; }
      static const char *rc = "{\"type\":\"response.create\"}"; ws.sendText(rc, strlen(rc));
      Serial.printf("function_call: sent %d output(s) + response.create\n", sent);
      pendingFnOut = ""; pendingFnCount = 0; userText = "";
    }
  } else if (!strcmp(t, "error")) {
    String m; jstr(js, "message", m); strlcpy(errMsg, m.c_str(), sizeof(errMsg));
    Serial.printf("api error: %s\n", errMsg);
    if (strstr(js, "conversation") && convId[0]) convId[0] = 0;   // stale resume id: start fresh next time
  }
}

static uint8_t *msg = nullptr; static size_t msgCap = 128 * 1024, msgLen = 0; static uint8_t msgOp = 0;

// Reads one frame if available. Returns false on connection error.
static bool pollFrame() {
  if (ws.c.available() < 2) return ws.c.connected();
  uint8_t h[2]; if (!ws.readExact(h, 2)) return false;
  bool fin = h[0] & 0x80; uint8_t op = h[0] & 0x0f; uint64_t len = h[1] & 0x7f;
  if (len == 126) { uint8_t e[2]; if (!ws.readExact(e, 2)) return false; len = (e[0] << 8) | e[1]; }
  else if (len == 127) { uint8_t e[8]; if (!ws.readExact(e, 8)) return false; len = 0; for (int i = 0; i < 8; i++) len = (len << 8) | e[i]; }
  if (h[1] & 0x80) { uint8_t mk[4]; if (!ws.readExact(mk, 4)) return false; }   // servers do not mask
  if (op >= 0x8) {                                   // control
    uint8_t cb[126]; size_t n = len < sizeof(cb) ? len : sizeof(cb);
    if (!ws.readExact(cb, n)) return false;
    if (op == 0x9) ws.sendFrame(0xA, cb, n);         // ping -> pong
    else if (op == 0x8) { int code = n >= 2 ? (cb[0] << 8 | cb[1]) : 0; Serial.printf("ws: server close %d\n", code); return false; }
    return true;
  }
  if (op != 0) msgOp = op;                           // 0 = continuation
  if (msgOp == 0x2) {                                // binary = assistant audio, stream straight into the ring
    static uint8_t tmp[8192]; uint64_t left = len;
    while (left) { size_t n = left > sizeof(tmp) ? sizeof(tmp) : left; if (!ws.readExact(tmp, n)) return false; left -= n;
      stDown += n;
      { uint32_t nm = millis(); if (lastDownMs && responseActive) { uint32_t g = nm - lastDownMs; if (g > stDownGapMax) stDownGapMax = g; if (g > rsDownGapMax) rsDownGapMax = g; } lastDownMs = nm; }
      if (firstAudio && !dropAudio) { firstAudio = false; if (tStop) Serial.printf("latency: first audio %lu ms after speech_stopped\n", millis() - tStop); }
      if (!dropAudio) { audio::play.write(tmp, n); if (state != VS_TALKING && state != VS_LISTENING) setState(VS_TALKING); } }
    return true;
  }
  if (op != 0) msgLen = 0;
  uint64_t left = len;
  while (left) {                                     // text: buffer (truncate past msgCap; type is at the front)
    uint8_t tmp[1024]; size_t n = left > sizeof(tmp) ? sizeof(tmp) : left; if (!ws.readExact(tmp, n)) return false; left -= n;
    size_t c = msgLen + n < msgCap - 1 ? n : (msgCap - 1 > msgLen ? msgCap - 1 - msgLen : 0); memcpy(msg + msgLen, tmp, c); msgLen += c;
  }
  if (fin) { msg[msgLen] = 0; handleEvent((const char *)msg); msgLen = 0; }
  return true;
}

static void wifiUp() {
  if (WiFi.status() == WL_CONNECTED) return;
  setState(VS_CONNECTING);
  WiFi.mode(WIFI_STA); WiFi.setSleep(false); WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID_S, WIFI_PASS_S);
  Serial.println("wifi: connecting (SSID not logged)");
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(100);
  if (WiFi.status() == WL_CONNECTED) { static bool ntp = false; if (!ntp) { configTime(9 * 3600, 0, "pool.ntp.org", "time.google.com"); ntp = true; } }
  if (WiFi.status() == WL_CONNECTED) Serial.printf("wifi: connected ip=%s rssi=%d dBm ch=%d\n", WiFi.localIP().toString().c_str(), (int)WiFi.RSSI(), (int)WiFi.channel());
  else { Serial.printf("wifi: failed (status %d)\n", WiFi.status()); strlcpy(errMsg, "no wifi", sizeof(errMsg)); setState(VS_ERROR); }
}

static void wsDown(const char *why);
static bool wsUp() {
  setState(VS_CONNECTING);
  char path[160]; snprintf(path, sizeof(path), "/v1/realtime?model=" XAI_MODEL "%s%s", convId[0] ? "&conversation_id=" : "", convId);
  uint32_t t0 = millis();
  bool okc = ws.connect(XAI_HOST, path, XAI_KEY_S, XAI_ROOT_CA);
  lastHttp = ws.httpStatus;
  if (!okc) {
    Serial.printf("ws: connect failed, http=%d (%lu ms)\n", lastHttp, millis() - t0);
    if (lastHttp == 401 || lastHttp == 403) snprintf(errMsg, sizeof(errMsg), "xAI key/credits rejected (%d)", lastHttp);
    else if (lastHttp == 404 || lastHttp == 400) { convId[0] = 0; strlcpy(errMsg, "bad request", sizeof(errMsg)); }
    else strlcpy(errMsg, "connect failed", sizeof(errMsg));
    setState(VS_ERROR); return false;
  }
  Serial.printf("ws: HTTP 101 upgraded in %lu ms\n", millis() - t0);
  errMsg[0] = 0;   // clears the on-screen error band
  summary::sessionStart();
  wsOpen = true; wsOpenedAt = millis(); if (connects++) reconnects++;
  sessionReady = false; dropAudio = false; hadSpeech = false; tStop = 0; sentFrames = 0;
  if (!sendSessionUpdate()) { wsDown("session.update send failed"); return false; }
  return true;
}

static void wsDown(const char *why) {
  Serial.printf("ws: closing (%s)\n", why);
  summary::sessionEnd();
  if (wsOpen) connMsTotal += millis() - wsOpenedAt;
  ws.close(); wsOpen = false; sessionReady = false; audio::uplinkEnabled = false; responseActive = false;
  errMsg[0] = 0;   // in-session API errors are logged, not left on screen after a normal close
}

static void task(void *) {
  msg = (uint8_t *)heap_caps_malloc(msgCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  uint8_t *ub = (uint8_t *)heap_caps_malloc(UPLINK_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  uint32_t backoff = 1000, nextTry = 0; bool want = true;   // connect once at boot
  for (;;) {
    if (otaBusy) { if (wsOpen) wsDown("ota update"); delay(50); continue; }
    wifiUp();
    if (WiFi.status() != WL_CONNECTED) { delay(5000); continue; }
    if (!wsOpen) {
      if (!sessionReady) { size_t u = audio::up.used(); if (u > PREROLL_BYTES) audio::up.skip((u - PREROLL_BYTES) & ~1u); }
      if (testReq && !want) { want = true; Serial.println("test: connecting for long reply"); }
      if (audio::wakeReq) { audio::wakeReq = false; if (!want) Serial.println("wake: local voice energy -> connecting"); want = true; }
      if (want && millis() >= nextTry) {
        if (wsUp()) { backoff = 1000; }
        else { nextTry = millis() + backoff; backoff = min<uint32_t>(backoff * 2, (lastHttp == 401 || lastHttp == 403) ? 300000 : 30000); }
      } else if (!want && state != VS_ERROR && state != VS_IDLE && state != VS_DONE) setState(VS_IDLE);
      delay(5); continue;
    }
    // ---- connected ----
    // Reads always come first and between every uplink frame: the server streams replies faster than real time,
    // and if we block in write() while not reading, both sides stall (seen on-device: reply stopped after ~1 s).
    if (sessionReady && (responseActive || audio::playing)) {   // during a reply keep uplink near real time (<0.5 s backlog)
      size_t u = audio::up.used(); if (u > 16000) { audio::up.skip((u - 16000) & ~1u); stUpSkip += (u - 16000) & ~1u; }
    }
    bool fail = false;
    for (int round = 0; round < 6 && !fail; round++) {
      int guard = 0;
      while (ws.c.available() >= 2 && guard++ < 16) { if (!pollFrame()) { fail = true; break; } lastRx = millis(); }
      if (fail || !sessionReady || audio::up.used() < UPLINK_BYTES) break;
      audio::up.read(ub, UPLINK_BYTES);
      uint32_t ts = millis();
      if (!ws.sendBinary(ub, UPLINK_BYTES)) { fail = true; break; }
      ts = millis() - ts; if (ts > stSendMaxMs) stSendMaxMs = ts;
      stUp += UPLINK_BYTES; lastSendMs = millis(); sentFrames = sentFrames + 1;
    }
    if (fail) { wsDown("read/send error or server close"); nextTry = millis() + backoff; continue; }
    if (!ws.c.connected()) { wsDown("tcp dropped"); nextTry = millis() + backoff; continue; }
    // ---- state upkeep ----
    uint32_t now = millis();
    if (state == VS_TALKING && !responseActive && !audio::playing && audio::play.used() == 0) {
      Serial.printf("playback: reply %lu ms, underruns %lu, gap total %lu ms, min buffer %lu ms, max net gap %lu ms, max audio loop %lu us\n",
        (unsigned long)audio::rsPlayedMs, (unsigned long)audio::rsUnderrun, (unsigned long)audio::rsStarveMs,
        (unsigned long)(audio::rsPlayMinMs == 0xFFFFFFFF ? 0 : audio::rsPlayMinMs), (unsigned long)rsDownGapMax, (unsigned long)audio::rsLoopMaxUs);
      setState(VS_DONE);
    }
    if (testReq && sessionReady && !responseActive) {
      testReq = false; hadSpeech = true; lastActivity = now;
      static const char *tl = "{\"type\":\"conversation.item.create\",\"item\":{\"type\":\"message\",\"role\":\"user\",\"content\":[{\"type\":\"input_text\","
        "\"text\":\"(audio test) Please tell me a calm story about a small desk robot, about 40 seconds long, in English.\"}]}}";
      static const char *ts = "{\"type\":\"conversation.item.create\",\"item\":{\"type\":\"message\",\"role\":\"user\",\"content\":[{\"type\":\"input_text\","
        "\"text\":\"[TEST] This is an automated deskbot webhook test turn, not a real conversation. Reply with one short sentence: test received.\"}]}}";
      static const char *tm = "{\"type\":\"conversation.item.create\",\"item\":{\"type\":\"message\",\"role\":\"user\",\"content\":[{\"type\":\"input_text\","
        "\"text\":\"모터 0번 움직여봐\"}]}}";
      const char *tj = testMotor ? tm : testShort ? ts : tl;
      if (testShort) userText = "[TEST] automated deskbot webhook test turn (not a real conversation)";
      if (testMotor) userText = "[TEST] 모터 0번 움직여봐 (injected servo function-call test)";
      testShort = false; testMotor = false;
      static const char *rc = "{\"type\":\"response.create\"}";
      ws.sendText(tj, strlen(tj)); ws.sendText(rc, strlen(rc)); Serial.println("test: long reply requested");
    }
    if (state == VS_DONE && now - stateMs > 900) setState(VS_IDLE);
    if (state == VS_THINKING && !responseActive && now - stateMs > 8000) setState(VS_IDLE);    // VAD blip, no reply
    if (state == VS_LISTENING && now - stateMs > 30000) setState(VS_IDLE);
    if (responseActive && now - lastRx > 15000) { Serial.println("watchdog: reply stalled 15 s, resetting"); responseActive = false; audio::drainAll = true; }
    if (audio::playing) lastActivity = now;
    if (wsOpen && sessionReady && state == VS_IDLE && !responseActive && !audio::playing && now - lastActivity > IDLE_CLOSE_MS) {
      Serial.printf("idle: closing after %lu ms idle (session %lu ms)\n", now - lastActivity, now - wsOpenedAt);
      wsDown(hadSpeech ? "idle 15 s, saving cost; local voice wakes it" : "no speech 15 s after connect"); want = false;
    }
    delay(2);
  }
}
}  // namespace voice
