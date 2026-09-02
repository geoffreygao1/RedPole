#include <Arduino.h>
#include "camera_handler.h"
#include "button_handler.h"
#include "led_handler.h"

#define BUTTON_PIN 1        // D0
#define BUTTON_DEBOUNCE_MS 30
#define BUTTON_COOLDOWN_MS 2000

TriggerButton triggerButton(BUTTON_PIN, BUTTON_DEBOUNCE_MS);
unsigned long cooldownUntil = 0;

enum CaptureOutcome { CAPTURE_DONE, CAPTURE_CANCELLED };

bool buttonStillHeld() {
  return triggerButton.isPressed();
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

  ledOff();
  return CAPTURE_DONE;
}

void setup() {
  Serial.begin(115200);
  while (!Serial);
  delay(1000);
  initLed();
  triggerButton.begin();
  // Camera is left off until a capture is requested (see loop()) to avoid
  // continuously running/heating the sensor between shots.
  Serial.println("Ready. Send 'c' to capture, 'a' to analyze center color.");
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
