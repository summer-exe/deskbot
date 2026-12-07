// Single-producer / single-consumer byte ring in PSRAM.
#pragma once
#include <Arduino.h>
#include <atomic>
struct Ring {
  uint8_t *buf = nullptr; size_t cap = 0;
  std::atomic<size_t> w{0}, r{0};   // monotonically increasing byte counters
  bool init(size_t n) { buf = (uint8_t *)heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); cap = n; return buf != nullptr; }
  size_t used() const { return w.load() - r.load(); }
  size_t space() const { return cap - used(); }
  size_t write(const uint8_t *d, size_t n) {          // producer only; returns bytes written
    size_t s = space(); if (n > s) n = s;
    size_t wi = w.load() % cap, a = min(n, cap - wi);
    memcpy(buf + wi, d, a); if (n > a) memcpy(buf, d + a, n - a);
    w.store(w.load() + n); return n;
  }
  size_t read(uint8_t *d, size_t n) {                 // consumer only
    size_t u = used(); if (n > u) n = u;
    size_t ri = r.load() % cap, a = min(n, cap - ri);
    memcpy(d, buf + ri, a); if (n > a) memcpy(d + a, buf, n - a);
    r.store(r.load() + n); return n;
  }
  void skip(size_t n) { size_t u = used(); if (n > u) n = u; r.store(r.load() + n); }   // consumer only
};
