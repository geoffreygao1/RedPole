# Serial-Triggered Camera Test Rig — Design Spec

Date: 2026-08-28
Branch: `sensor`

## Purpose

RedPole is prototyping a novel finger-color sensor: light and camera sit on the
*same* side of the finger, with light diffusing through tissue back to the lens
(rather than the usual opposite-side transmission setup). Before building the
real sensor logic, we need a minimal test rig on the XIAO ESP32S3 Sense that
lets the developer trigger a photo on demand over serial and immediately view
it on the host computer, so lighting/exposure/optics can be iterated on
quickly.

Base hardware reference: XIAO ESP32S3 Sense camera, per
https://wiki.seeedstudio.com/ja/xiao_esp32s3_camera_usage/

## Context / Existing Code

The repo (`main` branch) already has working camera code for this exact board:

- `src/camera_handler.cpp` / `.h` — `initCamera()` configures the OV2640 pins
  for the XIAO ESP32S3 Sense and initializes `esp32-camera`.
  `capturePhotoToRAM()` grabs a JPEG frame into a heap buffer.
  `sendPhotoBase64()` base64-encodes it and streams it over `Serial`, framed
  with `===IMAGE_START===` / `===IMAGE_END===` markers, in 64-byte chunks.
- `src/main.cpp` currently triggers capture from a capacitive `TouchHandler`
  (touch → LED + output pin → capture + send).
- `src/touch_handler.cpp` / `.h` — capacitive touch sensor wrapper, used by
  the current `main.cpp`.
- `platformio.ini` env `seeed_xiao_esp32s3`, `espressif32` platform, `arduino`
  framework, deps `espressif/esp32-camera@^2.0.4` and
  `densaugeo/base64@^1.4.0`.

This design reuses the existing capture/base64/serial-framing code as-is and
changes only the trigger and camera tuning.

## Scope

New branch `sensor` off `main`. Changes are scoped to firmware trigger logic
and camera tuning, plus a new host-side Python viewer script. Not in scope:
touch-sensor removal (kept in the repo, just unused by this build), LED/light
control, any real color-measurement logic — this is purely a "take a picture
on command and look at it" test tool.

## 1. Firmware changes

### `src/main.cpp`

- Remove the `TouchHandler` include/instance and its `loop()` logic for this
  branch.
- `setup()`: unchanged serial init + `initCamera()`, plus prints
  `"Ready. Send 'c' to capture."`.
- `loop()`: read a line from `Serial` (`Serial.readStringUntil('\n')`) when
  `Serial.available()`. If the trimmed line is `c` (case-insensitive), call
  `capturePhotoToRAM()` then `sendPhotoBase64()`.

### `src/camera_handler.cpp`

- `config.frame_size` changes from `FRAMESIZE_UXGA` to `FRAMESIZE_VGA`
  (640×480) — keeps a single capture+transfer round trip to a couple of
  seconds over 115200 baud instead of tens of seconds.
- `config.jpeg_quality` stays at `12` (reasonable default; can be tuned later
  once real images are visible).
- Remove the manual sensor overrides (`set_exposure_ctrl(0)`, `set_aec2(0)`,
  `set_ae_level(-2)`, `set_aec_value(50)`, `set_gain_ctrl(0)`,
  `set_agc_gain(5)`, `set_brightness(-2)`, `set_saturation(2)`,
  `set_whitebal(0)`, `set_awb_gain(0)`). Leave auto exposure / auto gain /
  auto white balance at their driver defaults so the first captures are
  normally exposed. `set_vflip(1)` stays, since that reflects the physical
  camera orientation, not a tuning choice.
- `capturePhotoToRAM()` / `sendPhotoBase64()` / the `===IMAGE_START===`
  framing are unchanged.

## 2. Host-side viewer script

New `tools/capture_photo.py`, run from a **project-local virtual
environment** (not the system Python):

- `tools/requirements.txt` — pins `pyserial`.
- Setup (documented in a short `tools/README.md`):
  ```bash
  python -m venv tools/venv
  tools/venv/Scripts/activate   # Windows
  pip install -r tools/requirements.txt
  ```
- `capture_photo.py` behavior:
  1. Take the serial port as a CLI arg (`--port COM5`), or list available
     ports and prompt if omitted.
  2. Open the port at 115200 baud.
  3. Loop: wait for Enter keypress → send `c\n` → read lines until
     `===IMAGE_START===` → buffer lines until `===IMAGE_END===` → concatenate
     and base64-decode → write
     `captures/capture_YYYYMMDD_HHMMSS.jpg` (folder created if missing) →
     open the file with the OS default viewer (`os.startfile` on Windows).
  4. Ctrl+C exits cleanly and closes the port.
- `captures/` (output images) and `tools/venv/` are added to `.gitignore`.

## Error handling

- Firmware: if `esp_camera_fb_get()` fails, `capturePhotoToRAM()` already
  logs `"Failed to capture photo"` and returns — no image is sent, so the
  host script's read loop will just wait; add a host-side timeout (e.g. 10s)
  that prints an error and lets you retry instead of hanging forever.
- Host script: if the base64 block fails to decode, catch the exception,
  print an error, and continue the loop rather than crashing.

## Testing

Manual hardware test only (no unit tests for this throwaway test rig):
1. Flash `sensor` branch to the XIAO ESP32S3 Sense.
2. Run `capture_photo.py`, confirm serial connects.
3. Press Enter, confirm a JPEG appears in `captures/` and opens automatically.
4. Repeat a few times to confirm the loop is stable and images look
   reasonably exposed.
