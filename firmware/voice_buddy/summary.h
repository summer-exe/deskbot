#pragma once
// Session transcript -> Grok Bot summary webhook. Turns are appended (voice task) into a PSRAM buffer; when the
// WebSocket closes, the session is handed to a low-priority core-1 task that POSTs it over HTTPS.
// URL and key come from secrets.h and are never logged.
#include <NetworkClientSecure.h>
#include <time.h>
#include "certs.h"
#include "secrets.h"

namespace summary {
#define SUM_CAP   (32 * 1024)          // session buffer cap; oldest turns dropped beyond this
#define SUM_SEP   '\x01'               // turn separator (control chars are escaped/removed in fragments, so never ambiguous)
static char *buf = nullptr; static size_t len = 0;
static uint32_t nTurns = 0, nGood = 0, dropped = 0, startMs = 0; static char started[40] = "";
static bool active = false;
struct Job { char *body; size_t len; uint32_t turns; };
static QueueHandle_t q = nullptr;

static void esc(String &o, const String &s) {   // JSON string escape; UTF-8 (Korean) passes through as-is
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t ch = (uint8_t)s[i];
    if (ch == '"' || ch == '\\') { o += '\\'; o += (char)ch; }
    else if (ch == '\n') o += "\\n"; else if (ch == '\r') o += "\\r"; else if (ch == '\t') o += "\\t";
    else if (ch < 0x20) { char u[8]; snprintf(u, sizeof(u), "\\u%04x", ch); o += u; }
    else o += (char)ch;
  }
}
static size_t cps(const String &s) { size_t n = 0; for (size_t i = 0; i < s.length(); i++) if (((uint8_t)s[i] & 0xC0) != 0x80) n++; return n; }

static void sessionStart() {
  if (!buf) buf = (char *)heap_caps_malloc(SUM_CAP + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  len = 0; nTurns = nGood = dropped = 0; startMs = millis(); active = true;
  time_t now = time(nullptr); struct tm tmv;
  if (now > 1700000000) { localtime_r(&now, &tmv); strftime(started, sizeof(started), "%Y-%m-%dT%H:%M:%S+09:00", &tmv); }
  else snprintf(started, sizeof(started), "uptime-%lus", (unsigned long)(millis() / 1000));
}

static void addTurn(const String &user, const String &mina) {
  if (!active || !buf) return;
  String f; f.reserve(user.length() + mina.length() + 48);
  f += "{\"user\":\""; esc(f, user); f += "\",\"mina\":\""; esc(f, mina); f += "\",\"t\":"; f += String((millis() - startMs) / 1000); f += "}";
  if (f.length() + 1 > SUM_CAP) return;                                   // single giant turn: skip
  while (len && len + f.length() + 1 > SUM_CAP) {                         // drop oldest turns
    char *s = (char *)memchr(buf, SUM_SEP, len);
    if (!s) { len = 0; break; }
    size_t cut = s - buf + 1; memmove(buf, buf + cut, len - cut); len -= cut; dropped++;
  }
  memcpy(buf + len, f.c_str(), f.length()); len += f.length(); buf[len++] = SUM_SEP;
  nTurns++; if (cps(user) >= 2) nGood++;
}

// called from wsDown (voice task): package the session and queue it; never blocks on network
static void sessionEnd() {
  if (!active) return; active = false;
  if (!nTurns) return;
  if (!nGood) { Serial.printf("summary: session skipped (%lu turns, all junk)\n", (unsigned long)nTurns); return; }
  String head = "{\"device\":\"desk-buddy\",\"session_seconds\":"; head += String((millis() - startMs) / 1000);
  head += ",\"started\":\""; head += started; head += "\",\"turns\":[";
  size_t bl = head.length() + len + 4;
  char *b = (char *)heap_caps_malloc(bl, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); if (!b) { Serial.println("summary: no memory"); return; }
  size_t o = 0; memcpy(b, head.c_str(), head.length()); o = head.length();
  for (size_t i = 0; i < len; i++) { char ch = buf[i]; if (ch == SUM_SEP) { if (i + 1 < len) b[o++] = ','; } else b[o++] = ch; }
  b[o++] = ']'; b[o++] = '}'; b[o] = 0;
  Job j = { b, o, nTurns - dropped };
  if (!q || xQueueSend(q, &j, 0) != pdTRUE) { free(b); Serial.println("summary: queue full, dropped"); return; }
  Serial.printf("summary: queued session (%lu turns, %u bytes%s)\n", (unsigned long)j.turns, (unsigned)o, dropped ? ", oldest dropped" : "");
}

static int postOnce(const char *body, size_t n) {
  String url = SUMMARY_URL_S; if (!url.startsWith("https://")) return -10;
  int hs = 8, ps = url.indexOf('/', hs); String host = url.substring(hs, ps < 0 ? url.length() : ps), path = ps < 0 ? "/" : url.substring(ps);
  int port = 443; int cp = host.indexOf(':'); if (cp > 0) { port = host.substring(cp + 1).toInt(); host = host.substring(0, cp); }
  NetworkClientSecure c; c.setCACert(WEBHOOK_ROOT_CA); c.setHandshakeTimeout(20); c.setTimeout(20);
  if (!c.connect(host.c_str(), port)) { char eb[80] = ""; int e = c.lastError(eb, sizeof(eb)); Serial.printf("summary: TLS connect failed (%d: %s)\n", e, eb); return -1; }
  String h; h.reserve(256);
  h += "POST "; h += path; h += " HTTP/1.1\r\nHost: "; h += host; h += "\r\nContent-Type: application/json; charset=utf-8\r\nAuthorization: Bearer ";
  h += SUMMARY_KEY_S; h += "\r\nConnection: close\r\nContent-Length: "; h += String((unsigned)n); h += "\r\n\r\n";
  c.write((const uint8_t *)h.c_str(), h.length());
  for (size_t i = 0; i < h.length(); i++) h[i] = 0;                       // wipe the copy holding the key
  url = ""; path = "";
  size_t off = 0; uint32_t t0 = millis();
  while (off < n && millis() - t0 < 20000) { int w = c.write((const uint8_t *)body + off, min((size_t)2048, n - off)); if (w > 0) off += w; else delay(5); }
  int status = -2; char line[64]; size_t k = 0; t0 = millis();
  while (millis() - t0 < 20000 && (c.connected() || c.available())) {
    if (!c.available()) { delay(10); continue; }
    int ch = c.read(); if (ch == '\n') { line[k] = 0; if (!strncmp(line, "HTTP/1.", 7)) status = atoi(line + 9); break; }
    if (ch != '\r' && k < sizeof(line) - 1) line[k++] = (char)ch;
  }
  c.stop(); return status;
}

static void task(void *) {
  Job j;
  for (;;) {
    if (xQueueReceive(q, &j, portMAX_DELAY) != pdTRUE) continue;
    int st = -3;
    for (int attempt = 1; attempt <= 2; attempt++) {
      if (WiFi.status() != WL_CONNECTED) { delay(3000); }
      st = postOnce(j.body, j.len);
      Serial.printf("summary: webhook POST %lu turns, %u bytes -> HTTP %d (attempt %d)\n", (unsigned long)j.turns, (unsigned)j.len, st, attempt);
      if (st >= 200 && st < 300) break;
      if (attempt == 1) delay(5000);
    }
    if (!(st >= 200 && st < 300)) Serial.printf("summary: dropped after retry (last HTTP %d)\n", st);
    free(j.body);
  }
}
static void begin() { q = xQueueCreate(4, sizeof(Job)); xTaskCreatePinnedToCore(task, "summary", 8192, nullptr, 1, nullptr, 1); }
}  // namespace summary
