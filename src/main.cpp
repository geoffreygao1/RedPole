#include <Arduino.h>
#include "camera_handler.h"

void setup() {
  Serial.begin(115200);
  while (!Serial);
  delay(1000);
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
      initCamera();
      capturePhotoToRAM();
      sendPhotoBase64();
      deinitCamera();
    } else if (cmd == "a") {
      // Debug image first (same as 'c'), so the computed average below can
      // be visually cross-checked against what the frame actually looked
      // like -- this is not part of the final untethered product's flow,
      // just a way to validate the analysis while a computer is attached.
      initCamera();
      capturePhotoToRAM();
      sendPhotoBase64();
      deinitCamera();

      // Raw-pixel capture + on-device center-color average -- this is the
      // path the final untethered product actually runs (no serial/host
      // required; here it's reported over serial for validation).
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
    }
  }
}
