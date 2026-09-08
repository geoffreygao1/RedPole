# NeoPixel LED Strip (replaces Hue Bulb) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the Bluetooth-controlled Hue bulb with a directly-wired WS2812B/NeoPixel LED strip that shows the same white-during-capture, fade-to-measured-color behavior, and move three pins (button, illumination MOSFET, new strip data line) to match the updated wiring.

**Architecture:** One new small hardware-wrapper module (`neopixel_handler`, mirroring the shape `ble_handler` had) replaces `ble_handler` entirely. `main.cpp`'s capture orchestration keeps its existing structure (illumination LED on, cancellation checkpoints, capture, illumination LED off, then a color transition) with the Hue calls swapped for NeoPixel calls. No connection/bonding logic exists anymore — the strip is direct GPIO output.

**Tech Stack:** PlatformIO / Arduino framework on the `seeed_xiao_esp32s3` env, `Adafruit_NeoPixel` library (replaces `NimBLE-Arduino`).

## Global Constraints

- Button: moved from GPIO1 (D0) to **GPIO3 (D2)**, still `INPUT_PULLUP` (pressed = LOW), 30ms debounce — `TriggerButton` class itself is unchanged.
- Illumination LED MOSFET gate: moved from GPIO2 (D1) to **GPIO1 (D0)**, still active-HIGH (`LED_ACTIVE_HIGH`).
- LED strip data (`DIN`): **GPIO9 (D10)** — the carrier board has two strip connector footprints (D9/GPIO8, D10/GPIO9); only D10 is populated.
- LED strip: WS2812B-compatible (AlitoVe), ~50 pixels (placeholder — flagged to correct once counted), standard NeoPixel single-wire protocol, color order `NEO_GRB` (WS2812B's near-universal wire order — flip to `NEO_RGB` if red/green ever show swapped on real hardware).
- Current budget: strip brightness is capped so its worst-case draw (all pixels full white) stays under **2000mA**, computed from `LED_STRIP_PIXEL_COUNT` and an assumed **60mA/pixel** worst case, not hardcoded — so correcting the pixel count later keeps the cap accurate automatically. This is a shared 4A 5V supply also powering the illumination LED and ESP32/camera.
- Color transition: 300ms fade, 20 interpolation steps, from white to the measured color — plain per-channel linear RGB interpolation (no chromaticity conversion; that was only needed for the Hue bulb's xy color model).
- Dependency swap in `platformio.ini`: remove `h2zero/NimBLE-Arduino@^1.4.0`, add `adafruit/Adafruit NeoPixel@^1.12.0`.
- No automated tests for this firmware (embedded, hardware-dependent) — build success (`pio run -e seeed_xiao_esp32s3`) verifies compilation; the manual hardware test in Task 3 verifies behavior.

---

### Task 1: NeoPixel strip driver (`neopixel_handler`)

**Files:**
- Create: `src/neopixel_handler.h`
- Create: `src/neopixel_handler.cpp`
- Modify: `platformio.ini` (add the `Adafruit NeoPixel` dependency)

**Interfaces:**
- Produces: `void initNeoPixelStrip()`, `void setStripWhite()`, `void setStripColor(uint8_t r, uint8_t g, uint8_t b)`, `void fadeStripToColor(uint8_t r, uint8_t g, uint8_t b, uint32_t durationMs)` — called from `main.cpp` in Task 2. `LED_STRIP_PIN`, `LED_STRIP_PIXEL_COUNT`, `LED_STRIP_MAX_CURRENT_MA`, `LED_STRIP_MA_PER_PIXEL` as named constants in the header.

- [ ] **Step 1: Add the NeoPixel library dependency**

Edit `platformio.ini` — add one line to `lib_deps`, leaving the existing three lines (including `h2zero/NimBLE-Arduino`, still needed until Task 2 removes `ble_handler.cpp`) untouched:

```ini
lib_deps =
	espressif/esp32-camera@^2.0.4
	densaugeo/base64@^1.4.0
	h2zero/NimBLE-Arduino@^1.4.0
	adafruit/Adafruit NeoPixel@^1.12.0
```

- [ ] **Step 2: Create `src/neopixel_handler.h`**

```cpp
#ifndef NEOPIXEL_HANDLER_H
#define NEOPIXEL_HANDLER_H

#include <Arduino.h>

// Data pin (DIN) for the LED strip. The carrier board has two LED-strip
// connector footprints (D9/GPIO8 and D10/GPIO9); only one is populated,
// wired to D10 -- flip this one constant if you move to the other
// connector.
#define LED_STRIP_PIN 9  // D10

// Number of pixels on the strip -- not yet precisely counted; correct
// this once you know the exact length. Either direction is harmless: too
// low just leaves the tail pixels dark; too high slightly undercounts the
// brightness/current margin below (see initNeoPixelStrip()'s comment).
#define LED_STRIP_PIXEL_COUNT 50

// The strip shares a single 4A 5V supply with the illumination LED and
// the ESP32/camera -- this caps the strip's own worst-case draw (all
// pixels full white) well below the full supply budget. See
// initNeoPixelStrip() for how this turns into an actual brightness value.
#define LED_STRIP_MAX_CURRENT_MA 2000
#define LED_STRIP_MA_PER_PIXEL 60  // worst case: full white, ~20mA/channel x 3 channels

// Number of interpolation steps fadeStripToColor() writes across its
// duration -- more steps means a smoother-looking transition, at the cost
// of one strip update per step.
#define LED_STRIP_FADE_STEPS 20

// Call once from setup() before any other function below.
void initNeoPixelStrip();

// Sets every pixel to solid white -- used to sync the strip with the
// physical illumination LED at the start of a capture.
void setStripWhite();

// Sets every pixel to the given RGB instantly (no fade) -- used only by
// the 't' manual test command as a quick hardware sanity check
// independent of a full capture cycle.
void setStripColor(uint8_t r, uint8_t g, uint8_t b);

// Gradually interpolates every pixel's color, over roughly durationMs
// milliseconds, from whatever color this app last set the strip to (see
// setStripWhite()/setStripColor()) to the given RGB -- used right after a
// capture to reflect the measured finger color without a jarring instant
// jump.
void fadeStripToColor(uint8_t r, uint8_t g, uint8_t b, uint32_t durationMs);

#endif
```

- [ ] **Step 3: Create `src/neopixel_handler.cpp`**

```cpp
#include "neopixel_handler.h"
#include <Adafruit_NeoPixel.h>

// NEO_GRB matches WS2812B's near-universal internal wire order -- with
// this flag, strip.Color(r, g, b) below still takes true RGB order
// regardless of the hardware's wire order. If red and green ever show
// swapped on real hardware, flip this to NEO_RGB.
static Adafruit_NeoPixel strip(LED_STRIP_PIXEL_COUNT, LED_STRIP_PIN, NEO_GRB + NEO_KHZ800);

// Last color this app set the strip to, so a fade can start from there
// instead of jumping. Defaults to white; in practice setStripWhite() is
// always called before the first fadeStripToColor() in the real capture
// flow (see main.cpp), so this default is never actually relied on.
static uint8_t g_lastR = 255;
static uint8_t g_lastG = 255;
static uint8_t g_lastB = 255;

static void showSolidColor(uint8_t r, uint8_t g, uint8_t b) {
    uint32_t color = strip.Color(r, g, b);
    for (uint16_t i = 0; i < strip.numPixels(); i++) {
        strip.setPixelColor(i, color);
    }
    strip.show();
}

void initNeoPixelStrip() {
    // Derived from the current-budget constants above rather than a
    // hardcoded byte, so correcting LED_STRIP_PIXEL_COUNT later
    // automatically keeps this cap accurate instead of silently becoming
    // wrong.
    uint32_t maxBrightness =
        (uint32_t)LED_STRIP_MAX_CURRENT_MA * 255 /
        ((uint32_t)LED_STRIP_PIXEL_COUNT * LED_STRIP_MA_PER_PIXEL);
    uint8_t brightness = (uint8_t)min((uint32_t)255, maxBrightness);

    strip.begin();
    strip.setBrightness(brightness);
    strip.clear();
    strip.show();

    Serial.printf(
        "NeoPixel strip initialized: %d pixels, brightness=%u/255 (current cap %dmA)\n",
        LED_STRIP_PIXEL_COUNT, brightness, LED_STRIP_MAX_CURRENT_MA);
}

void setStripWhite() {
    showSolidColor(255, 255, 255);
    g_lastR = 255;
    g_lastG = 255;
    g_lastB = 255;
}

void setStripColor(uint8_t r, uint8_t g, uint8_t b) {
    showSolidColor(r, g, b);
    g_lastR = r;
    g_lastG = g;
    g_lastB = b;
}

void fadeStripToColor(uint8_t r, uint8_t g, uint8_t b, uint32_t durationMs) {
    uint8_t startR = g_lastR;
    uint8_t startG = g_lastG;
    uint8_t startB = g_lastB;
    uint32_t stepDelayMs = durationMs / LED_STRIP_FADE_STEPS;

    for (int i = 1; i <= LED_STRIP_FADE_STEPS; i++) {
        float t = (float)i / (float)LED_STRIP_FADE_STEPS;
        uint8_t stepR = (uint8_t)(startR + t * ((float)r - startR) + 0.5f);
        uint8_t stepG = (uint8_t)(startG + t * ((float)g - startG) + 0.5f);
        uint8_t stepB = (uint8_t)(startB + t * ((float)b - startB) + 0.5f);
        showSolidColor(stepR, stepG, stepB);
        if (stepDelayMs > 0) {
            delay(stepDelayMs);
        }
    }

    g_lastR = r;
    g_lastG = g;
    g_lastB = b;
}
```

- [ ] **Step 4: Build to verify it compiles**

Run: `pio run -e seeed_xiao_esp32s3`
Expected: `SUCCESS`. These files aren't referenced by `main.cpp` yet (that's Task 2), but PlatformIO compiles every file in `src/`, so this catches syntax errors and confirms the new library resolves. Actual strip behavior is verified on hardware in Task 3.

- [ ] **Step 5: Commit**

```bash
git add src/neopixel_handler.h src/neopixel_handler.cpp platformio.ini
git commit -m "Add NeoPixel strip driver (neopixel_handler)"
```

---

### Task 2: Remove BLE, rewire pins, swap Hue calls for NeoPixel calls

**Files:**
- Delete: `src/ble_handler.h`
- Delete: `src/ble_handler.cpp`
- Modify: `platformio.ini` (remove the `NimBLE-Arduino` dependency)
- Modify: `src/led_handler.h` (`LED_GATE_PIN` constant)
- Modify: `src/main.cpp` (entire file)

**Interfaces:**
- Consumes: `initNeoPixelStrip()`, `setStripWhite()`, `setStripColor(uint8_t, uint8_t, uint8_t)`, `fadeStripToColor(uint8_t, uint8_t, uint8_t, uint32_t)` from Task 1; `initLed()`, `ledOn()`, `void IRAM_ATTR ledOff()` from `led_handler.h` (unchanged interface, only its pin constant moves); `TriggerButton` (unchanged interface) from `button_handler.h`; `initCamera()`, `initCameraAnalysis()`, `capturePhotoToRAM()`, `sendPhotoBase64()`, `deinitCamera()`, `captureAndAnalyzeCenterColor(float) -> RgbAverage`, `ANALYSIS_ROI_RADIUS_FRACTION` from `camera_handler.h` (all unchanged).
- Produces: `runDebugCaptureWithIllumination()`, `runFullCaptureWithIllumination(bool (*checkStillActive)()) -> CaptureOutcome`, `enum CaptureOutcome { CAPTURE_DONE, CAPTURE_CANCELLED }` — internal to `main.cpp`, unchanged from the `sensor` branch's shape.

This must all happen in one task/commit: `main.cpp` currently `#include`s `ble_handler.h` and calls Hue functions, so deleting `ble_handler.h`/`.cpp` without simultaneously updating `main.cpp` (and vice versa) leaves the project in a non-compiling state.

- [ ] **Step 1: Delete the BLE files**

```bash
git rm src/ble_handler.h src/ble_handler.cpp
```

- [ ] **Step 2: Remove the NimBLE dependency**

Edit `platformio.ini` — remove the `h2zero/NimBLE-Arduino@^1.4.0` line, leaving:

```ini
lib_deps =
	espressif/esp32-camera@^2.0.4
	densaugeo/base64@^1.4.0
	adafruit/Adafruit NeoPixel@^1.12.0
```

- [ ] **Step 3: Move the illumination LED's pin in `src/led_handler.h`**

Change line 10 from:

```cpp
#define LED_GATE_PIN 2  // D1
```

to:

```cpp
#define LED_GATE_PIN 1  // D0
```

(No other change to this file — `led_handler.cpp`'s logic is pin-agnostic via this constant.)

- [ ] **Step 4: Replace `src/main.cpp`**

```cpp
#include <Arduino.h>
#include "camera_handler.h"
#include "button_handler.h"
#include "led_handler.h"
#include "neopixel_handler.h"

#define LED_FADE_DURATION_MS 300  // white -> measured-color transition length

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
  // Strip goes white in step with the physical illumination LED -- on every
  // trigger, regardless of whatever color it was showing from a previous
  // scan (this call sets it fresh each time, so there's no stale state to
  // reset). Direct GPIO output, not a Bluetooth round trip -- effectively
  // instant, unlike the old Hue-bulb version.
  setStripWhite();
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
  // this happens immediately on release, and now that the strip fade is a
  // direct GPIO operation (not BLE), it's fast too, but keeping this
  // ordering costs nothing and matches the established pattern.
  ledOff();

  uint8_t stripR = (uint8_t)constrain(avg.r + 0.5f, 0.0f, 255.0f);
  uint8_t stripG = (uint8_t)constrain(avg.g + 0.5f, 0.0f, 255.0f);
  uint8_t stripB = (uint8_t)constrain(avg.b + 0.5f, 0.0f, 255.0f);
  // Gradual, not instant -- the strip is white from the setStripWhite()
  // call above; fade it over to the measured color instead of snapping.
  fadeStripToColor(stripR, stripG, stripB, LED_FADE_DURATION_MS);

  return CAPTURE_DONE;
}

void setup() {
  Serial.begin(115200);
  while (!Serial);
  delay(1000);
  initLed();
  triggerButton.begin();
  attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), onButtonReleaseISR, RISING);
  initNeoPixelStrip();
  // Camera is left off until a capture is requested (see loop()) to avoid
  // continuously running/heating the sensor between shots.
  Serial.println("Ready. Send 'c' to capture, 'a' to analyze center color "
                  "(also sets the LED strip white, then fades it to the "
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
```

- [ ] **Step 5: Build to verify it compiles**

Run: `pio run -e seeed_xiao_esp32s3`
Expected: `SUCCESS`.

- [ ] **Step 6: Commit**

```bash
git add -A
git commit -m "Replace Hue bulb with NeoPixel strip; rewire button/LED pins"
```

---

### Task 3: End-to-end hardware verification

**Files:** none (manual verification only — no code changes expected, beyond any fixes found during testing)

**Interfaces:** none — consumes the finished firmware from Tasks 1-2 as a black box.

- [ ] **Step 1: Flash the firmware**

Run: `pio run -e seeed_xiao_esp32s3 -t upload --upload-port <YOUR_COM_PORT>`
Expected: `SUCCESS`.

- [ ] **Step 2: Verify strip init and the `'t'` sanity check**

Open a serial monitor (or `tools/capture_photo.py`), reset the board, then send `'t'`.
Expected: on boot, a line like `NeoPixel strip initialized: 50 pixels, brightness=170/255 (current cap 2000mA)`. After `'t'`, the strip lights solid red at a visibly dimmed (not full-brightness) level — confirms wiring, the current cap, and `NEO_GRB` color order all look right (if it shows green instead of red, flip `NEO_GRB` to `NEO_RGB` in `neopixel_handler.cpp` and re-flash).

- [ ] **Step 3: Verify `'c'`/`'a'` still work**

Send `'c'`, then `'a'`.
Expected: same as the `sensor` branch — `'c'` produces the debug image; `'a'` produces the debug image, a `Center RGB: ...` line, the strip going white then fading to roughly that measured color.

- [ ] **Step 4: Press and hold the button through a full cycle**

Hold the button (now on D2) down continuously until the sequence finishes on its own.
Expected: illumination LED (now on D0) turns on, strip goes white, JPEG streams, `Center RGB: ...` prints, illumination LED turns off, strip fades from white to the measured color over ~300ms. No `"Cancelled"` message.

- [ ] **Step 5: Press and release before the debug capture starts**

Quick tap and release.
Expected: illumination LED turns on very briefly then off, `"Cancelled (released before capture)"` prints, strip may show white briefly but no fade/measured-color output follows.

- [ ] **Step 6: Press, hold through the debug image, release before analysis**

Press and hold until the JPEG image has finished streaming, then release before the `Center RGB` line would appear.
Expected: illumination LED turns off immediately after release is detected, `"Cancelled (released after debug capture)"` prints, no `Center RGB` line, no strip fade to a measured color.

- [ ] **Step 7: Rapid repeated presses**

Press several times in quick succession (faster than the ~2s cooldown).
Expected: only one capture cycle runs; the illumination LED never gets stuck on; after ~2 seconds, pressing again triggers a normal new cycle.

- [ ] **Step 8: Correct the pixel count once known**

Count the actual number of pixels on the populated strip segment. If it differs from the placeholder `50`, update `LED_STRIP_PIXEL_COUNT` in `src/neopixel_handler.h`, re-flash, and re-run Step 2 — confirm the whole strip lights (no dark tail) and the printed brightness/current-cap line changed accordingly.

- [ ] **Step 9: Commit any follow-up fixes found during hardware testing**

If Steps 1-8 surfaced a bug (e.g. wrong color order — flip `NEO_GRB`; wrong pixel count; wrong pin) or the pixel count needed correcting, fix it in the relevant file from Tasks 1-2, re-run the affected step above, then:

```bash
git add -A
git commit -m "Fix issue found during NeoPixel strip hardware verification"
```

If no issues were found, no commit is needed for this task.
