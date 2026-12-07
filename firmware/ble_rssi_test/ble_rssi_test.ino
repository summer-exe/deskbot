// BLE RSSI distance test for two desk buddy boards.
// Flash the SAME sketch to both boards. Each one advertises and scans.
// Serial 115200 on the board plugged into the Mac:
//   live line every scan: peer, rssi now, median of last 15
//   type 5 / 10 / 20 (or any cm number) + Enter -> collects 40 samples,
//   prints median, p10, p90, min, max for that distance. Type "all" for a table.
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertising.h>
#include <algorithm>
#include <vector>

static const char *PREFIX = "BUDDY-RSSI-";
static const int WIN = 15;
static const int SAMPLES = 40;

std::vector<int> recent;
std::vector<int> batch;
int batchCm = -1;
struct Result { int cm, n, med, p10, p90, mn, mx; };
std::vector<Result> results;
BLEScan *scan;

static int pct(std::vector<int> v, int p) {
  std::sort(v.begin(), v.end());
  return v[(v.size() - 1) * p / 100];
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  uint64_t mac = ESP.getEfuseMac();
  char name[32];
  snprintf(name, sizeof(name), "%s%04X", PREFIX, (uint16_t)(mac >> 32));
  BLEDevice::init(name);
  BLEDevice::setPower(ESP_PWR_LVL_P9);           // fixed TX power so runs are comparable
  BLEAdvertising *adv = BLEDevice::getAdvertising();
  BLEAdvertisementData d;
  d.setName(name);
  adv->setAdvertisementData(d);
  adv->setMinInterval(0x20);                     // 20 ms: lots of packets
  adv->setMaxInterval(0x40);
  adv->start();
  scan = BLEDevice::getScan();
  scan->setActiveScan(false);
  scan->setInterval(100);
  scan->setWindow(99);
  Serial.printf("\n%s started. Put the other board at a distance and type 5, 10 or 20.\n", name);
}

void handleSerial() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      line.trim();
      if (line == "all") {
        Serial.println("\ncm | n | median | p10 | p90 | min | max (dBm)");
        for (auto &r : results)
          Serial.printf("%3d | %2d | %4d | %4d | %4d | %4d | %4d\n", r.cm, r.n, r.med, r.p10, r.p90, r.mn, r.mx);
      } else if (line.length() && line.toInt() > 0) {
        batchCm = line.toInt();
        batch.clear();
        Serial.printf("Collecting %d samples at %d cm. Don't touch the boards...\n", SAMPLES, batchCm);
      }
      line = "";
    } else line += c;
  }
}

void loop() {
  handleSerial();
  BLEScanResults *res = scan->start(1, false);   // 1 s scan
  for (int i = 0; i < res->getCount(); i++) {
    BLEAdvertisedDevice dev = res->getDevice(i);
    if (!dev.haveName() || !dev.getName().startsWith(PREFIX)) continue;
    int rssi = dev.getRSSI();
    recent.push_back(rssi);
    if ((int)recent.size() > WIN) recent.erase(recent.begin());
    Serial.printf("peer %s  rssi %4d  median15 %4d\n", dev.getName().c_str(), rssi, pct(recent, 50));
    if (batchCm > 0) {
      batch.push_back(rssi);
      if ((int)batch.size() >= SAMPLES) {
        Result r{batchCm, (int)batch.size(), pct(batch, 50), pct(batch, 10), pct(batch, 90),
                 *std::min_element(batch.begin(), batch.end()), *std::max_element(batch.begin(), batch.end())};
        results.push_back(r);
        Serial.printf(">>> %d cm: median %d, p10 %d, p90 %d, min %d, max %d dBm\n",
                      r.cm, r.med, r.p10, r.p90, r.mn, r.mx);
        batchCm = -1;
      }
    }
  }
  scan->clearResults();
}
