#include <Arduino.h>
#include "camera_handler.h"
#include "button_handler.h"
#include "led_handler.h"
#include "ble_handler.h"

#define BLE_SCAN_DURATION_SEC 10
#define HUE_BULB_ADDRESS "d9:29:91:4d:12:89"  // "Hue color lamp" -- address changed after
                                              // factory reset (BLE random address), re-scanned

#define BUTTON_PIN 1        // D0
#define BUTTON_DEBOUNCE_MS 30
#define BUTTON_COOLDOWN_MS 2000

TriggerButton triggerButton(BUTTON_PIN, BUTTON_DEBOUNCE_MS);
unsigned long cooldownUntil = 0;

enum CaptureOutcome { CAPTURE_DONE, CAPTURE_CANCELLED };

bool buttonStillHeld() {
  // A direct, fresh pin read -- not the cached isPressed() -- since this is
  // called mid-capture where update() isn't running to keep that cache
  // current. See TriggerButton::isPhysicallyPressed() for why.
  return triggerButton.isPhysicallyPressed();
}

// Fires the instant the button releases (RISING edge -- INPUT_PULLUP means
// released = HIGH), completely independent of whatever the main loop is
// doing. This is what actually makes "turn the light off on release"
// immediate: the checkStillActive() checks in runFullCaptureWithIllumination
// are only polled *between* capture stages, so a release in the middle of a
// multi-second blocking capture call wouldn't be noticed until that stage
// finishes on its own. An interrupt is the only way to react during a
// blocking call -- it preempts everything, including camera library code.
// It only cuts the LED; it does not (and cannot) abort the in-flight camera
// call itself, or touch Serial -- both are unsafe/unpredictable from an ISR.
void IRAM_ATTR onButtonReleaseISR() {
  ledOff();
}

void runDebugCaptureWithIllumination() {
  ledOn();
  initCamera();
  capturePhotoToRAM();
  sendPhotoBase64();
  deinitCamera();
  ledOff();
}

CaptureOutcome runFullCaptureWithIllumination(bool (*checkStillActive)()) {
  ledOn();
  if (checkStillActive && !checkStillActive()) {
    ledOff();
    Serial.println("Cancelled (released before capture)");
    return CAPTURE_CANCELLED;
  }

  initCamera();
  capturePhotoToRAM();
  sendPhotoBase64();
  deinitCamera();

  if (checkStillActive && !checkStillActive()) {
    ledOff();
    Serial.println("Cancelled (released after debug capture)");
    return CAPTURE_CANCELLED;
  }

  initCameraAnalysis();
  RgbAverage avg = captureAndAnalyzeCenterColor(ANALYSIS_ROI_RADIUS_FRACTION);
  Serial.printf(
      "Center RGB: R=%.1f (min=%u max=%u) G=%.1f (min=%u max=%u) "
      "B=%.1f (min=%u max=%u) (n=%u px)\n",
      avg.r, avg.rMin, avg.rMax,
      avg.g, avg.gMin, avg.gMax,
      avg.b, avg.bMin, avg.bMax,
      avg.sampleCount);
  deinitCamera();

  // Illumination off first -- the button-release ISR already guarantees
  // this happens immediately on release, but the debug/analyze paths
  // (serial 'a', or a completed button press) reach here on their own, and
  // sending the color to the bulb over BLE takes a second or more. That
  // delay must never hold the illumination LED on.
  ledOff();

  uint8_t bulbR = (uint8_t)constrain(avg.r + 0.5f, 0.0f, 255.0f);
  uint8_t bulbG = (uint8_t)constrain(avg.g + 0.5f, 0.0f, 255.0f);
  uint8_t bulbB = (uint8_t)constrain(avg.b + 0.5f, 0.0f, 255.0f);
  setHueBulbColor(HUE_BULB_ADDRESS, bulbR, bulbG, bulbB);

  return CAPTURE_DONE;
}

void setup() {
  Serial.begin(115200);
  while (!Serial);
  delay(1000);
  initLed();
  triggerButton.begin();
  attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), onButtonReleaseISR, RISING);
  initBle();
  // Camera is left off until a capture is requested (see loop()) to avoid
  // continuously running/heating the sensor between shots.
  Serial.println("Ready. Send 'c' to capture, 'a' to analyze center color "
                  "(also pushes the measured color to the Hue bulb), "
                  "'b' to BLE scan, 'd' to discover the Hue bulb's services, "
                  "'h' to set the Hue bulb to red.");
}

void loop() {
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();
    cmd.toLowerCase();
    if (cmd == "c") {
      runDebugCaptureWithIllumination();
    } else if (cmd == "a") {
      runFullCaptureWithIllumination(nullptr);
    } else if (cmd == "b") {
      scanForBleDevices(BLE_SCAN_DURATION_SEC);
    } else if (cmd == "d") {
      connectAndDiscoverServices(HUE_BULB_ADDRESS);
    } else if (cmd == "h") {
      setHueBulbColor(HUE_BULB_ADDRESS, 255, 0, 0);  // pure red -- easy to eyeball
    } else if (cmd == "o") {
      setHueBulbPower(HUE_BULB_ADDRESS, false);
    } else if (cmd == "l") {
      setHueBulbBrightness(HUE_BULB_ADDRESS, 0x05);  // ~2%, forum-documented value
    } else if (cmd == "f") {
      setHueBulbBrightness(HUE_BULB_ADDRESS, 0xfe);  // 100%, forum-documented value
    }
  }

  triggerButton.update();
  bool inCooldown = millis() < cooldownUntil;
  bool pressed = triggerButton.wasPressed();
  if (!inCooldown && pressed) {
    runFullCaptureWithIllumination(buttonStillHeld);
    cooldownUntil = millis() + BUTTON_COOLDOWN_MS;
  }
}
