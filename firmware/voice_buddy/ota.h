// Wi-Fi HTTP OTA + mDNS server (port 8080) for wireless firmware updates.
// Runs on core 1, prio 1 so it never starves audio (core 0, prio 6) or voice (core 1, prio 3).
#pragma once
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Update.h>
#include "audio.h"
#include "voice.h"

namespace ota {
static volatile bool inProgress = false;
static volatile bool started = false;
static bool uploadOk = false;
static String uploadErr;
static WebServer server(8080);

static void handleInfo() {
  String ip = WiFi.localIP().toString();
  String j = "{\"device\":\"" OTA_HOSTNAME "\",\"voice\":\"" XAI_VOICE "\",\"ip\":\"" + ip +
             "\",\"hostname\":\"" OTA_HOSTNAME ".local\",\"free_heap\":" + String(ESP.getFreeHeap()) + "}";
  server.send(200, "application/json", j);
}

static void handleUpdateDone() {
  if (uploadOk && !Update.hasError()) {
    Serial.println("ota: update succeeded, rebooting...");
    server.send(200, "text/plain", "OK, rebooting\n");
    delay(400);
    ESP.restart();
  } else {
    String msg = "OTA failed: " + (uploadErr.length() ? uploadErr : String(Update.errorString())) + "\n";
    Serial.print("ota: "); Serial.print(msg);
    inProgress = false;
    voice::otaBusy = false;
    server.send(500, "text/plain", msg);
  }
}

static void handleUpdateUpload() {
  HTTPUpload &up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    inProgress = true;
    voice::otaBusy = true;
    audio::uplinkEnabled = false;
    audio::flushPlay = true;
    uploadOk = false;
    uploadErr = "";
    Serial.printf("ota: upload start (%s)\n", up.filename.c_str());
    if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
      uploadErr = Update.errorString();
      Serial.printf("ota: Update.begin failed: %s\n", uploadErr.c_str());
    }
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (!uploadErr.length()) {
      if (Update.write(up.buf, up.currentSize) != up.currentSize) {
        uploadErr = Update.errorString();
        Serial.printf("ota: Update.write failed: %s\n", uploadErr.c_str());
      }
    }
  } else if (up.status == UPLOAD_FILE_END) {
    if (!uploadErr.length()) {
      if (Update.end(true)) {
        uploadOk = true;
        Serial.printf("ota: upload complete (%u bytes)\n", (unsigned)up.totalSize);
      } else {
        uploadErr = Update.errorString();
        Serial.printf("ota: Update.end failed: %s\n", uploadErr.c_str());
      }
    }
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    uploadOk = false;
    uploadErr = "aborted";
    inProgress = false;
    voice::otaBusy = false;
    Serial.println("ota: upload aborted");
  }
}

static void task(void *) {
  while (WiFi.status() != WL_CONNECTED) delay(250);
  if (MDNS.begin(OTA_HOSTNAME)) {
    MDNS.addService("http", "tcp", 8080);
    Serial.printf("ota: mDNS started (%s.local)\n", OTA_HOSTNAME);
  } else {
    Serial.println("ota: mDNS failed (IP access still works)");
  }
  server.on("/info", HTTP_GET, handleInfo);
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.begin();
  started = true;
  Serial.printf("ota: HTTP server listening on http://%s.local:8080 (ip=%s)\n",
                OTA_HOSTNAME, WiFi.localIP().toString().c_str());
  for (;;) {
    server.handleClient();
    delay(inProgress ? 1 : 10);
  }
}
}  // namespace ota
