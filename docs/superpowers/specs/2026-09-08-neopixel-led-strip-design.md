# NeoPixel LED Strip (replaces Hue Bulb) — Design Spec

Date: 2026-09-08
Branch: `neopixel-strip` (branched from `sensor`)

## Purpose

The `sensor` branch drives a Philips Hue bulb over Bluetooth to show the
finger sensor's measured color, going through a bonded BLE connection,
CIE-xy chromaticity conversion, and a handful of BLE-specific reliability
workarounds (persistent connection reuse, xy-space fade to avoid a purple
color-wobble artifact). This new hardware revision replaces the Hue bulb
with a directly-wired NeoPixel/WS2812B-style LED strip, and moves three
pins to match a new wiring layout. No Bluetooth is needed on this branch;
every BLE-specific workaround becomes moot since there's no connection to
manage.

## Hardware

- **Board**: same XIAO ESP32S3 Sense, new wiring layout:
  - **Button**: mechanical switch, moved from `D0`/GPIO1 to **`D2`/GPIO3**.
  - **Illumination LED MOSFET**: moved from `D1`/GPIO2 to **`D0`/GPIO1**.
  - **LED strip data (`DIN`)**: **`D10`/GPIO9**. The carrier board has two
    LED-strip connector footprints (`D9`/GPIO8 and `D10`/GPIO9); only one
    is populated, and it's wired to `D10`. Pin numbers per the Seeed XIAO
    ESP32S3's documented D-to-GPIO mapping, consistent with the existing
    D0=GPIO1/D1=GPIO2 comments already in this codebase — double check
    against Seeed's pinout reference before flashing.
- **LED strip**: an AlitoVe WS2812B-compatible strip (5V / DIN / GND,
  single-wire addressable protocol) — the standard NeoPixel protocol.
  Pixel count is not yet known precisely; ~50 is the working assumption,
  kept as an easy-to-correct constant (`LED_STRIP_PIXEL_COUNT`).
- **Shared power supply**: a single 4A 5V supply powers the LED strip, the
  illumination LED, and the ESP32/camera together. At full white and 100%
  brightness, 50 WS2812B pixels can draw up to ~60mA each (~3A for the
  strip alone) — too close to the 4A budget once the illumination LED and
  ESP32/camera are added, risking a brownout mid-capture. The strip's
  current draw is capped well below that (see below).

## Scope

- **New**: `src/neopixel_handler.h`/`.cpp`.
- **Removed**: `src/ble_handler.h`/`.cpp`, the `h2zero/NimBLE-Arduino`
  dependency in `platformio.ini`.
- **Changed**: `src/main.cpp` (swap Hue calls for NeoPixel calls, remove
  BLE-only serial commands, update pin constants), `src/led_handler.h`
  (`LED_GATE_PIN` constant), `src/button_handler.h`/`.cpp` usage in
  `main.cpp` (`BUTTON_PIN` constant — the class itself is already
  pin-agnostic, no changes needed there).
- **Unchanged**: `src/camera_handler.cpp`/`.h`, `src/button_handler.cpp`
  (class internals), `src/led_handler.cpp` (logic — only the pin constant
  moves).

## 1. `neopixel_handler.h`/`.cpp`

```cpp
#define LED_STRIP_PIN 9              // D10
#define LED_STRIP_PIXEL_COUNT 50     // TODO: correct once the strip is counted
#define LED_STRIP_MAX_CURRENT_MA 2000
#define LED_STRIP_MA_PER_PIXEL 60    // worst case: full white, ~20mA/channel x 3

void initNeoPixelStrip();
void setStripWhite();
void fadeStripToColor(uint8_t r, uint8_t g, uint8_t b, uint32_t durationMs);
void setStripColor(uint8_t r, uint8_t g, uint8_t b);  // instant set, for the 't' test command
```

`initNeoPixelStrip()` constructs the `Adafruit_NeoPixel` strip on
`LED_STRIP_PIN`, computes a brightness cap from the current-budget
constants above:

```cpp
uint8_t brightness = min(255,
    (LED_STRIP_MAX_CURRENT_MA * 255) / (LED_STRIP_PIXEL_COUNT * LED_STRIP_MA_PER_PIXEL));
```

(≈170/255, ~67%, for the current 50-pixel/2000mA assumption), applies it
via `strip.setBrightness()`, then `strip.begin()`, `strip.clear()`,
`strip.show()`. Recomputing from constants (rather than hardcoding the
brightness byte) means correcting `LED_STRIP_PIXEL_COUNT` later
automatically keeps the current cap accurate.

`setStripWhite()` fills every pixel with `(255,255,255)`, calls
`.show()`, and records white as the fade's starting color (module-level
static, mirroring the `g_lastHueX/Y` pattern in the old `ble_handler.cpp`,
but here it's `g_lastR/G/B`).

`fadeStripToColor(r, g, b, durationMs)` linearly interpolates each RGB
channel from the last-set color to the target over a fixed step count
(~20, same count the old Hue fade used, just under a new constant name
local to this file), writing all pixels
and calling `.show()` each step, paced with `delay(durationMs / steps)`.
Unlike the Hue version, there's no colorimetric (RGB→xy) conversion in
this loop at all — plain per-channel blending is written directly to the
strip — so the purple-wobble bug that motivated xy-space interpolation
for the Hue bulb has no equivalent here.

`setStripColor(r, g, b)` is an instant (non-faded) setter, used only by
the `'t'` manual test command as a quick hardware sanity check independent
of a full capture cycle.

## 2. `main.cpp` changes

Pin constants:

```cpp
#define BUTTON_PIN 3   // D2 (was 1/D0)
// led_handler.h: LED_GATE_PIN moves from 2 (D1) to 1 (D0)
```

Capture flow — direct swap of Hue calls for NeoPixel calls, same
structure and comments otherwise unchanged (illumination-off-first
ordering, the button-release ISR, cancellation checkpoints):

```cpp
CaptureOutcome runFullCaptureWithIllumination(bool (*checkStillActive)()) {
  ledOn();
  setStripWhite();  // no BLE round trip -- effectively instant now
  if (checkStillActive && !checkStillActive()) { ... }

  initCamera();
  capturePhotoToRAM();
  sendPhotoBase64();
  deinitCamera();
  if (checkStillActive && !checkStillActive()) { ... }

  initCameraAnalysis();
  RgbAverage avg = captureAndAnalyzeCenterColor(ANALYSIS_ROI_RADIUS_FRACTION);
  Serial.printf(/* unchanged */);
  deinitCamera();

  ledOff();

  uint8_t r = (uint8_t)constrain(avg.r + 0.5f, 0.0f, 255.0f);
  uint8_t g = (uint8_t)constrain(avg.g + 0.5f, 0.0f, 255.0f);
  uint8_t b = (uint8_t)constrain(avg.b + 0.5f, 0.0f, 255.0f);
  fadeStripToColor(r, g, b, LED_FADE_DURATION_MS);  // 300ms, unchanged from the Hue version

  return CAPTURE_DONE;
}
```

`setup()` calls `initNeoPixelStrip()` instead of `initBle()` +
`warmUpHueConnection()` — no pre-warming needed, initialization is
synchronous and effectively instant.

Serial commands: `'c'` and `'a'` unchanged in meaning. `'b'`, `'d'`,
`'h'`, `'o'`, `'l'`, `'f'` (all BLE-only) are removed. A new `'t'` command
calls `setStripColor(255, 0, 0)` — pure red, an easy hardware sanity
check independent of a full capture cycle.

## 3. `platformio.ini`

Remove `h2zero/NimBLE-Arduino@^1.4.0`; add
`adafruit/Adafruit NeoPixel@^1.12.0` (or the latest stable at
implementation time).

## Error handling

- No connection/bonding failure modes exist on this branch — the strip is
  directly wired, not a Bluetooth peripheral. There's nothing analogous to
  a failed `connect()` to handle.
- The only real risk is `LED_STRIP_PIXEL_COUNT` not matching the strip's
  actual pixel count once measured. Either direction is harmless: too low
  slightly undercounts the brightness margin (stays safely under the
  current budget); too high just leaves the strip's tail pixels dark. The
  constant is flagged clearly as a placeholder to correct.
- Same illumination-LED-off guarantees as the existing `sensor` branch
  (interrupt-driven cutoff on button release, `ledOff()` on every capture
  path) — unaffected by this change.

## Testing

Manual hardware test only (consistent with the rest of this project):
1. Flash, confirm `'c'`/`'a'` still work as before.
2. `'t'` — confirm the strip lights solid red at the expected (capped)
   brightness, sanity-checking wiring and the current cap independent of
   a full capture.
3. Press and hold the button through a full cycle — confirm the strip
   goes white in step with the illumination LED, then fades to the
   measured color after capture.
4. Press and release early (before/after the debug capture stage) —
   confirm the same cancellation behavior as the `sensor` branch (LED off
   immediately, "Cancelled" printed, no stray strip state).
5. Rapid repeated presses — confirm the existing cooldown still holds.
6. Once the actual pixel count is known, correct `LED_STRIP_PIXEL_COUNT`
   and re-verify the strip still looks fully lit (no dark tail) and that
   the current draw assumption still holds.

## As-built deltas (after hardware verification)

The sections above are the original design. Real-hardware testing changed
the following; where they disagree, this section governs.

- **Strip data pin is D9/GPIO8, not D10/GPIO9.** The D10 connector footprint
  on this carrier board never drove the strip (wiring, common ground and
  power all confirmed); D9 worked as a diagnostic swap and is now the pin.
- **Gamma correction.** Every strip write goes through
  `Adafruit_NeoPixel::gamma32()` in `showSolidColor()`. Without it a
  correctly measured red (`#FF3124`) rendered as a washed-out salmon.
- **`setStripWhite()` was removed.** Fading to white is
  `fadeStripToColor(255, 255, 255, ...)`, so the strip eases into white at
  capture start instead of snapping.
- **Fade duration is 1000 ms** (`LED_FADE_DURATION_MS` in `main.cpp`), not
  300 ms, and one constant drives all three transitions: to white at capture
  start, to measured color at the end, and to off on cancel.
- **Cancelled captures fade the strip off** (both cancellation checkpoints)
  instead of leaving it stuck white. The illumination LED still cuts
  instantly via the release ISR; only the strip's own transition is eased.
- **New `color_bias.h/.cpp`.** The strip shows the "color-biased +
  normalized" transform from `tools/capture_photo.py` (HSV hue rotation
  toward red, then rescale so R=255) rather than the raw reading.
  `HUE_SHIFT_TOWARD_RED` is tuned by eye and is currently `0.6`; the Python
  tool's constant is separate and not kept in sync. Serial output stays the
  raw, unbiased reading.
- **Camera exposure** stays at `aec_value = 300`. It was briefly lowered to
  150 while chasing a "too bright / not red" symptom that was actually the
  missing strip gamma.
- **`LED_STRIP_PIXEL_COUNT = 50`** is confirmed against the physical strip.
- **Standalone boot.** `setup()` initializes the LED, button and strip before
  a bounded (3 s) wait for USB Serial, instead of blocking forever on
  `while (!Serial)`, so the rig runs without a PC attached.
- **`g_lastR/G/B` default to off**, matching the cleared strip, so the first
  capture after boot fades in instead of snapping to white.
