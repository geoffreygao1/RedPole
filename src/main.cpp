#include <Arduino.h>
#include "camera_handler.h"
#include "button_handler.h"
#include "led_handler.h"
#include "neopixel_handler.h"
#include "color_bias.h"

#define LED_FADE_DURATION_MS 1000  // every strip transition: ->white at capture start,
                                   // ->off on cancel, ->measured color at the end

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
// button capture but without the strip fades or cancel checks. The LED is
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
  ledOn();
  // Strip fades to white in step with the physical illumination LED --
  // gradual rather than an instant snap, since jumping straight from
  // whatever color a previous scan left showing looks jarring. The
  // physical illumination LED itself still turns on instantly above
  // (that's unaffected); only the strip's own transition is eased.
  fadeStripToColor(255, 255, 255, LED_FADE_DURATION_MS);
  if (checkStillActive && !checkStillActive()) {
    ledOff();
    // A cancelled capture measured nothing -- leaving the strip lit white
    // (an artifact of the aborted "starting" fade above) would be
    // misleading, so fade it off. The illumination LED above still cuts
    // instantly (that's the safety-critical one, per the ISR); the strip is
    // just a visual indicator, so easing it off looks better than a snap.
    fadeStripToColor(0, 0, 0, LED_FADE_DURATION_MS);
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
    fadeStripToColor(0, 0, 0, LED_FADE_DURATION_MS);  // see the comment on the identical call above
    Serial.println(fb ? "Cancelled (released before the color was measured)"
                      : "Cancelled (camera returned no frame)");
    return CAPTURE_CANCELLED;
  }

  RgbAverage avg = analyzeFrame(fb);
  sendFrameAsJpeg(fb);
  esp_camera_fb_return(fb);
  deinitCamera();
  printAnalysis(avg);

  // Same "color-biased + normalized" transform as
  // tools/capture_photo.py's print_color_summary() -- found, through that
  // tool's testing, to be the best-looking representation of the raw
  // reading (a straight per-channel scale looked wrong; see
  // color_bias.h's comment). Purely a display preference for the strip;
  // the analysis/Serial output above stays the raw, unbiased reading.
  uint8_t stripR, stripG, stripB;
  applyColorBiasAndNormalize(avg.r, avg.g, avg.b, &stripR, &stripG, &stripB);
  // Gradual, not instant -- the strip is white from the fadeStripToColor()
  // call above; fade it over to the measured color instead of snapping.
  fadeStripToColor(stripR, stripG, stripB, LED_FADE_DURATION_MS);

  return CAPTURE_DONE;
}

void setup() {
  Serial.begin(115200);

  // Hardware inits happen before waiting on Serial, so the button,
  // illumination LED, and strip all work even when powered standalone
  // (battery/wall adapter, no PC ever attached) -- they don't depend on a
  // USB host being present.
  initLed();
  loadCameraSettings();  // saved tuning, if any, so button captures use it standalone too
  triggerButton.begin();
  attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), onButtonReleaseISR, RISING);
  initNeoPixelStrip();

  // Bounded wait for a USB host, not unconditional -- lets a connected PC
  // catch the boot banner below, but standalone operation (no PC ever)
  // no longer hangs here forever: native USB-CDC's Serial only becomes
  // truthy once a host application actually opens the port, so an
  // unconditional `while (!Serial);` left the whole board inert (button,
  // LEDs, strip -- everything above runs first now regardless) until a PC
  // connected.
  unsigned long serialWaitStart = millis();
  while (!Serial && millis() - serialWaitStart < 3000) {
    delay(10);
  }
  delay(1000);

  // Camera is left off until a capture is requested (see loop()) to avoid
  // continuously running/heating the sensor between shots.
  Serial.println("Ready. Send 'c' to capture, 'a' to analyze center color "
                  "(also fades the LED strip white, then fades it to the "
                  "measured color), 't' to test the strip (solid red).");
  Serial.println("Camera tuning: 'set exposure|gain|wb|brightness|roi|roi_x|roi_y <value>', "
                 "'camera' to print, 'save' to keep after reboot, 'defaults' to reset. "
                 "'v' = capture + color analysis without the strip.");
  printCameraSettings();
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
    } else if (cmd == "v") {
      runViewerCaptureWithIllumination();
    } else if (cmd == "w") {
      runAnalysisFrameCaptureWithIllumination();
    } else if (cmd == "t") {
      setStripColor(255, 0, 0);  // pure red -- easy hardware sanity check
    } else {
      handleCameraSettingCommand(cmd);  // "set exposure 450", "camera", ...
    }
  }

  triggerButton.update();
  bool inCooldown = millis() < cooldownUntil;
  bool pressed = triggerButton.wasPressed();
  if (!inCooldown && pressed) {
    g_releasedDuringCapture = false;  // only releases from here on count
    runFullCaptureWithIllumination(buttonStillHeld);
    cooldownUntil = millis() + BUTTON_COOLDOWN_MS;
  }
}
