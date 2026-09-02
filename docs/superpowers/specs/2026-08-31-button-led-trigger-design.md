# Button + LED Trigger — Design Spec

Date: 2026-08-31
Branch: `sensor`

## Purpose

The sensor test rig currently requires a computer sending serial commands
(`'c'`/`'a'`) to trigger a capture, and the illumination LED has been
switched on manually by hand. This adds a physical trigger for standalone
operation: a momentary switch that turns the illumination LED on, takes a
picture, runs the on-device color analysis, and turns the LED back off —
with safe behavior if the switch is released early or mashed repeatedly.

## Hardware

- **Button**: mechanical keyboard switch, one leg to GND, other leg to
  `D0` (GPIO1). Read with `INPUT_PULLUP` — unpressed reads HIGH, pressed
  (grounded) reads LOW.
- **LED driver**: `D1` (GPIO2) drives the gate of an N-channel MOSFET
  driver module. Driving D1 HIGH turns the MOSFET on, allowing 5V from
  VBUS to flow through the LED (active-HIGH trigger). Neither pin
  conflicts with the camera's pins (GPIO 10-18, 38-40, 47-48).
- Note: the existing (dead-code, not in the active build path)
  `touch_handler.cpp`/`.h` also targets GPIO1/D0 for an unrelated
  capacitive-touch use case from an earlier iteration of this project.
  No runtime conflict since it's unused, but flagging the pin reuse.

## Scope

New files `src/button_handler.h`/`.cpp` and `src/led_handler.h`/`.cpp`,
plus changes to `src/main.cpp` to add the button-triggered flow and wire
LED control into the existing serial-triggered flows. No changes to
`src/camera_handler.cpp`/`.h` — the existing `initCamera()`,
`initCameraAnalysis()`, `capturePhotoToRAM()`, `sendPhotoBase64()`,
`captureAndAnalyzeCenterColor()`, `deinitCamera()` functions are reused
as-is, just called from new orchestration wrappers in `main.cpp`.

## 1. `button_handler.h`/`.cpp` — `TriggerButton`

A small class wrapping debounced digital input:

```cpp
class TriggerButton {
public:
    TriggerButton(int pin, unsigned long debounceMs);
    void begin();           // pinMode(pin, INPUT_PULLUP)
    void update();          // call every loop() iteration
    bool isPressed() const; // current debounced state (true = pressed)
    bool wasPressed();      // one-shot rising-edge event, clears itself once read
private:
    int _pin;
    unsigned long _debounceMs;
    bool _debouncedState = false;
    bool _lastRawState = false;
    unsigned long _lastChangeTime = 0;
    bool _pressEventPending = false;
};
```

`update()` samples the raw pin state each call; when the raw state changes
it records the time, and only commits the change to `_debouncedState`
once the raw state has been stable for `_debounceMs` (30ms). Since the pin
uses `INPUT_PULLUP`, unpressed reads HIGH and pressed reads LOW — a
debounced HIGH->LOW transition (an unpressed->pressed edge) sets
`_pressEventPending = true`; `wasPressed()` returns and clears that flag.

## 2. `led_handler.h`/`.cpp` — LED/MOSFET control

```cpp
#define LED_ACTIVE_HIGH true  // flip this single constant if wired inverted

void initLed();  // pinMode(LED_PIN, OUTPUT); ledOff()
void ledOn();    // digitalWrite(LED_PIN, LED_ACTIVE_HIGH ? HIGH : LOW)
void ledOff();   // digitalWrite(LED_PIN, LED_ACTIVE_HIGH ? LOW : HIGH)
```

`LED_PIN` is GPIO2 (D1).

## 3. `main.cpp` — orchestration and the button state machine

Two shared capture sequences wrap the existing camera functions with LED
control:

```cpp
void runDebugCaptureWithIllumination() {
    ledOn();
    initCamera();
    capturePhotoToRAM();
    sendPhotoBase64();
    deinitCamera();
    ledOff();
}

enum CaptureOutcome { CAPTURE_DONE, CAPTURE_CANCELLED };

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
        avg.r, avg.rMin, avg.rMax, avg.g, avg.gMin, avg.gMax,
        avg.b, avg.bMin, avg.bMax, avg.sampleCount);
    deinitCamera();

    ledOff();
    return CAPTURE_DONE;
}
```

`'c'` calls `runDebugCaptureWithIllumination()`. `'a'` calls
`runFullCaptureWithIllumination(nullptr)` (no cancellation check — serial
triggers always run to completion). The existing `Serial.printf` in the
`'a'` handler moves into `runFullCaptureWithIllumination()` so both
callers share one implementation instead of duplicating it.

Button state machine, driven from `loop()`:

```cpp
TriggerButton triggerButton(1 /* D0 */, 30 /* ms debounce */);
unsigned long cooldownUntil = 0;

bool buttonStillHeld() { return triggerButton.isPressed(); }

void loop() {
  // ... existing Serial command handling for 'c'/'a' ...

  triggerButton.update();
  bool inCooldown = millis() < cooldownUntil;
  if (!inCooldown && triggerButton.wasPressed()) {
    runFullCaptureWithIllumination(buttonStillHeld);
    cooldownUntil = millis() + 2000; // 2s cooldown, regardless of outcome
  }
}
```

`wasPressed()` is still called every loop iteration during cooldown (so
the pending-press flag doesn't pile up and fire late once cooldown ends)
but its result is discarded while `inCooldown` is true.

## Error handling

- Camera capture failures (already handled in `camera_handler.cpp`,
  unchanged): printed error, function returns without sending a result.
  The LED still turns off via the normal `ledOff()` at the end of
  `runDebugCaptureWithIllumination()`/`runFullCaptureWithIllumination()`,
  since these wrap the calls regardless of their internal success/failure.
- Every code path that calls `ledOn()` (including both cancellation
  checkpoints) has a corresponding `ledOff()` before returning — no path
  leaves the LED on without a matching shutoff.
- No explicit mutual-exclusion flag between the button and serial trigger
  paths: `loop()` is single-threaded and both paths are ordinary blocking
  code, so one capture sequence fully completes (including its `ledOff()`)
  before `loop()` returns to poll the other trigger source. True
  concurrent triggering isn't possible with this structure.

## Testing

Manual hardware test only (consistent with the rest of this test rig):
1. Flash, confirm `'c'`/`'a'` still work and now also drive the LED.
2. Press and hold the button through a full cycle — confirm LED on,
   JPEG streams, analysis prints, LED off.
3. Press and release before the JPEG capture starts — confirm LED turns
   off immediately and "Cancelled" prints, no capture output.
4. Press and release between the JPEG and analysis stages — confirm LED
   off, "Cancelled" prints, no analysis output.
5. Rapidly press the button several times in a row — confirm only one
   capture cycle runs per 2-second window and the LED never gets stuck on.
