# RedPole finger-color sensor: session handoff

Written for the next Claude agent picking this up on another computer.
State described here is as of the 2026-12-01 hardware bring-up commit on
`as7341-test` (after `7005318`). Where this
file and an older spec/plan disagree, this file and the "As-built deltas"
section of `docs/superpowers/specs/2026-09-08-neopixel-led-strip-design.md`
win.

## 0. TL;DR

RedPole is a novel finger-color sensor: a light and a sensor sit on the same
side, light diffuses through a fingertip, and the measured color is shown on
an LED. Firmware is PlatformIO/Arduino on a Seeed XIAO ESP32S3 Sense.

- **`neopixel-strip` is finished and hardware-verified.** Button press lights
  an illumination LED, the camera measures the finger's color, and a
  50-pixel NeoPixel strip fades to that color. (This replaced an earlier
  Philips Hue bulb version.)
- **`as7341-test` is a hardware-verified bring-up test** (2026-12-01) for an
  Adafruit AS7341 spectral sensor, being evaluated to replace the camera.
  Wired, flashed and read with a finger on a same-side ring light; see
  section 7 for results. `tools/as7341_color.py` shows the sensed color live.
- **Immediate next step:** the design decision in section 9 item 2 (how the
  AS7341 replaces the camera), starting with brainstorming.

## 1. Standing instructions from the user (follow these)

1. **Always warn before testing or flashing hardware.** Say "Heads up: what
   I'm about to do. OK to proceed?" and wait for the go-ahead. The user said
   "always warn me before you're going to test camera"; it applies to every
   flash and every hardware test.
2. **The illumination LED must reliably turn off whenever it is not
   triggered. This is the highest priority.** In the capture flow a hardware
   interrupt (RISING on the button pin) cuts it, independent of any blocking
   call. Any new code that turns it on needs an off path on every exit,
   including failures and timeouts.
3. **Repeatability matters more than absolute color accuracy.**
4. **Tuning is by eye and the user changes their mind often.** Exposure went
   300 -> 150 -> 300; hue shift went 0.8 -> 0.6 -> 0.7 -> 0.65 -> 0.6. Keep
   tunables as easy-to-flip `#define`s, make the change they ask for, and
   don't over-argue. The user reports results briefly ("yup", "no", a color
   description). Ask direct yes/no questions about what they see.
5. **Commit hygiene.** Commit and push when asked. Never sweep in
   `.vscode/extensions.json` (the user's editor adds a pioarduino
   recommendation) or the unrelated untracked folders `.worktrees/`,
   `audio_prototype/`, `patch_prototype/`.
6. The user's global `~/.claude/CLAUDE.md` on the original machine says to
   prefix shell commands with `rtk` (a token-saving proxy). Optional on a
   machine that doesn't have it.
7. Workflow used here: the `superpowers` skills (brainstorming -> writing
   plans -> subagent-driven development; systematic-debugging for hardware
   bugs). Small tweaks were done directly. New features should still go
   through brainstorming first.

## 2. Hardware

XIAO ESP32S3 Sense on a carrier board that has two LED-strip connector
footprints. Camera is an OV3660 (replaced once after a real hardware fault,
slightly adjusted by the user later).

| XIAO pin | GPIO | Use |
|---|---|---|
| D0 | 1 | Illumination LED, MOSFET gate (active HIGH) |
| D1 | 2 | free |
| D2 | 3 | Button (to GND, `INPUT_PULLUP`) |
| D3 | 4 | free |
| D4 | 5 | I2C SDA (AS7341) |
| D5 | 6 | I2C SCL (AS7341) |
| D6 / D7 | 43 / 44 | free (UART TX / RX) |
| D8 | 7 | free (SPI SCK) |
| D9 | 8 | NeoPixel strip data |
| D10 | 9 | free on the XIAO, but **the carrier's D10 strip connector is dead** |

- The camera uses internal pins (GPIO 10-18, 38-40, 47-48), so no conflict.
- D-to-GPIO mapping was checked against Seeed's wiki.
- Strip: 50 x WS2812B-compatible (AlitoVe), 5V/DIN/GND, `NEO_GRB`. One shared
  4A 5V supply powers strip, illumination LED and ESP32/camera. Strip
  brightness is capped so its worst case stays near 2000 mA, derived from
  constants in `neopixel_handler.h`, not hardcoded.
- AS7341 wiring: VIN->3V3, GND->GND, SDA->D4, SCL->D5. The Adafruit board
  also has a STEMMA QT port (no soldering needed with a cable).

## 3. Branches

| Branch | On remote | State |
|---|---|---|
| `main` | yes | untouched by this work |
| `sensor` | **no (local only)** | Hue-bulb BLE version, legacy. Its commits are ancestors of the two branches below. Push it if the user wants it on the remote. |
| `neopixel-strip` | yes | Finished NeoPixel version. Full capture flow. |
| `as7341-test` | yes | Off `neopixel-strip`. **`main.cpp` is replaced** by the AS7341 test; the capture flow lives only on `neopixel-strip`. Don't merge `main.cpp` blindly. |

## 4. Code map (`src/`)

- `main.cpp`: on `as7341-test`, the AS7341 test. On `neopixel-strip`, the
  capture orchestration (see section 5).
- `camera_handler.*`: camera init plus JPEG debug capture and RGB565 color
  analysis. Fixed exposure/gain/white balance: `aec_value=300`,
  `agc_gain=0`, `wb_mode=2` (Cloudy), SVGA, `jpeg_quality=6`. Analysis ROI is
  a circle of radius `0.375` of the shorter frame dimension.
- `button_handler.*`: debounced `TriggerButton` (30 ms).
  `isPhysicallyPressed()` does a direct pin read for safety checks, because
  the cached state goes stale during blocking captures.
- `led_handler.*`: MOSFET gate. `ledOff()` is `IRAM_ATTR` because the button
  ISR calls it.
- `neopixel_handler.*`: strip driver (gamma-corrected, fades).
- `color_bias.*`: hue-shift-toward-red plus normalize, ported from Python.
- `as7341_handler.*`: AS7341 test driver.
- `touch_handler.*`: dead code from an earlier iteration, not used.
- `tools/capture_photo.py`: host-side viewer/analyzer (section 8).
- `tools/as7341_color.py`: live AS7341 color viewer (section 8).
- `docs/superpowers/specs|plans/`: design specs and plans for each phase.

## 5. Capture flow on `neopixel-strip` (hardware-verified)

Button press -> illumination LED on (instant) -> strip fades to white ->
cancel check -> debug JPEG streamed over serial as base64 -> cancel check ->
RGB565 analysis -> `Center RGB: ...` line -> illumination LED off -> strip
fades to the measured color. Cancelled captures (early release) fade the
strip off. Button cooldown is 2 s. Serial commands: `c` debug capture, `a`
capture and analyze, `t` strip solid red.

Color pipeline for the strip: raw average RGB -> HSV hue rotated toward red by
`HUE_SHIFT_TOWARD_RED` (firmware currently `0.6`) -> scaled so R=255 ->
`gamma32()` -> strip. Serial output stays the raw, unbiased reading.

## 6. Lessons learned (don't repeat these)

**Camera**
- Tune against raw RGB565 per-channel min/max, never the JPEG. The JPEG and
  RGB565 pipelines diverge non-uniformly.
- Clipping to 255 in a bright ring near the aperture edge is expected light
  bleed; only the center ROI is used.
- RGB565 needs a byte swap before extracting 5-6-5 fields.
- An apparent "too bright / not red" reading once turned out to be the strip's
  missing gamma, not the camera. Check the display path before retuning
  exposure.

**NeoPixel**
- Without `gamma32()`, a correct `#FF3124` reading looked pale salmon.
- `g_lastR/G/B` must default to off, matching the cleared strip, or the first
  fade after boot snaps instead of easing.
- The D10 connector never drove the strip despite correct wiring/ground/power;
  D9 works.

**USB / serial**
- Never use an unbounded `while (!Serial)`: with native USB-CDC the board
  hangs forever standalone. Init hardware first, then wait at most 3 s.
- Opening the serial port from Python resets the board. Wait ~3 s before
  sending commands.
- The port is busy while `capture_photo.py` is open; close it before
  flashing.
- The COM port changed between sessions (COM8, then COM3, then COM8 on the
  2026-12-01 machine). Check with `python -m serial.tools.list_ports`.
- On the 2026-12-01 machine, opening the port did **not** reset the board
  (no boot banner); toggle RTS to reset if you need the banner.
- If the board vanishes from USB entirely (no COM port and no failed device
  in Device Manager), suspect the sensor wiring or the cable before the
  firmware. It came back after the AS7341 was disconnected and rewired.
- On that machine `python` on PATH is KiCad's bundled interpreter (no Tk);
  build `tools/venv` from the user's own Python 3.11
  (`%LOCALAPPDATA%\Programs\Python\Python311\python.exe`).

**AS7341 / ring light**
- With the ring light, the LED reaches the sensor only through the finger.
  With nothing on the sensor, a lit read equals a dark read; that is not an
  LED fault. Test with a finger in place.
- An uncovered sensor in room light reads high (Clear ~8700, NIR highest at
  256x / 150 ms). Take the dark reference with the finger on.
- Image dumps are huge base64 floods. When scripting, filter for lines like
  `Center RGB`.

**Hue/BLE (legacy, `sensor` branch)**
- NimBLE-Arduino, not the classic BLE library (the classic one hung on
  connect).
- The bulb needs a bonded link: `NimBLEDevice::setSecurityAuth(true, true,
  true)`. Do **not** call `setOwnAddrType(BLE_OWN_ADDR_RANDOM)` (gives
  ENOADDR). The bulb's own address type is random.
- Keep one persistent connection (a fresh connect costs 1-2 s) and fade in
  xy chromaticity space; RGB-space fades swung through purple.

## 7. AS7341 evaluation and the current test

**Why AS7341.** It has 8 narrow visible bands (415-680 nm) plus Clear and NIR,
so it can resolve hemoglobin features (~415 nm Soret band, 540-580 nm bands,
the edge near 600 nm). Gain goes to 512x with a wide integration range.
TCS34725 (RGBC with an IR-blocking filter) and VEML6040 (RGBW) are coarse
3-band sensors, roughly what the camera gave. Adafruit lists the TCS34725 as
discontinued. The Adafruit AS7341 board has **no illumination LED**, only a
power indicator (cuttable jumper on boards from 26 Apr 2023; its location
isn't documented), so the light source is the user's own MOSFET LED. Plan
for a light baffle (LED must reach the sensor only via the finger), a
diffuser, a dark reading for ambient subtraction, and a source with energy
in the bands of interest (a white LED gives almost nothing at 680 nm/NIR).
Waveshare's AS7341 module was not checked.

**The test (`as7341-test`).**
- Interpretation: "power LEDs" = the MOSFET illumination LED on D0.
- Commands: `r` or the button = LED on, read, LED off, print a table; `d` =
  dark read (LED stays off); `s` = stream with LED on (auto-stops after 30
  s); `+`/`-` = gain; `?` = help plus the current settings line.
- Starts at 256x gain, ATIME=29, ASTEP=1799 (~150 ms per pass, two passes
  per read, full scale 54000) with a 200 ms LED settle, so the LED is on
  ~500 ms per lit read. The user asked for a longer on-time than the original
  ~150 ms (16x, ASTEP=599, 50 ms settle). Full scale grows with ASTEP up to
  the 65535 cap at ASTEP=2183, so longer passes don't push toward saturation
  until then.
- Library: `adafruit/Adafruit AS7341@^1.4.0` plus `adafruit/Adafruit BusIO`
  (PlatformIO resolves both; the build passes).
- It uses the non-blocking `startReading()` / `checkReadingProgress()` with
  our own 2 s timeout. The library's `readAllChannels()` can wait forever on
  a stuck sensor, which would leave the LED on.

**Verified on hardware (2026-12-01), finger on a same-side ring light:**
- Sensor found at 0x39 on D4/D5 (an I2C scan showed nothing with SDA/SCL
  swapped, and both lines idle HIGH from the breakout's pull-ups).
- The non-blocking read path and channel layout work: Clear >= every F
  channel, NIR low under the LED, spectrum peaks at 590-630 nm.
- LED off after every `r`, after stopping `s`, and after failed reads.
- At 16x / 50 ms the signal was only ~3% of full scale (F1 ~13 counts). At
  256x / 50 ms: Clear ~8500 (~47% of 18000), F1 ~203, dark Clear ~37. The
  library's basic counts matched between 16x and 256x (0.661 vs 0.666), so
  gain scaling is linear. Repeat reads agreed within ~0.5%; streaming drifted
  ~1% over 3 s (LED warm-up).
- 256x / 150 ms was then flashed and confirmed by the user in the viewer
  (same orange). Full-scale formula not stress-tested (nothing saturated).

**Sensed color.** The finger reads orange (about `#FF9615`, xy 0.514/0.425,
uncalibrated), while looking through the finger reads deep red. This is
expected: same-side paths are a few mm and shallow, so 550-600 nm survives
that a full transmission path would absorb (Beer-Lambert), plus surface
reflection and the LED's own warm spectrum. The camera version's
`HUE_SHIFT_TOWARD_RED` was compensating for the same effect by eye.

## 8. Dev environment

PlatformIO env is `seeed_xiao_esp32s3`. On the original (Windows, Git Bash)
machine the CLI is `~/.platformio/penv/Scripts/pio.exe`.

    pio run -e seeed_xiao_esp32s3
    pio run -e seeed_xiao_esp32s3 -t upload --upload-port COM3

Python tooling (run from a project-local venv, never system Python; the venv
is gitignored, so recreate it on a new machine):

    python -m venv tools/venv
    tools\venv\Scripts\activate
    pip install -r tools/requirements.txt
    python tools/capture_photo.py --port COM3 --mode analyze

Modes: `capture` (`c`), `analyze` (`a`, adds the on-device color analysis and
an ROI overlay), `listen` (passive, for button-triggered captures). Its
`HUE_SHIFT_TOWARD_RED` is `0.8` and is **not** synced with the firmware's
`0.6`. `tools/README.md` is stale: it mentions only the basic capture mode and
the `sensor` branch.

AS7341 live color viewer (Tk window; needs a Python with Tk):

    tools\venv\Scripts\python.exe tools\as7341_color.py --port COM8

Buttons/keys: Read (`r`), Live (space, repeats single lit reads, so closing
it can never leave the LED on), Dark ref (`d`, auto at startup and after a
gain change), Gain +/-. Shows the estimated color (CIE-weighted bands ->
sRGB, brightness-normalized, uncalibrated), a strip preview using the
firmware's 0.6 hue shift, and the dark-subtracted spectrum. Tests:
`tools\venv\Scripts\python.exe -m pytest tools/`. Close the viewer before
flashing; it holds the port.

`.superpowers/sdd/progress.md` (the subagent-workflow ledger) is local-only and
won't exist on another machine. All three recorded plans are complete.

## 9. Open items

1. ~~Run the AS7341 test on hardware~~ Done 2026-12-01 (section 7). Not yet
   tried: the button press as the only trigger in a clean run (a few
   unexplained "Lit reading" lines appeared once; likely the user pressing
   it), and the unplug-mid-stream fault test.
2. **Design decision, needs brainstorming first:** how the AS7341 would
   replace the camera in the capture flow: mapping bands to RGB (calibration),
   feeding the existing bias/normalize/gamma pipeline, light source choice,
   baffle/diffuser, and whether to keep the camera. Idea raised with the user
   for the orange-vs-red gap: take a white reference I0 (paper/PTFE in place
   of the finger), compute per-band T = I/I0, and show I0 * T^k to simulate a
   k-times-longer path (k ~3-5 by eye) instead of a hue rotation. Offered as
   a viewer slider first; not built yet. Hardware options: wider ring-to-
   sensor spacing, an opaque wall so light reaches the sensor only through
   tissue, cross-polarizers to cut surface reflection.
3. **Undecided review findings on `neopixel-strip`:**
   - Keep the Python `HUE_SHIFT_TOWARD_RED` in sync with the firmware (set it
     to match), or document that they're intentionally different? The strip
     also applies gamma and normalization, so they legitimately may differ.
   - The 1000 ms fade-to-white runs before the capture starts and before the
     first cancel check, so every capture illuminates the finger ~1 s longer
     and a quick tap reports "Cancelled" ~1 s late (the LED itself still cuts
     instantly via the ISR). Options: a shorter pre-capture ramp, or check the
     button inside the fade.
4. Push the `sensor` branch if the user wants the Hue version on the remote.
5. Refresh `tools/README.md` (also add `as7341_color.py`).
6. `src/color_bias.cpp`'s comment says R=179.3 G=70.2 B=25.1 -> `#FF3124`;
   that is the old 0.8 shift. At the current 0.6 it gives `#FF3D24` (see
   `tools/test_as7341_color.py`). Comment only.
