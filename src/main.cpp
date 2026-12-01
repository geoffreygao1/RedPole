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

  initCamera();
  capturePhotoToRAM();
  sendPhotoBase64();
  deinitCamera();

  if (checkStillActive && !checkStillActive()) {
    ledOff();
    fadeStripToColor(0, 0, 0, LED_FADE_DURATION_MS);  // see the comment on the identical call above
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
  // this happens immediately on release, and now that the strip fade is a
  // direct GPIO operation (not BLE), it's fast too, but keeping this
  // ordering costs nothing and matches the established pattern.
  ledOff();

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
    } else if (cmd == "t") {
      setStripColor(255, 0, 0);  // pure red -- easy hardware sanity check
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
