#pragma once
// Mina work-status feed: long-lived HTTPS JSON stream from ntfy.sh/<topic>/json on its own low-priority task (core 1, prio 1,
// below audio's 6), so it never takes time from audio. Only parses and publishes state; drawing happens in loop().
// The topic comes from ntfy_topic.h (generated from ntfy_topic.txt) and is never logged.
#include <NetworkClientSecure.h>
#if ENABLE_NTFY
#include "ntfy_topic.h"
#endif

namespace work {
enum WState : uint8_t { W_NONE, W_THINKING, W_TYPING, W_WAIT, W_DONE, W_IDLE };
static const char *W_NAME[] = { "none", "thinking", "typing", "wait", "done", "idle" };
static portMUX_TYPE wmux = portMUX_INITIALIZER_UNLOCKED;
static WState wstate = W_NONE; static char wtext[128] = ""; static uint32_t wseq = 0, wAt = 0;
static volatile bool streamUp = false; static volatile uint32_t rxMsgs = 0, reconnects = 0;

struct Snap { WState st; char text[128]; uint32_t seq, at; };
static Snap snapshot() { Snap s; portENTER_CRITICAL(&wmux); s.st = wstate; memcpy(s.text, wtext, sizeof(wtext)); s.seq = wseq; s.at = wAt; portEXIT_CRITICAL(&wmux); return s; }
static void clearIfSeq(uint32_t seq) { portENTER_CRITICAL(&wmux); if (wseq == seq) { wstate = W_NONE; wtext[0] = 0; wseq++; } portEXIT_CRITICAL(&wmux); }

static bool apply(const String &st, const String &tx) {
  WState s = W_NONE;
  if (st == "thinking") s = W_THINKING; else if (st == "typing") s = W_TYPING; else if (st == "wait") s = W_WAIT;
  else if (st == "done") s = W_DONE; else if (st == "idle") s = W_IDLE; else return false;
  portENTER_CRITICAL(&wmux); wstate = s; strlcpy(wtext, tx.c_str(), sizeof(wtext)); wseq++; wAt = millis(); portEXIT_CRITICAL(&wmux);
  rxMsgs++;
  Serial.printf("work: received state=%s text_len=%u\n", W_NAME[s], (unsigned)tx.length());
  return true;
}

// one ntfy JSON line: {"id":..,"event":"message",...,"message":"{\"state\":\"typing\",\"text\":\"...\"}"}
static void handleLine(const char *ln) {
  String ev; if (!voice::jstr(ln, "event", ev) || ev != "message") return;
  const char *m = strstr(ln, "\"message\":\""); if (!m) return;
  String body; if (!voice::jstr(ln, "message", body, m)) return;
  String st, tx; voice::jstr(body.c_str(), "state", st); voice::jstr(body.c_str(), "text", tx);
  if (!st.length()) { Serial.println("work: message without state ignored"); return; }
  apply(st, tx);
}

#if ENABLE_NTFY   // direct ntfy.sh client: core 1, prio 1, one persistent stream, backoff 10 s -> 120 s
static volatile int lastErr = 0;
static void task(void *) {
  NetworkClientSecure c; uint32_t backoff = 10000;
  static char line[2048];
  c.setCACert(NTFY_ROOT_CA);               // explicit anchors: ISRG Root X2 + X1 (chain ntfy.sh <- YE1 <- Root YE <- X2)
  c.setHandshakeTimeout(20);
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) { delay(2000); continue; }
    uint32_t heapIn = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), blkIn = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    uint32_t t0 = millis();
    if (!c.connect("ntfy.sh", 443)) {
      char eb[96] = ""; int ec = c.lastError(eb, sizeof(eb)); lastErr = ec;
      Serial.printf("work: ntfy connect failed after %lu ms: mbedtls -0x%04X (%s) | before: int free %u blk %u | now: int free %u blk %u psram %u | ws %s | retry in %lu s\n",
                    (unsigned long)(millis() - t0), (unsigned)(-ec), eb, (unsigned)heapIn, (unsigned)blkIn,
                    (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                    (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), voice::wsOpen ? "open" : "closed", (unsigned long)(backoff / 1000));
      c.stop(); delay(backoff); backoff = min<uint32_t>(backoff * 2, 120000); continue; }
    Serial.printf("work: ntfy TLS up in %lu ms (int free %u -> %u)\n", (unsigned long)(millis() - t0), (unsigned)heapIn, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    // HTTP/1.0 => no chunked encoding: one JSON object per line until the server closes
    String req = String("GET /") + NTFY_TOPIC + "/json HTTP/1.0\r\nHost: ntfy.sh\r\nUser-Agent: mina-desk-buddy\r\nAccept: application/x-ndjson\r\n\r\n";
    c.print(req);
    for (size_t i = 0; i < req.length(); i++) req[i] = 0;   // topic not kept around
    size_t n = 0; bool headers = true; int status = 0; uint32_t last = millis(), upAt = 0;
    while (c.connected() || c.available()) {
      int a = c.available();
      if (a <= 0) { if (millis() - last > 100000) { Serial.println("work: ntfy stream silent 100 s, reconnecting"); break; } delay(50); continue; }
      while (a-- > 0) {
        int ch = c.read(); if (ch < 0) break; last = millis();
        if (ch == '\r') continue;
        if (ch != '\n') { if (n < sizeof(line) - 1) line[n++] = (char)ch; continue; }
        line[n] = 0;
        if (headers) {
          if (!status && !strncmp(line, "HTTP/1.", 7)) status = atoi(line + 9);
          if (n == 0) { headers = false;
            if (status == 200) { streamUp = true; upAt = millis(); Serial.printf("work: ntfy stream up (int free %u)\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL)); }
            else { Serial.printf("work: ntfy HTTP %d\n", status); break; } }
        } else if (n) handleLine(line);
        n = 0;
      }
      if (headers && status && status != 200) break;
    }
    if (streamUp && millis() - upAt > 60000) backoff = 10000;   // healthy stream: reset backoff
    streamUp = false; c.stop(); reconnects++;
    Serial.printf("work: ntfy stream dropped, reconnect in %lu s\n", (unsigned long)(backoff / 1000));
    delay(backoff); backoff = min<uint32_t>(backoff * 2, 120000);
  }
}
#endif
}  // namespace work
