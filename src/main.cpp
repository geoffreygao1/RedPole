#include <Arduino.h>
#include "camera_handler.h"

void setup() {
  Serial.begin(115200);
  while (!Serial);
  delay(1000);
  // Camera is left off until a capture is requested (see loop()) to avoid
  // continuously running/heating the sensor between shots.
  Serial.println("Ready. Send 'c' to capture.");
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
    }
  }
}
