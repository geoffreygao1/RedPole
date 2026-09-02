# Button + LED Trigger Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Let a physical momentary switch trigger the illumination LED + a full capture-and-analyze cycle standalone (no computer), with safe behavior on early release and repeated presses, while the existing serial `'c'`/`'a'` commands keep working and now also drive the LED.

**Architecture:** Two new small hardware-wrapper modules (`button_handler` for a debounced digital input, `led_handler` for the MOSFET gate output) plus orchestration in `main.cpp` that wraps the existing camera functions with LED on/off and, for the button path only, cancellation checks at two stage boundaries. No changes to `camera_handler.cpp`/`.h`.

**Tech Stack:** PlatformIO / Arduino framework on the `seeed_xiao_esp32s3` env (unchanged from existing project).

## Global Constraints

- Button: GPIO1 (D0), wired to GND, read via `INPUT_PULLUP` (pressed = LOW).
- LED gate: GPIO2 (D1), active-HIGH trigger (HIGH turns the MOSFET/LED on) — kept as a single named constant (`LED_ACTIVE_HIGH`) so it's a one-line flip if the polarity guess is wrong.
- Debounce: 30ms.
- Cooldown: 2000ms after any button-triggered cycle (completed or cancelled), during which further presses are silently ignored. Cooldown does not gate serial commands.
- Cancellation checkpoints (button path only): before starting the JPEG debug capture, and before starting the RGB565 analysis capture. Serial-triggered captures (`'a'`) never cancel (pass a null check).
- Serial `'c'` and `'a'` both now drive the LED (on for the duration of their capture, off after) — this is new behavior; previously they didn't touch the LED at all.
- No explicit concurrency guard between button and serial triggers: `loop()` is single-threaded and both paths are blocking, so this is safe without one.
- Invariant: every code path that calls `ledOn()` has a matching `ledOff()` before returning.
- No automated tests for this firmware (embedded, hardware-dependent) — build success (`pio run -e seeed_xiao_esp32s3`) verifies compilation; the manual hardware test in Task 4 verifies behavior.

---

### Task 1: LED/MOSFET gate control (`led_handler`)

**Files:**
- Create: `src/led_handler.h`
- Create: `src/led_handler.cpp`

**Interfaces:**
- Produces: `void initLed()`, `void ledOn()`, `void ledOff()` — called from `main.cpp` in Task 3. `LED_GATE_PIN` (GPIO2) and `LED_ACTIVE_HIGH` (bool) as named constants in the header.

- [ ] **Step 1: Create `src/led_handler.h`**

```cpp
#ifndef LED_HANDLER_H
#define LED_HANDLER_H

// Set to false if the MOSFET driver turns the LED on when the gate pin is
// driven LOW instead of HIGH -- flip this one constant, nothing else.
#define LED_ACTIVE_HIGH true

#define LED_GATE_PIN 2  // D1

void initLed();
void ledOn();
void ledOff();

#endif
```

- [ ] **Step 2: Create `src/led_handler.cpp`**

```cpp
#include <Arduino.h>
#include "led_handler.h"

void initLed() {
    pinMode(LED_GATE_PIN, OUTPUT);
    ledOff();
}

void ledOn() {
    digitalWrite(LED_GATE_PIN, LED_ACTIVE_HIGH ? HIGH : LOW);
}

void ledOff() {
    digitalWrite(LED_GATE_PIN, LED_ACTIVE_HIGH ? LOW : HIGH);
}
```

- [ ] **Step 3: Build to verify it compiles**

Run: `pio run -e seeed_xiao_esp32s3`
Expected: `SUCCESS`. These files aren't referenced by `main.cpp` yet (that's Task 3), but PlatformIO compiles every file in `src/`, so this catches syntax errors. Actual LED behavior is verified on hardware in Task 4.

- [ ] **Step 4: Commit**

```bash
git add src/led_handler.h src/led_handler.cpp
git commit -m "Add LED/MOSFET gate control (led_handler)"
```

---

### Task 2: Debounced button input (`button_handler`)

**Files:**
- Create: `src/button_handler.h`
- Create: `src/button_handler.cpp`

**Interfaces:**
- Produces: `class TriggerButton` with constructor `TriggerButton(int pin, unsigned long debounceMs)`, `void begin()`, `void update()`, `bool isPressed() const`, `bool wasPressed()` — instantiated and driven from `main.cpp` in Task 3.

- [ ] **Step 1: Create `src/button_handler.h`**

```cpp
#ifndef BUTTON_HANDLER_H
#define BUTTON_HANDLER_H

#include <Arduino.h>

class TriggerButton {
public:
    TriggerButton(int pin, unsigned long debounceMs);

    void begin();
    void update();
    bool isPressed() const;
    bool wasPressed();

private:
    int _pin;
    unsigned long _debounceMs;
    bool _debouncedState;
    bool _lastRawState;
    unsigned long _lastChangeTime;
    bool _pressEventPending;
};

#endif
```

- [ ] **Step 2: Create `src/button_handler.cpp`**

```cpp
#include "button_handler.h"

TriggerButton::TriggerButton(int pin, unsigned long debounceMs)
    : _pin(pin), _debounceMs(debounceMs),
      _debouncedState(false), _lastRawState(false),
      _lastChangeTime(0), _pressEventPending(false)
{
}

void TriggerButton::begin() {
    pinMode(_pin, INPUT_PULLUP);
    // INPUT_PULLUP: unpressed reads HIGH, pressed (grounded) reads LOW.
    bool raw = (digitalRead(_pin) == LOW);
    _lastRawState = raw;
    _debouncedState = raw;
    _lastChangeTime = millis();
}

void TriggerButton::update() {
    bool raw = (digitalRead(_pin) == LOW);  // true = pressed

    if (raw != _lastRawState) {
        _lastRawState = raw;
        _lastChangeTime = millis();
    }

    if (raw != _debouncedState && (millis() - _lastChangeTime) >= _debounceMs) {
        bool wasPressedBefore = _debouncedState;
        _debouncedState = raw;
        if (!wasPressedBefore && _debouncedState) {
            _pressEventPending = true;
        }
    }
}

bool TriggerButton::isPressed() const {
    return _debouncedState;
}

bool TriggerButton::wasPressed() {
    if (_pressEventPending) {
        _pressEventPending = false;
        return true;
    }
    return false;
}
```

- [ ] **Step 3: Build to verify it compiles**

Run: `pio run -e seeed_xiao_esp32s3`
Expected: `SUCCESS`. Not yet referenced by `main.cpp` (Task 3) — same build-only verification as Task 1, behavior verified on hardware in Task 4.

- [ ] **Step 4: Commit**

```bash
git add src/button_handler.h src/button_handler.cpp
git commit -m "Add debounced button input (button_handler)"
```

---

### Task 3: Wire button + LED into main.cpp orchestration

**Files:**
- Modify: `src/main.cpp` (entire file)

**Interfaces:**
- Consumes: `initLed()`, `ledOn()`, `ledOff()` from Task 1; `TriggerButton` (constructor, `begin()`, `update()`, `isPressed()`, `wasPressed()`) from Task 2; `initCamera()`, `initCameraAnalysis()`, `capturePhotoToRAM()`, `sendPhotoBase64()`, `deinitCamera()`, `captureAndAnalyzeCenterColor(float) -> RgbAverage`, `ANALYSIS_ROI_RADIUS_FRACTION` from the existing `camera_handler.h` (all unchanged).
- Produces: `runDebugCaptureWithIllumination()`, `runFullCaptureWithIllumination(bool (*checkStillActive)()) -> CaptureOutcome`, `enum CaptureOutcome { CAPTURE_DONE, CAPTURE_CANCELLED }` — internal to `main.cpp`, no other file depends on them.

- [ ] **Step 1: Replace `src/main.cpp`**

```cpp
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
```

Note: `triggerButton.wasPressed()` is called every loop iteration (it clears
its own pending flag when read) even while `inCooldown` is true, so a press
that happens during cooldown doesn't queue up and fire the moment cooldown
ends — it's simply discarded, matching the spec's "ignored entirely"
behavior.

- [ ] **Step 2: Build to verify it compiles**

Run: `pio run -e seeed_xiao_esp32s3`
Expected: `SUCCESS`.

- [ ] **Step 3: Commit**

```bash
git add src/main.cpp
git commit -m "Wire button + LED into main.cpp capture orchestration"
```

---

### Task 4: End-to-end hardware verification

**Files:** none (manual verification only — no code changes expected)

**Interfaces:** none — consumes the finished firmware from Tasks 1-3 as a black box.

- [ ] **Step 1: Flash the firmware**

Run: `pio run -e seeed_xiao_esp32s3 -t upload --upload-port <YOUR_COM_PORT>`
Expected: `SUCCESS`.

- [ ] **Step 2: Verify serial commands still work and now drive the LED**

Using `tools/capture_photo.py` (or a raw serial monitor), send `'c'`, then `'a'`.
Expected: LED turns on at the start of each capture and off at the end; `'c'` produces the debug image as before; `'a'` produces the debug image followed by a `Center RGB: ...` line, also as before — the only change is the LED now lights automatically instead of needing to be turned on by hand.

- [ ] **Step 3: Press and hold the button through a full cycle**

Hold the button down continuously until the sequence finishes on its own.
Expected: LED turns on, JPEG image streams (viewable via `capture_photo.py --mode analyze` if connected, or just observe serial traffic), `Center RGB: ...` prints, LED turns off. No `"Cancelled"` message.

- [ ] **Step 4: Press and release before the debug capture starts**

Press the button and release it essentially immediately (a very quick tap).
Expected: LED turns on very briefly then off, `"Cancelled (released before capture)"` prints, no image or `Center RGB` output.

- [ ] **Step 5: Press, hold through the debug image, release before analysis**

Press and hold until the JPEG image has finished streaming, then release before the `Center RGB` line would appear.
Expected: LED turns off immediately after release is detected, `"Cancelled (released after debug capture)"` prints, no `Center RGB` line.

- [ ] **Step 6: Rapid repeated presses**

Press the button several times in quick succession (faster than the ~2s cooldown).
Expected: only one capture cycle runs; subsequent presses within the cooldown window produce no LED flash and no output. The LED never gets stuck on. After ~2 seconds of no activity, pressing again triggers a normal new cycle.

- [ ] **Step 7: Commit any follow-up fixes found during hardware testing**

If Steps 1-6 surfaced a bug (e.g. wrong LED polarity — flip `LED_ACTIVE_HIGH` in `src/led_handler.h`; debounce too short/long; cooldown not resetting), fix it in the relevant file from Tasks 1-3, re-run the affected step above, then:

```bash
git add -A
git commit -m "Fix issue found during button/LED hardware verification"
```

If no issues were found, no commit is needed for this task.
