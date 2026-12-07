// Minimal RFC 6455 WebSocket client over TLS (NetworkClientSecure). Single task use only.
#pragma once
#include <NetworkClientSecure.h>
#include "mbedtls/base64.h"

struct WsClient {
  NetworkClientSecure c;
  bool open = false;
  int httpStatus = 0;
  uint8_t *txbuf = nullptr; size_t txcap = 0;

  bool readExact(uint8_t *d, size_t n, uint32_t toMs = 4000) {
    size_t got = 0; uint32_t t0 = millis(); uint32_t spins = 0;
    while (got < n) {
      int a = c.available();
      if (a > 0) { int r = c.read(d + got, n - got); if (r > 0) { got += r; t0 = millis(); continue; } }
      if (millis() - t0 > toMs) return false;
      if (++spins % 64 == 0 && !c.connected()) return false;   // connected() is not free: check it every ~64 ms, not every 1 ms
      delay(1);
    }
    return true;
  }
  bool readLine(char *b, size_t cap, uint32_t toMs = 8000) {
    size_t n = 0; uint32_t t0 = millis();
    while (millis() - t0 < toMs) {
      if (c.available()) { char ch = c.read(); if (ch == '\n') { b[n] = 0; if (n && b[n - 1] == '\r') b[n - 1] = 0; return true; } if (n + 1 < cap) b[n++] = ch; }
      else if (!c.connected()) return false; else delay(1);
    }
    return false;
  }
  // bearer is never logged. Returns true on HTTP 101.
  bool connect(const char *host, const char *path, const char *bearer, const char *ca) {
    open = false; httpStatus = 0;
    c.stop(); c.setCACert(ca); c.setHandshakeTimeout(15); c.setTimeout(8);
    if (!c.connect(host, 443)) return false;
    uint8_t rnd[16]; for (int i = 0; i < 16; i++) rnd[i] = esp_random();
    unsigned char key[32]; size_t kl = 0; mbedtls_base64_encode(key, sizeof(key), &kl, rnd, 16); key[kl] = 0;
    String req; req.reserve(512);
    req += "GET "; req += path; req += " HTTP/1.1\r\nHost: "; req += host;
    req += "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: "; req += (const char *)key;
    req += "\r\nAuthorization: Bearer "; req += bearer; req += "\r\n\r\n";
    c.write((const uint8_t *)req.c_str(), req.length());
    for (size_t i = 0; i < req.length(); i++) req[i] = 0;   // wipe the copy holding the key
    char line[256];
    if (!readLine(line, sizeof(line))) { c.stop(); return false; }
    if (strncmp(line, "HTTP/1.1 ", 9) == 0) httpStatus = atoi(line + 9);
    while (readLine(line, sizeof(line)) && line[0]) {}      // drain headers
    if (httpStatus != 101) { c.stop(); return false; }
    open = true; return true;
  }
  bool sendFrame(uint8_t op, const uint8_t *d, size_t n) {
    if (!open) return false;
    size_t need = n + 14;
    if (need > txcap) { free(txbuf); txcap = need + 1024; txbuf = (uint8_t *)heap_caps_malloc(txcap, MALLOC_CAP_8BIT); if (!txbuf) { txcap = 0; return false; } }
    size_t h = 0; txbuf[h++] = 0x80 | op;
    if (n < 126) txbuf[h++] = 0x80 | n;
    else if (n < 65536) { txbuf[h++] = 0x80 | 126; txbuf[h++] = n >> 8; txbuf[h++] = n & 0xff; }
    else { txbuf[h++] = 0x80 | 127; for (int i = 7; i >= 0; i--) txbuf[h++] = (i >= 4) ? 0 : (n >> (8 * i)) & 0xff; }
    uint32_t m = esp_random(); uint8_t mk[4] = { (uint8_t)m, (uint8_t)(m >> 8), (uint8_t)(m >> 16), (uint8_t)(m >> 24) };
    memcpy(txbuf + h, mk, 4); h += 4;
    for (size_t i = 0; i < n; i++) txbuf[h + i] = d[i] ^ mk[i & 3];
    size_t tot = h + n, off = 0; uint32_t t0 = millis();
    while (off < tot) {
      int w = c.write(txbuf + off, tot - off);
      if (w > 0) { off += w; continue; }
      if (!c.connected() || millis() - t0 > 5000) { open = false; return false; }
      delay(1);
    }
    return true;
  }
  bool sendText(const char *s, size_t n) { return sendFrame(0x1, (const uint8_t *)s, n); }
  bool sendBinary(const uint8_t *d, size_t n) { return sendFrame(0x2, d, n); }
  void close() { if (open) { uint8_t b[2] = { 0x03, 0xE8 }; sendFrame(0x8, b, 2); } open = false; c.stop(); }
};
