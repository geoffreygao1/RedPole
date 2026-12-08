#include <Arduino.h>
#include "camera_handler.h"
#include "button_handler.h"
#include "led_handler.h"
#include "ble_handler.h"
#include "color_bias.h"
#include "hue_bridge.h"
#include "hue_commands.h"

// The Hue bulb (BLE, no bridge) shows the measured color. Its random BLE
// address changes after a factory reset -- 'b' scans to find the new one.
#define HUE_BULB_ADDRESS "d9:29:91:4d:12:89"
#define HUE_FADE_DURATION_MS 300  // white -> measured color, in xy space (see ble_handler)
#define BLE_SCAN_DURATION_SEC 10

// loop() runs the Hue HTTPS calls, and a TLS handshake overflows the default
// 8 KB loop-task stack (the board crashed in mbedtls_sha512_update during
// 'hue pair'). 16 KB leaves room.
SET_LOOP_TASK_STACK_SIZE(16 * 1024);

#define BUTTON_PIN 3        // D2
#define BUTTON_DEBOUNCE_MS 30
#define BUTTON_COOLDOWN_MS 2000

TriggerButton triggerButton(BUTTON_PIN, BUTTON_DEBOUNCE_MS);
unsigned long cooldownUntil = 0;

enum CaptureOutcome { CAPTURE_DONE, CAPTURE_CANCELLED };

// Set by the release ISR. Cleared when a button capture starts, so it means
// "released at some point during this capture" -- a release-and-press-again
// mid-capture still counts, since the ISR cut the LED at the release.
volatile bool g_releasedDuringCapture = false;

bool buttonStillHeld() {
  // A direct, fresh pin read -- not the cached isPressed() -- since this is
  // called mid-capture where update() isn't running to keep that cache
  // current. See TriggerButton::isPhysicallyPressed() for why.
  return !g_releasedDuringCapture && triggerButton.isPhysicallyPressed();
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
  g_releasedDuringCapture = true;
}

void runDebugCaptureWithIllumination() {
  ledOn();
  initCamera();
  capturePhotoToRAM();
  sendPhotoBase64();
  deinitCamera();
  ledOff();
}

// 'v' (the viewer's capture): debug image plus the color analysis, like a
// button capture but without the bulb or cancel checks. The LED is
// on for the whole of it and off at the end; none of these calls can return
// early past ledOff() (a failed init/capture just prints and carries on).
void runViewerCaptureWithIllumination() {
  ledOn();
  initCamera();
  capturePhotoToRAM();
  sendPhotoBase64();
  deinitCamera();
  initCameraAnalysis();
  RgbAverage avg = captureAndAnalyzeCenterColor();
  deinitCamera();
  ledOff();
  printAnalysis(avg);
}

// 'w' (the viewer's "analysis frame" capture): one RGB565 frame, the very
// one the color is averaged from, sent back as a JPEG so the viewer shows
// exactly what's measured. The LED goes off as soon as the frame is in
// memory; grabAnalysisFrame() can't return early past the ledOff() below.
void runAnalysisFrameCaptureWithIllumination() {
  RgbAverage avg = {0, 0, 0, 0, 255, 0, 255, 0, 255, 0};
  ledOn();
  initCameraAnalysis();
  camera_fb_t* fb = grabAnalysisFrame();
  ledOff();
  if (fb) {
    avg = analyzeFrame(fb);
    sendFrameAsJpeg(fb);
    esp_camera_fb_return(fb);
  }
  deinitCamera();
  printAnalysis(avg);
}

CaptureOutcome runFullCaptureWithIllumination(bool (*checkStillActive)()) {
  // Bulb goes white *before* the illumination LED comes on: over the open
  // BLE link it's a few quick writes, but if the link dropped it reconnects,
  // which can take seconds (bounded by HUE_CONNECT_TIMEOUT_SEC) -- and that
  // wait must never happen with the illumination LED on.
  setHueBulbWhite(HUE_BULB_ADDRESS);
  ledOn();
  if (checkStillActive && !checkStillActive()) {
    ledOff();
    // A cancelled capture measured nothing -- leaving the bulb white would
    // be misleading, so turn it off. (The illumination LED above is the
    // safety-critical one and the ISR already cut it on release.)
    setHueBulbPower(HUE_BULB_ADDRESS, false);
    Serial.println("Cancelled (released before capture)");
    return CAPTURE_CANCELLED;
  }

  // One frame does both jobs: it's averaged for the color and sent back as
  // the picture, so the picture always shows exactly what was measured.
  // (This used to be a separate JPEG capture first, then a second frame for
  // the color -- ~1.3 s longer to hold, and the two frames didn't match.)
  initCameraAnalysis();
  camera_fb_t* fb = grabAnalysisFrame();

  // A release while the frame was being grabbed cut the LED (ISR), so the
  // frame may be unlit -- only use it if the button was held throughout.
  // Checked once the frame is in memory, before anything is reported.
  bool heldThroughout = !checkStillActive || checkStillActive();

  // Illumination off as soon as the frame is in memory -- nothing after
  // this needs light (and the ISR already cut it on any release).
  ledOff();

  if (!fb || !heldThroughout) {
    if (fb) {
      esp_camera_fb_return(fb);
    }
    deinitCamera();
    setHueBulbPower(HUE_BULB_ADDRESS, false);  // see the comment on the identical call above
    Serial.println(fb ? "Cancelled (released before the color was measured)"
                      : "Cancelled (camera returned no frame)");
    return CAPTURE_CANCELLED;
  }

  RgbAverage avg = analyzeFrame(fb);
  sendFrameAsJpeg(fb);
  esp_camera_fb_return(fb);
  deinitCamera();
  printAnalysis(avg);

  // Same hue-shift-toward-red transform the NeoPixel version used (tuned
  // by eye on the strip; may need retuning for the bulb's narrower gamut).
  // The bulb takes chromaticity (xy), so the R->255 normalization has no
  // effect on it; brightness stays at the 30% cap. Purely a display
  // preference -- the Serial output above stays the raw reading.
  uint8_t bulbR, bulbG, bulbB;
  applyColorBiasAndNormalize(avg.r, avg.g, avg.b, &bulbR, &bulbG, &bulbB);
  // Gradual, not instant -- the bulb is white from setHueBulbWhite() above.
  fadeHueBulbToColor(HUE_BULB_ADDRESS, bulbR, bulbG, bulbB, HUE_FADE_DURATION_MS);

  return CAPTURE_DONE;
}

void setup() {
  Serial.begin(115200);

  // Hardware inits happen before waiting on Serial, so the button and
  // illumination LED work even when powered standalone (battery/wall
  // adapter, no PC ever attached) -- they don't depend on a USB host.
  initLed();
  loadCameraSettings();  // saved tuning, if any, so button captures use it standalone too
  triggerButton.begin();
  attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), onButtonReleaseISR, RISING);
  initBle();
  initHueBridge();  // loads the Hue settings and starts joining Wi-Fi (never waits)

  // Bounded wait for a USB host, not unconditional -- lets a connected PC
  // catch the boot banner below, but standalone operation (no PC ever)
  // no longer hangs here forever: native USB-CDC's Serial only becomes
  // truthy once a host application actually opens the port, so an
  // unconditional `while (!Serial);` left the whole board inert (button,
  // LEDs -- everything above runs first now regardless) until a PC
  // connected.
  unsigned long serialWaitStart = millis();
  while (!Serial && millis() - serialWaitStart < 3000) {
    delay(10);
  }
  delay(1000);

  // Open the bulb link now (after the Serial wait, so its log is visible)
  // rather than paying the ~1-2 s connect on the first button press. Every
  // later Hue call reuses it, reconnecting only if it dropped.
  warmUpHueConnection(HUE_BULB_ADDRESS);

  // Camera is left off until a capture is requested (see loop()) to avoid
  // continuously running/heating the sensor between shots.
  Serial.println("Ready. Send 'c' to capture, 'a' to analyze center color "
                  "(also sets the Hue bulb white, then fades it to the "
                  "measured color), 'h' to set the bulb red, 'o' to turn it off, "
                  "'b' to scan for BLE devices, 'd' to list the bulb's services.");
  Serial.println("Camera tuning: 'set exposure|gain|wb|brightness|roi|roi_x|roi_y <value>', "
                 "'camera' to print, 'save' to keep after reboot, 'defaults' to reset. "
                 "'v' = capture + color analysis without the bulb.");
  printCameraSettings();
}

void loop() {
  if (Serial.available()) {
    // The original-case line is kept for the Hue setup commands: an SSID and
    // password are case sensitive, so they can't come from the lowercased copy.
    String raw = Serial.readStringUntil('\n');
    raw.trim();
    String cmd = raw;
    cmd.toLowerCase();
    if (handleHueCommand(raw)) {
      // wifi / hue ... (handled)
    } else if (cmd == "c") {
      runDebugCaptureWithIllumination();
    } else if (cmd == "a") {
      runFullCaptureWithIllumination(nullptr);
    } else if (cmd == "v") {
      runViewerCaptureWithIllumination();
    } else if (cmd == "w") {
      runAnalysisFrameCaptureWithIllumination();
    } else if (cmd == "h" || cmd == "t") {
      hueSetColor(255, 0, 0);  // pure red on every saved light (temporary until Task 6)
    } else if (cmd == "fade") {
      hueFadeTo(255, 49, 36, HUE_FADE_TOTAL_MS);  // temporary until Task 6
    } else if (cmd == "o") {
      hueSetOff();             // every saved light off (temporary until Task 6)
    } else if (cmd == "b") {
      scanForBleDevices(BLE_SCAN_DURATION_SEC);
    } else if (cmd == "d") {
      connectAndDiscoverServices(HUE_BULB_ADDRESS);
    } else {
      handleCameraSettingCommand(cmd);  // "set exposure 450", "camera", ...
    }
  }

  hueBridgeTick();  // sends the second leg of a fade when it is due
  triggerButton.update();
  bool inCooldown = millis() < cooldownUntil;
  bool pressed = triggerButton.wasPressed();
  if (!inCooldown && pressed) {
    g_releasedDuringCapture = false;  // only releases from here on count
    runFullCaptureWithIllumination(buttonStillHeld);
    cooldownUntil = millis() + BUTTON_COOLDOWN_MS;
  }
}
