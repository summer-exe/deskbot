// ===== servo_ctl.h : PCA9685 ch0/ch1 voice servo control for voice_buddy (Arduino-ESP32) =====
// I2C ADDRESS NOTE: PCA9685 default 0x40 collides with the board's ES7210 mic ADC (0x40).
// This code refuses to drive a PCA at 0x40; bridge the A0 pad -> 0x41 (searches 0x41..0x47).
// Assumed: PCA SDA->GPIO15, SCL->GPIO14 (same bus as ES8311/ES7210), VCC 3.3V, V+ from 5V boost.
// No movement at boot: PCA outputs reset to full-OFF and nothing is driven until a command arrives.
// Voice: "모터 0번 움직여봐" / "모터 1번 움직여봐" -> move_servo(channel) -> wiggle within +/-30 deg.
#pragma once
#include <Arduino.h>
#include <Wire.h>

#define SERVO_CENTER_US   1500
#define SERVO_US_PER_DEG  10        // nominal (MG90S-class); verify on your servo
#define SERVO_MAX_DEG     30        // hard limit: +/-30 deg from center
#define SERVO_MIN_US (SERVO_CENTER_US - SERVO_MAX_DEG * SERVO_US_PER_DEG)   // 1200
#define SERVO_MAX_US (SERVO_CENTER_US + SERVO_MAX_DEG * SERVO_US_PER_DEG)   // 1800

struct ServoCmd { uint8_t ch; uint8_t action; int8_t deg; };  // action: 0 wiggle, 1 center, 2 angle
static uint8_t       pcaAddr = 0;      // 0 = not found / not safe to drive
static QueueHandle_t servoQ  = nullptr;

static bool i2cPing(uint8_t a) { Wire.beginTransmission(a); return Wire.endTransmission() == 0; }

static void pcaWrite(uint8_t reg, uint8_t v) {
  Wire.beginTransmission(pcaAddr); Wire.write(reg); Wire.write(v); Wire.endTransmission();
}

static int pcaRead(uint8_t addr, uint8_t reg) {
  Wire.beginTransmission(addr); Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return -1;
  if (Wire.requestFrom((int)addr, 1) != 1) return -1;
  return Wire.read();
}

static int degToUs(int deg) {
  deg = constrain(deg, -SERVO_MAX_DEG, SERVO_MAX_DEG);
  return constrain(SERVO_CENTER_US + deg * SERVO_US_PER_DEG, SERVO_MIN_US, SERVO_MAX_US);
}

// us = 0 -> full OFF (servo released, no holding current)
static void pcaSetUs(uint8_t ch, int us) {
  uint16_t off = us ? (uint16_t)((uint32_t)us * 4096UL / 20000UL) : 0;
  Wire.beginTransmission(pcaAddr);
  Wire.write(0x06 + 4 * ch);           // LEDn_ON_L
  Wire.write(0); Wire.write(0);        // ON = 0
  if (us) { Wire.write(off & 0xFF); Wire.write(off >> 8); }
  else    { Wire.write(0);          Wire.write(0x10); }   // FULL_OFF bit
  Wire.endTransmission();
}

static void servoTask(void*) {
  ServoCmd c;
  for (;;) {
    if (xQueueReceive(servoQ, &c, portMAX_DELAY) != pdTRUE) continue;
    if (c.action == 0) {                               // wiggle: 0 -> +25 -> -25 -> 0
      const int seq[] = {0, 25, -25, 0};
      for (int d : seq) { pcaSetUs(c.ch, degToUs(d)); vTaskDelay(pdMS_TO_TICKS(400)); }
    } else {
      pcaSetUs(c.ch, degToUs(c.action == 1 ? 0 : c.deg));
      vTaskDelay(pdMS_TO_TICKS(500));
    }
    pcaSetUs(c.ch, 0);                                 // release after every move
    Serial.printf("[servo] ch%u done\n", c.ch);
  }
}

// Call once in setup(), AFTER the codec init has started Wire on SDA15/SCL14.
bool servoBegin() {
  Serial.print("[i2c] found:");
  for (uint8_t a = 1; a < 127; a++) if (i2cPing(a)) Serial.printf(" 0x%02X", a);
  Serial.println();

  bool allCall = i2cPing(0x70);                        // every PCA9685 answers 0x70 by default
  for (uint8_t a = 0x41; a <= 0x47; a++) {
    int m1 = pcaRead(a, 0x00);
    if (m1 >= 0 && (m1 & 0x10)) { pcaAddr = a; break; } // MODE1 SLEEP bit set after power-up
  }
  if (!pcaAddr) {
    Serial.println(allCall
      ? "[servo] PCA9685 seen (0x70) but likely at 0x40 = ES7210 conflict. Bridge A0 -> 0x41. Not driving."
      : "[servo] No PCA9685 on SDA15/SCL14.");
    return false;
  }
  pcaWrite(0x00, 0x10);                 // MODE1: sleep
  pcaWrite(0xFE, 121);                  // PRE_SCALE: 25MHz/(4096*50Hz)-1 = 121
  pcaWrite(0x00, 0x20);                 // wake, auto-increment
  delay(1);
  pcaWrite(0x00, 0xA0);                 // restart + auto-increment
  pcaWrite(0x01, 0x04);                 // MODE2: totem-pole outputs
  servoQ = xQueueCreate(4, sizeof(ServoCmd));
  xTaskCreatePinnedToCore(servoTask, "servo", 3072, nullptr, 1, nullptr, 1);  // core 1, low prio
  Serial.printf("[servo] PCA9685 at 0x%02X, 50 Hz, limits %d..%d us\n", pcaAddr, SERVO_MIN_US, SERVO_MAX_US);
  return true;
}

static int jsonInt(const String& s, const char* key, int dflt) {
  int i = s.indexOf(String("\"") + key + "\"");
  if (i < 0) return dflt;
  i = s.indexOf(':', i); if (i < 0) return dflt;
  while (++i < (int)s.length() && s[i] == ' ');
  return s.substring(i).toInt();
}

bool servoQueue(uint8_t ch, uint8_t action, int deg) {
  if (!pcaAddr || ch > 1) return false;
  ServoCmd c{ch, action, (int8_t)constrain(deg, -SERVO_MAX_DEG, SERVO_MAX_DEG)};
  return xQueueSend(servoQ, &c, 0) == pdTRUE;
}

// Returns the function_call_output string for Grok Voice.
String servoHandleCall(const String& args) {
  if (!pcaAddr) return "{\"ok\":false,\"error\":\"PCA9685 not available (0x40 conflict or not wired)\"}";
  int ch = jsonInt(args, "channel", -1);
  if (ch != 0 && ch != 1) return "{\"ok\":false,\"error\":\"channel must be 0 or 1\"}";
  uint8_t action = args.indexOf("center") >= 0 ? 1 : args.indexOf("angle") >= 0 ? 2 : 0;
  int deg = jsonInt(args, "angle_deg", 0);
  bool ok = servoQueue(ch, action, deg);
  return ok ? "{\"ok\":true,\"channel\":" + String(ch) + "}" : "{\"ok\":false,\"error\":\"busy\"}";
}

// Add this object to the "tools" array in session.update:
static const char* SERVO_TOOL_JSON = R"JSON(
{"type":"function","name":"move_servo",
 "description":"Move one of the desk buddy's servo motors. Use when the user says e.g. '모터 0번 움직여봐', '모터 1번 움직여봐', 'move motor 0'. Default action is wiggle.",
 "parameters":{"type":"object","properties":{
   "channel":{"type":"integer","enum":[0,1]},
   "action":{"type":"string","enum":["wiggle","center","angle"]},
   "angle_deg":{"type":"integer","minimum":-30,"maximum":30}},
  "required":["channel"]}}
)JSON";

/* ---------- integration (voice_buddy.ino / voice.h) ----------
 1) setup():            servoBegin();
 2) session.update:     add SERVO_TOOL_JSON to "tools"; add to instructions:
                        "When the user asks to move motor 0 or 1 (Korean or English), call move_servo. Confirm in one short sentence."
 3) onFunctionCall(name, call_id, args):
      if (name == "move_servo") {
        String out = servoHandleCall(args);
        // send {"type":"conversation.item.create","item":{"type":"function_call_output","call_id":"<call_id>","output":<out as JSON string>}}
        // then {"type":"response.create"}
      }
 4) Free serial test (no voice session), in loop():
      if (line == "s0") servoQueue(0, 0, 0);
      if (line == "s1") servoQueue(1, 0, 0);
--------------------------------------------------------------- */
