# Hue Bridge (local API) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the Hue-over-Bluetooth code on `hue-bridge` with a module that has the ESP32 send color/brightness/fade requests, over Wi-Fi, to up to 8 selected lights on the user's Hue Bridge (same color on every light for now, with a seam for per-light differences), with all setup done over serial.

**Architecture:** Four small modules under `src/`: `hue_logic` (pure functions, no Arduino/network), `hue_settings` (flash storage), `hue_bridge` (Wi-Fi, HTTPS, fade state machine), `hue_commands` (serial `wifi`/`hue` commands). `main.cpp` keeps its capture flow and swaps the Hue calls. There is no host compiler on this machine, so the pure logic is tested by an **on-device self-test** (`hue selftest` over serial) and everything else by build plus hardware checks.

**Tech Stack:** PlatformIO, Arduino-ESP32 2.0.x (`WiFi`, `WiFiClientSecure`, `HTTPClient`, `ESPmDNS`, `Preferences`), `bblanchon/ArduinoJson@^7` (response parsing only). Removes `h2zero/NimBLE-Arduino`.

**Spec:** `docs/superpowers/specs/2026-12-08-hue-bridge-design.md` (read it; this plan argues from it). `tools/hue_bridge.py` is the working reference for every request shape.

## Global Constraints

- Branch `hue-bridge` (from `origin/hue-ble`). Two bulbs are already on the bridge (more may follow); bridge is `192.168.0.100`. `HUE_MAX_LIGHTS` is 8.
- API v2 only, HTTPS 443, header `hue-application-key`. TLS: `WiFiClientSecure::setInsecure()` (known gap in the spec).
- Pair: `POST /api` body `{"devicetype":"redpole#esp32","generateclientkey":true}`; answer `[{"success":{"username":"<key>"}}]`, or `error` with `type` 101 until the link button is pressed.
- Control: `PUT /clip/v2/resource/light/<id>`; body keys in this order: `color`, `dimming`, `on`, `dynamics`, e.g. `{"color":{"xy":{"x":0.7350,"y":0.2650}},"dimming":{"brightness":30.0},"on":{"on":true},"dynamics":{"duration":1500}}`. Success is HTTP 200 and `"errors":[]`.
- Brightness 30.0 (percent) on every color/white request. Defaults in code: `HUE_FADE_TOTAL_MS 3000`, `HUE_REQUEST_TIMEOUT_MS 3000`, `HUE_FAILURE_BACKOFF_MS 5000`.
- Fade route: waypoint `rgb(255,150,20)` (xy 0.5849, 0.3950); two legs only if the target is farther from white (xy 0.3127, 0.3290) than the waypoint by more than 0.02; leg 1 = total/2, leg 2 = the rest.
- Never block the button/LED/camera path: every network call has a 3 s timeout; after a failure Hue calls return at once for 5 s; Wi-Fi uses auto-reconnect and no boot-time wait. The release ISR and `ledOff()` are untouched.
- Several lights: one capture event sends one request per saved light, back-to-back (leg 1 to all, later leg 2 to all); each light's color is `hueCommandForLight(index, r, g, b)` (identity for now). A *network* failure starts the 5 s backoff and skips the rest of the burst; a *per-light* error (HTTP 200 with non-empty `errors`) is only logged and the other lights still get theirs.
- The serial loop lowercases lines; `wifi`/`hue` commands must be parsed from the original-case line. Secrets are never printed in full.
- NVS namespace `hue`; keys `ssid`, `pass`, `ip`, `key`, `count`, and per light `lid0`..`lid7` (id) and `lname0`..`lname7` (name).
- Before every flash or hardware test, tell the user ("Heads up: ...") and wait for a go-ahead. Flash command: `~/.platformio/penv/Scripts/pio.exe run -e seeed_xiao_esp32s3 -t upload --upload-port <COM>` (last used COM3; confirm). Close any program holding the port first.
- Build check: `~/.platformio/penv/Scripts/pio.exe run -e seeed_xiao_esp32s3` ends in `SUCCESS`.

## Review Focus

Each line below has its check in the task named in brackets.
1. A Wi-Fi password with capitals, symbols or spaces, or an over-long SSID/password, must be stored exactly or rejected, never corrupted or overflowed. [Task 1 self-test; Task 2 hardware]
2. Pressing the button again mid-fade must cancel the pending second leg so it can't repaint any bulb after the new white. [Task 5]
3. A wrong bridge IP or Wi-Fi off at press time: the capture still completes with the LED off, and the Hue calls cost one 3 s timeout in total (not one per light), then nothing for 5 s; one unreachable bulb never stops the others. [Task 4, Task 7]
4. Not paired / no light saved: calls are skipped with a clear one-line message, no crash. [Task 4]
5. Reboot keeps settings (key and the whole light list); `hue forget` clears the key and the light list but not the Wi-Fi. [Task 2, Task 3]

---

### Task 1: Pure logic + on-device self-test

**Files:**
- Create: `src/hue_logic.h`, `src/hue_logic.cpp`, `src/hue_selftest.cpp`
- Modify: `src/main.cpp` (loop: temporary `hue selftest` hook)

**Interfaces:**
- Produces (`hue_logic.h`, plain C++, includes only `<stdint.h>`, `<stddef.h>`):
  - `#define HUE_BRIGHTNESS_PERCENT 30.0f`, `HUE_WAYPOINT_R 255`, `HUE_WAYPOINT_G 150`, `HUE_WAYPOINT_B 20`
  - `void hueRgbToXy(uint8_t r, uint8_t g, uint8_t b, float* x, float* y);` (same math as `rgbToXy` in `ble_handler.cpp`; black gives 0,0)
  - `struct HueState { bool hasColor; float x, y; bool hasBrightness; float brightnessPercent; int on; /* -1 unset, 0, 1 */ int32_t durationMs; /* <0 unset */ };`
  - `int hueBuildStateBody(const HueState& s, char* out, size_t cap);` returns length, or -1 if the buffer is too small or nothing is set. Key order color, dimming, on, dynamics; x, y with 4 decimals; brightness with 1 decimal.
  - `struct HueFadePlan { bool twoLegs; uint8_t targetR, targetG, targetB; uint32_t leg1Ms, leg2Ms; };`
  - `HueFadePlan huePlanFade(uint8_t r, uint8_t g, uint8_t b, uint32_t totalMs);` single leg: `twoLegs=false`, `leg1Ms=totalMs`, `leg2Ms=0`.
  - `bool hueParseWifiLine(const char* rest, char* ssid, size_t ssidCap, char* pass, size_t passCap);` `rest` is the text after `wifi `: SSID is the first word, password is the rest (spaces kept), outer whitespace trimmed, case kept; false if either is missing or does not fit (SSID max 32 chars, password max 63).
  - `void hueMaskSecret(const char* secret, char* out, size_t cap);` empty -> `(not set)`, anything else -> `(set)`. Reveals no characters and no length (changed after a security review; see the ledger).
- Produces (declared at the bottom of `hue_logic.h`, defined in `hue_selftest.cpp`, which includes Arduino): `void hueRunSelfTest();` prints `PASS <name>` / `FAIL <name>: <detail>` per case and a final `hue selftest: N/N passed`.

- [ ] **Step 1: Write the self-test first.** In `hue_selftest.cpp`, one function per case, using a tiny `check(name, bool, detail)` helper. Cases and exact assertions:
  - `xy_white`: `hueRgbToXy(255,255,255)` is within 0.001 of (0.3127, 0.3290). `xy_red`: (255,0,0) within 0.001 of (0.7350, 0.2650). `xy_black`: (0,0,0) gives exactly (0,0).
  - `body_color`: state from red + brightness 30 + on 1 + duration -1 equals `{"color":{"xy":{"x":0.7350,"y":0.2650}},"dimming":{"brightness":30.0},"on":{"on":true}}`.
  - `body_off`: only `on=0` equals `{"on":{"on":false}}`. `body_duration`: add `durationMs=2500` and the body ends with `,"dynamics":{"duration":2500}}`.
  - `body_small_buffer`: `cap=10` returns -1. `body_empty`: nothing set returns -1.
  - `fade_two_legs`: `huePlanFade(255,49,36,3000)` is `twoLegs`, `leg1Ms=1500`, `leg2Ms=1500`. `fade_odd_total`: total 3001 gives legs summing to 3001.
  - `fade_single_at_waypoint`: (255,150,20) is not `twoLegs`, `leg1Ms=3000`. `fade_single_near_white`: (250,240,235) is not `twoLegs`.
  - `wifi_basic`: `"Home pass"` -> ssid `Home`, pass `pass`. `wifi_spaces`: `"Home my pass phrase"` -> pass `my pass phrase`. `wifi_case_symbols`: `"MixedCase Pa$$W0rd!"` kept exactly. `wifi_trim`: `"  Net   pw  "` -> `Net`, `pw`.
  - `wifi_missing`: `"OnlyName"` and `""` return false. `wifi_too_long`: a 33-char SSID and a 64-char password each return false.
  - `mask_empty` -> `(not set)`; `mask_set_short` (`"abc"`) and `mask_set_long` (`"abcdefgh"`) -> `(set)`; `mask_leaks_nothing`: masking `"supersecretpassword"` contains neither `su` nor `rd`.
- [ ] **Step 2: Hook and fail.** In `main.cpp`, `#include "hue_logic.h"` and add `else if (cmd == "hue selftest") { hueRunSelfTest(); }` in `loop()`. Build. Expected: compile **fails** (`hue_logic.h` does not exist yet).
- [ ] **Step 3: Implement `hue_logic.h/.cpp`** to the signatures above. `hueBuildStateBody` uses `snprintf` into the buffer in the fixed key order; `huePlanFade` compares `hypot(target - white)` to `hypot(waypoint - white)` in xy with the 0.02 margin.
- [ ] **Step 4: Build.** Expected `SUCCESS`.
- [ ] **Step 5: Flash (heads-up first) and run.** Send `hue selftest` over serial. Expected: every line `PASS ...` and `hue selftest: <N>/<N> passed`.
- [ ] **Step 6: Commit** `src/hue_logic.*`, `src/hue_selftest.cpp`, `src/main.cpp`: "Add Hue pure logic with an on-device self-test".

### Task 2: Settings storage, Wi-Fi, and setup commands

**Files:**
- Create: `src/hue_settings.h/.cpp`, `src/hue_commands.h/.cpp`
- Modify: `src/main.cpp` (loop keeps the original-case line; dispatch to `handleHueCommand`)

**Interfaces:**
- Consumes: `hueParseWifiLine`, `hueMaskSecret`, `hueRunSelfTest` (Task 1).
- Produces:
  - `#define HUE_MAX_LIGHTS 8`; `struct HueLight { char id[40]; char name[40]; };` `struct HueSettings { char ssid[33]; char pass[64]; char bridgeIp[16]; char appKey[64]; int lightCount; HueLight lights[HUE_MAX_LIGHTS]; };`
  - `void hueLoadSettings(HueSettings* out);` `bool hueSaveSettings(const HueSettings& s);` (namespace `hue`, keys per Global Constraints)
  - `void hueApplyDefaults(HueSettings* s, const char* ssid, const char* pass, const char* ip, const char* key);` fills only empty fields; a default that doesn't fit is ignored. `hueLoadSettings` applies the optional private defaults `HUE_DEFAULT_WIFI_SSID`, `HUE_DEFAULT_WIFI_PASS`, `HUE_DEFAULT_BRIDGE_IP`, `HUE_DEFAULT_APP_KEY` from the gitignored `src/hue_secrets.h` (`__has_include`; committed template `src/hue_secrets.example.h`). Self-test cases: `defaults_fill_empty`, `defaults_keep_saved`, `defaults_empty_ignored`, `defaults_too_long_ignored`.
  - `bool handleHueCommand(const String& originalLine);` true if the line was a `wifi ...` or `hue ...` command (matched case-insensitively, arguments in original case). Handles `wifi <ssid> <password>` (save, then `WiFi.begin` and wait up to 15 s, print the IP or the failure), `hue ip <addr>`, `hue status`, `hue forget`, `hue selftest`. `hue pair`, `hue lights`, `hue add`, `hue remove` are added in Task 3.
- `hue status` prints: Wi-Fi state and IP, SSID (plain), password masked, bridge IP, key masked, the saved lights numbered from 1 (name and id), free heap. `hue forget` clears the key and the light list, not the Wi-Fi.

- [ ] **Step 1: Implement** the files above; `main.cpp` loop becomes `String raw = Serial.readStringUntil('\n'); raw.trim(); String cmd = raw; cmd.toLowerCase();` and tries `handleHueCommand(raw)` before the existing chain; remove the Task 1 `hue selftest` hook (now handled in `hue_commands`).
- [ ] **Step 2: Build.** Expected `SUCCESS`.
- [ ] **Step 3: Hardware check (heads-up, flash).** `wifi <your 2.4 GHz network> <password>` (a password with capitals/symbols): expect an IP printed. `hue status` shows the password masked. Reset the board: `hue status` still shows the saved SSID. `hue ip 192.168.0.100` then `hue status` shows it. `hue forget` clears bridge key/light but `hue status` still shows the SSID.
- [ ] **Step 4: Commit:** "Add Hue settings storage, Wi-Fi join, and setup commands".

### Task 3: HTTPS client, pairing, listing lights

**Files:**
- Create: `src/hue_bridge.h/.cpp`
- Modify: `src/hue_commands.cpp` (add `hue pair`, `hue lights`, `hue add`, `hue remove`), `platformio.ini` (add `bblanchon/ArduinoJson@^7.0.0`)

**Interfaces:**
- Consumes: `HueSettings`, `hueLoadSettings/hueSaveSettings` (Task 2).
- Produces (`hue_bridge.h`):
  - `void initHueBridge();` loads settings, sets `WIFI_STA` + auto-reconnect, calls `WiFi.begin` if an SSID is saved, returns without waiting.
  - `bool hueWifiUp();`
  - `int hueRequest(const char* method, const char* path, const char* body, String* responseOut, bool useKey = true);` one HTTPS request to the saved bridge IP with the 3 s connect/response timeouts, kept alive between calls; returns the HTTP status or -1 on failure; logs `[hue] <METHOD> <path> -> <status> in <ms> ms`.
  - `const HueSettings& hueSettings();` `void hueUpdateSettings(const HueSettings& s);` (saves too).
- `hue pair`: if no saved IP, find one with `MDNS.queryService("hue","tcp")` (print what was found; if none, tell the user to run `hue ip <addr>`); then poll `POST /api` every 2 s for up to 60 s, printing "press the link button" until `success`, then save the key. `hue lights` prints `n. <name> id=<id> on=<..> brightness=<..>%` from `GET /clip/v2/resource/light` (parse `data[]` with ArduinoJson). `hue add <n>` appends light n of the last listing to the saved list (no duplicates, at most `HUE_MAX_LIGHTS`); `hue remove <n>` removes the n-th saved light (numbered as `hue status` shows them).

- [ ] **Step 1: Implement** the above. `useKey=false` omits the key header (pairing).
- [ ] **Step 2: Build.** Expected `SUCCESS`.
- [ ] **Step 3: Hardware check (heads-up, flash).** `hue pair` and press the bridge link button: expect "paired". `hue lights` shows both lamps. `hue add 1`, `hue add 2`; reset; `hue status` still shows the key (masked) and both lights; `hue remove 2` then `hue add 2` round-trips.
- [ ] **Step 4: Memory spike (spec requirement).** Note `hue status` free heap. Run `v` (camera capture), then `hue lights` again, then `w`. Expected: captures and Hue requests both succeed and free heap stays well above zero. If a camera init fails or a Hue request returns -1 with an out-of-memory log, add `void hueCloseConnection();` to `hue_bridge.h` and call it before `initCameraAnalysis()` in the capture paths (reopen is automatic); otherwise add nothing.
- [ ] **Step 5: Commit:** "Add Hue bridge HTTPS client, pairing, and light listing".

### Task 4: Per-light seam, instant control of all lights, failure handling

**Files:**
- Modify: `src/hue_logic.h/.cpp`, `src/hue_selftest.cpp` (the seam), `src/hue_bridge.h/.cpp`

**Interfaces:**
- Consumes: `hueRequest`, `hueSettings`, `HueState`/`hueBuildStateBody`, `hueRgbToXy`, `HUE_BRIGHTNESS_PERCENT` (Tasks 1-3).
- Produces:
  - (`hue_logic.h`) `struct HueRgb { uint8_t r, g, b; };` and `HueRgb hueCommandForLight(int lightIndex, uint8_t r, uint8_t g, uint8_t b);` the one place per-light behavior will go; today it returns the measured color for every index.
  - `bool hueBridgeReady();` Wi-Fi up, key and at least one light saved, and not inside the failure backoff.
  - `void hueSetWhite();` `void hueSetColor(uint8_t r, uint8_t g, uint8_t b);` `void hueSetOff();` each sends one `PUT` per saved light, back-to-back in saved order (white/color: color + 30.0 brightness + on, the color for light `i` being `hueCommandForLight(i, ...)`; off: `on:false`), and each calls `hueCancelFade()` first.
  - `void hueCancelFade();` (does nothing yet; Task 5 fills it in).
  - A *network* failure (status -1 or non-2xx) logs one line, starts the 5 s backoff, and skips the rest of that burst. A *per-light* error (HTTP 200 with `errors` not `[]`) is only logged; the other lights still get their request. While Wi-Fi is down, the backoff is running, or the key/lights are missing, these calls return at once and print one short reason line at most once per backoff period.

- [ ] **Step 1: Seam test first.** Add `light_command_same` to `hue_selftest.cpp`: `hueCommandForLight(0, 255, 49, 36)` and `hueCommandForLight(1, 255, 49, 36)` both return (255, 49, 36). Build: expected compile **fails** (`hueCommandForLight` undeclared). Then declare and implement it (identity) in `hue_logic.h/.cpp`; build `SUCCESS`. It runs at the next flash with the rest of the self-test: `hue selftest` must print all `PASS`.
- [ ] **Step 2: Implement** the control functions above.
- [ ] **Step 3: Build.** Expected `SUCCESS`.
- [ ] **Step 4: Hardware check (heads-up, flash).** `hue selftest` is all `PASS` including `light_command_same`. Temporarily map the existing `h` command to `hueSetColor(255,0,0)` and `o` to `hueSetOff()` in `main.cpp` (Task 6 finalizes): `h` turns both bulbs red at 30%, `o` turns both off; the log shows each request time. Then `hue ip 192.168.0.250` (wrong address) and `h`: it returns within about 3 s in total with one failure line (not one per light); a second `h` within 5 s returns instantly; `hue ip 192.168.0.100` restores it. `hue forget` then `h`: a "not paired" line, no crash.
- [ ] **Step 5: Commit:** "Add per-light seam and instant control of all lights with timeouts and backoff".

### Task 5: Two-leg fade

**Files:**
- Modify: `src/hue_bridge.h/.cpp`, `src/main.cpp` (call `hueBridgeTick()` once per `loop()`)

**Interfaces:**
- Consumes: `huePlanFade`, `HueFadePlan`, `hueBuildStateBody` (Task 1), the control plumbing (Task 4).
- Produces: `#define HUE_FADE_TOTAL_MS 3000` in `hue_bridge.h`; `void hueFadeTo(uint8_t r, uint8_t g, uint8_t b, uint32_t totalMs);` for each saved light `i`, plans a fade from `hueCommandForLight(i, r, g, b)` with `huePlanFade`, sends **leg 1 to every light now, back-to-back** (to the waypoint if that light's plan is `twoLegs`, else to its target) with `dynamics.duration = leg1Ms`, and records each light's leg 2; `void hueBridgeTick();` sends **leg 2 to every light in one burst** (each light's target, `duration = leg2Ms`) once `leg1Ms` has elapsed since leg 1 was sent; `hueCancelFade()` now clears a pending leg 2 for all lights, and `hueSetWhite/Color/Off` already call it.

- [ ] **Step 1: Implement** (state: `pending`, `sendLeg2AtMs`, and per light its target RGB and `leg2Ms`, sized `HUE_MAX_LIGHTS`; use `millis()` arithmetic that survives rollover).
- [ ] **Step 2: Build.** Expected `SUCCESS`.
- [ ] **Step 3: Hardware check (heads-up, flash).** Temporarily add a serial command `fade` calling `hueFadeTo(255,49,36,HUE_FADE_TOTAL_MS)`. From white, both bulbs: expect leg 1 to orange then leg 2 to red-orange on **both**, changing together by eye; the log shows the per-light request times, so note the time between the first and last request of a burst (the sync spread). Send `fade` then `h` within 1 s: expect no second leg on either bulb afterwards (the pending leg was cancelled).
- [ ] **Step 4: Commit:** "Add two-leg Hue fade with a non-blocking second leg".

### Task 6: Integrate into main.cpp and remove Bluetooth

**Files:**
- Modify: `src/main.cpp`, `platformio.ini`, `tools/README.md`
- Delete: `src/ble_handler.h`, `src/ble_handler.cpp`

**Interfaces:**
- Consumes: `initHueBridge`, `hueBridgeTick`, `hueSetWhite`, `hueSetOff`, `hueSetColor`, `hueFadeTo`, `HUE_FADE_TOTAL_MS`, `handleHueCommand`.

- [ ] **Step 1: Edit `main.cpp`.** Remove `#include "ble_handler.h"`, `HUE_BULB_ADDRESS`, `HUE_FADE_DURATION_MS`, `BLE_SCAN_DURATION_SEC`, `initBle()`, `warmUpHueConnection(...)`, and the `b`/`d` commands; add `#include "hue_bridge.h"`, `#include "hue_commands.h"`. `setHueBulbWhite(...)` -> `hueSetWhite()` (still called before `ledOn()`); both `setHueBulbPower(...,false)` -> `hueSetOff()`; the final fade -> `hueFadeTo(bulbR, bulbG, bulbB, HUE_FADE_TOTAL_MS)`; `h`/`t` -> `hueSetColor(255,0,0)`; `o` -> `hueSetOff()`; remove the Task 4/5 temporary commands. `setup()` calls `initHueBridge()` after the hardware inits; `loop()` calls `hueBridgeTick()` every iteration. Update the banner: list `wifi`, `hue pair|lights|add|remove|ip|status|forget|selftest`, `h`, `o`.
- [ ] **Step 2: `platformio.ini`:** remove `h2zero/NimBLE-Arduino@^1.4.0`. `git rm src/ble_handler.h src/ble_handler.cpp`.
- [ ] **Step 3: `tools/README.md`:** add a short "Hue Bridge from the board" section: the setup command sequence (`wifi`, `hue pair`, `hue lights`, `hue add 1`, `hue add 2`) and a note that nothing secret is committed.
- [ ] **Step 4: Build.** Expected `SUCCESS`, and `grep -ri "NimBLE\|ble_handler" src platformio.ini` prints nothing.
- [ ] **Step 5: Commit:** "Switch the capture flow to the Hue Bridge; remove Bluetooth".

### Task 7: End-to-end hardware verification

**Files:** none unless a fix is needed.

- [ ] **Step 1: Flash (heads-up).** Confirm settings survive: `hue status`.
- [ ] **Step 2: Full capture.** Hold the button through a capture: bulb goes white, then the illumination LED comes on, then LED off, then both bulbs fade white -> orange -> red-orange together over about 3 s. Log shows bridge request times per light and the spread across a burst; note the typical white-request time (spec: revisit blocking calls if it is above about 150 ms).
- [ ] **Step 3: Cancel.** Tap and release early: the illumination LED is off at once, the bulb turns off, "Cancelled" prints.
- [ ] **Step 4: Press during a fade.** Press again 1 s into a fade: the bulb goes white and no stale second leg repaints it.
- [ ] **Step 5: Network failures.** `hue ip 192.168.0.250`, press the button: capture completes, LED off, no stall longer than about 3 s, next press within 5 s is not delayed. Restore the IP. Then turn the board's Wi-Fi off (unplug the router or use a wrong password via `wifi`) and repeat: same result.
- [ ] **Step 6: Standalone and one dead bulb.** Power from a wall adapter with no PC: a button capture still drives both bulbs. Then switch one bulb off at its wall switch (so it is unreachable) and capture: the other bulb still changes and the capture is not delayed.
- [ ] **Step 7: Fix and commit** anything found; tune `HUE_FADE_TOTAL_MS` with the user by eye.
