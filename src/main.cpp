#include <Arduino.h>
#include "camera_handler.h"
#include "button_handler.h"
#include "led_handler.h"
#include "ble_handler.h"

#define BLE_SCAN_DURATION_SEC 10
#define HUE_BULB_ADDRESS "d9:29:91:4d:12:89"  // "Hue color lamp" -- address changed after
                                              // factory reset (BLE random address), re-scanned
#define HUE_FADE_DURATION_MS 300  // white -> measured-color transition length -- short
                                  // enough to not read as a delay, long enough to not
                                  // be a hard cut (was 2000ms; that read as way too slow)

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
  // Bulb goes white in step with the physical illumination LED -- on every
  // trigger, regardless of whatever color it was showing from a previous
  // scan (this call turns it on fresh each time, so there's no stale state
  // to reset). Reuses the persistent BLE connection (see
  // warmUpHueConnection() in setup()), so this is normally just a couple of
  // quick writes -- not a fresh connect -- and shouldn't noticeably lag the
  // physical LED. Still blocks briefly either way, but the release ISR
  // above cuts the physical LED instantly regardless of this call's timing.
  setHueBulbWhite(HUE_BULB_ADDRESS);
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
  // fading the bulb over BLE takes a couple seconds. That delay must never
  // hold the illumination LED on.
  ledOff();

  uint8_t bulbR = (uint8_t)constrain(avg.r + 0.5f, 0.0f, 255.0f);
  uint8_t bulbG = (uint8_t)constrain(avg.g + 0.5f, 0.0f, 255.0f);
  uint8_t bulbB = (uint8_t)constrain(avg.b + 0.5f, 0.0f, 255.0f);
  // Gradual, not instant -- the bulb is white from the setHueBulbWhite()
  // call above; fade it over to the measured color instead of snapping.
  fadeHueBulbToColor(HUE_BULB_ADDRESS, bulbR, bulbG, bulbB, HUE_FADE_DURATION_MS);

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
  // Pre-establish the Hue connection now rather than paying its ~1-2s
  // connect handshake on the first button press -- every Hue call after
  // this reuses the same open link (see ble_handler.cpp's g_hueClient).
  warmUpHueConnection(HUE_BULB_ADDRESS);
  // Camera is left off until a capture is requested (see loop()) to avoid
  // continuously running/heating the sensor between shots.
  Serial.println("Ready. Send 'c' to capture, 'a' to analyze center color "
                  "(also sets the Hue bulb white, then fades it to the "
                  "measured color), 'b' to BLE scan, 'd' to discover the "
                  "Hue bulb's services, 'h' to set the Hue bulb to red.");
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
