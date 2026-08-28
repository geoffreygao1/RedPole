# Serial-Triggered Camera Test Rig Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** On the XIAO ESP32S3 Sense, let a developer type a single command over serial to trigger a photo capture, and have a host-side Python script decode and display that photo, so lighting/optics for the new finger-color sensor can be iterated on quickly.

**Architecture:** Reuse the existing `esp32-camera`-based capture/base64/serial-framing code in `src/camera_handler.cpp`, swap the trigger in `src/main.cpp` from the capacitive touch sensor to a serial command, retune the camera for a fast auto-exposed capture, and add a `tools/capture_photo.py` host script (run from a project-local venv) that sends the command, decodes the base64 JPEG, saves it, and opens it.

**Tech Stack:** PlatformIO / Arduino framework, `espressif32` platform, `espressif/esp32-camera`, `densaugeo/base64` (firmware); Python 3 + `pyserial` in a venv (host tooling); `pytest` for the one pure-function unit test.

## Global Constraints

- Board/env: PlatformIO env `seeed_xiao_esp32s3` (see `platformio.ini`) — build with `pio run -e seeed_xiao_esp32s3`.
- Serial baud rate: `115200` (firmware `Serial.begin(115200)` and host `BAUD_RATE = 115200` must match).
- Capture command: the single character `c` sent as a line (`Serial.readStringUntil('\n')` on device, `ser.write(b"c\n")` on host).
- Frame framing markers, unchanged from existing code: `===IMAGE_START===` and `===IMAGE_END===`, base64 body in 64-character lines.
- Camera resolution: `FRAMESIZE_VGA` (640×480) — not the original `FRAMESIZE_UXGA`.
- Camera tuning: auto exposure / auto gain / auto white balance (driver defaults). Only `set_vflip(1)` is kept from the old manual tuning block.
- Python tooling must run from a project-local virtual environment at `tools/venv/`, never the system Python.
- `captures/` (saved test photos) and `tools/venv/` must be gitignored — never committed.
- No unit tests for firmware or for the serial I/O loop (hardware-dependent, manual test only per spec). The one pure function that has no hardware dependency (`decode_image_block`) gets a real unit test.

---

### Task 1: Retune the camera for fast, auto-exposed VGA capture

**Files:**
- Modify: `src/camera_handler.cpp:76-120` (the `initCamera()` function)

**Interfaces:**
- Produces: `initCamera()` — unchanged signature (`void initCamera()`), called from `main.cpp`. Behavior changes: VGA frame size, auto exposure/gain/WB instead of the old manual values.

- [ ] **Step 1: Replace the `initCamera()` function body**

Replace the entire function in `src/camera_handler.cpp` (currently lines 76-120) with:

```cpp
void initCamera() {
    camera_config_t config;
    config.ledc_channel = LEDC_CHANNEL_0;
    config.ledc_timer   = LEDC_TIMER_0;
    config.pin_d0 = 15; config.pin_d1 = 17; config.pin_d2 = 18; config.pin_d3 = 16;
    config.pin_d4 = 14; config.pin_d5 = 12; config.pin_d6 = 11; config.pin_d7 = 48;
    config.pin_xclk = 10;
    config.pin_pclk = 13;
    config.pin_vsync = 38;
    config.pin_href  = 47;
    config.pin_sccb_sda = 40;
    config.pin_sccb_scl = 39;
    config.pin_pwdn  = -1;
    config.pin_reset = -1;
    config.xclk_freq_hz = 20000000;
    config.pixel_format = PIXFORMAT_JPEG;
    config.frame_size = FRAMESIZE_VGA;
    config.jpeg_quality = 12;
    config.fb_count = 1;

    if (esp_camera_init(&config) != ESP_OK) {
        Serial.println("Camera init failed!");
        return;
    }

    // Keep only the physical-orientation correction; leave exposure,
    // gain, and white balance on their auto driver defaults.
    sensor_t* s = esp_camera_sensor_get();
    s->set_vflip(s, 1);
}
```

- [ ] **Step 2: Build to verify it compiles**

Run: `pio run -e seeed_xiao_esp32s3`
Expected: `SUCCESS` (no compile errors). This is a hardware-dependent change with no automated test — the build check is the only verification available before flashing.

- [ ] **Step 3: Commit**

```bash
git add src/camera_handler.cpp
git commit -m "Retune camera to VGA + auto exposure for fast test captures"
```

---

### Task 2: Switch the trigger from touch sensor to serial command

**Files:**
- Modify: `src/main.cpp` (entire file)

**Interfaces:**
- Consumes: `initCamera()`, `capturePhotoToRAM()`, `sendPhotoBase64()` from `camera_handler.h` (all `void`, no args — unchanged from Task 1 and existing code).
- Produces: `setup()` / `loop()` — the sketch entry points; no other file depends on their internals.

- [ ] **Step 1: Replace `src/main.cpp`**

```cpp
#include <Arduino.h>
#include "camera_handler.h"

void setup() {
  Serial.begin(115200);
  while (!Serial);
  delay(1000);
  initCamera();
  Serial.println("Ready. Send 'c' to capture.");
}

void loop() {
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();
    cmd.toLowerCase();
    if (cmd == "c") {
      capturePhotoToRAM();
      sendPhotoBase64();
    }
  }
}
```

- [ ] **Step 2: Build to verify it compiles**

Run: `pio run -e seeed_xiao_esp32s3`
Expected: `SUCCESS`. (`touch_handler.cpp`/`.h` remain in `src/` unused by this sketch — PlatformIO compiles every file in `src/` by default, so confirm the build still succeeds with `touch_handler.cpp` present but uncalled.)

- [ ] **Step 3: Commit**

```bash
git add src/main.cpp
git commit -m "Trigger camera capture from a serial command instead of touch sensor"
```

---

### Task 3: Scaffold the Python tooling (venv, dependencies, gitignore)

**Files:**
- Create: `tools/requirements.txt`
- Create: `tools/README.md`
- Modify: `.gitignore`

**Interfaces:**
- Produces: `tools/requirements.txt` listing `pyserial` — Task 4 and Task 5's `capture_photo.py` depend on this being installed in `tools/venv/`.

- [ ] **Step 1: Create `tools/requirements.txt`**

```
pyserial>=3.5
```

- [ ] **Step 2: Create `tools/README.md`**

```markdown
# Camera Test Tools

Host-side script for the serial-triggered camera test rig on the `sensor`
branch. Run everything from a project-local virtual environment — never
the system Python.

## Setup (Windows)

    python -m venv tools/venv
    tools\venv\Scripts\activate
    pip install -r tools/requirements.txt

## Setup (macOS/Linux)

    python3 -m venv tools/venv
    source tools/venv/bin/activate
    pip install -r tools/requirements.txt

## Usage

    python tools/capture_photo.py --port COM5

Omit `--port` to pick from a list of detected serial ports. Press Enter to
capture a photo — it saves to `captures/` and opens automatically. Ctrl+C
to quit.

## Running the unit test

    pip install pytest
    pytest tools/test_capture_photo.py -v
```

- [ ] **Step 3: Add ignores to `.gitignore`**

Append to `.gitignore`:

```
captures/
tools/venv/
```

- [ ] **Step 4: Commit**

```bash
git add tools/requirements.txt tools/README.md .gitignore
git commit -m "Scaffold Python tooling: venv setup, requirements, gitignore"
```

---

### Task 4: `decode_image_block` — the testable core of the host script

**Files:**
- Create: `tools/capture_photo.py`
- Test: `tools/test_capture_photo.py`

**Interfaces:**
- Produces: `decode_image_block(lines: list[str]) -> bytes` — takes the base64 text lines collected between `===IMAGE_START===` and `===IMAGE_END===` and returns the raw JPEG bytes. Task 5's serial loop calls this directly.
- Produces: module-level constants `START_MARKER = "===IMAGE_START==="`, `END_MARKER = "===IMAGE_END==="` — Task 5 imports and uses these same constants.

- [ ] **Step 1: Write the failing test**

Create `tools/test_capture_photo.py`:

```python
import base64
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from capture_photo import decode_image_block


def test_decode_image_block_roundtrip():
    original = b"\xff\xd8\xff\xe0fake jpeg bytes\xff\xd9"
    encoded = base64.b64encode(original).decode("ascii")
    # Simulate the firmware's 64-char-per-line chunking.
    lines = [encoded[i:i + 64] for i in range(0, len(encoded), 64)]

    result = decode_image_block(lines)

    assert result == original
```

- [ ] **Step 2: Run the test to verify it fails**

Run (with `tools/venv` activated and `pip install pytest` done): `pytest tools/test_capture_photo.py -v`
Expected: FAIL — `ModuleNotFoundError: No module named 'capture_photo'` (the file doesn't exist yet).

- [ ] **Step 3: Create `tools/capture_photo.py` with the minimal implementation**

```python
"""Interactive serial camera test tool for the XIAO ESP32S3 Sense.

Sends a capture command over serial, decodes the base64 JPEG the
firmware streams back, saves it under captures/, and opens it with
the OS default image viewer.
"""

import base64

START_MARKER = "===IMAGE_START==="
END_MARKER = "===IMAGE_END==="


def decode_image_block(lines):
    """Decode base64 text lines (as sent between START_MARKER and
    END_MARKER) into raw JPEG bytes."""
    b64_text = "".join(lines)
    return base64.b64decode(b64_text)
```

- [ ] **Step 4: Run the test to verify it passes**

Run: `pytest tools/test_capture_photo.py -v`
Expected: PASS — `1 passed`.

- [ ] **Step 5: Commit**

```bash
git add tools/capture_photo.py tools/test_capture_photo.py
git commit -m "Add decode_image_block with unit test"
```

---

### Task 5: Wire up the serial capture loop

**Files:**
- Modify: `tools/capture_photo.py` (append CLI + serial loop to the file created in Task 4)

**Interfaces:**
- Consumes: `decode_image_block(lines: list[str]) -> bytes`, `START_MARKER`, `END_MARKER` from Task 4 (same file).
- Produces: `main()` — the script's CLI entry point (`if __name__ == "__main__": main()`). Nothing else depends on it; this is the top-level behavior verified manually in Task 6.

- [ ] **Step 1: Append the CLI and serial loop to `tools/capture_photo.py`**

Add these imports to the top of the file (alongside the existing `import base64`):

```python
import argparse
import datetime
import os
import platform
import subprocess
import sys
import time
from pathlib import Path

import serial
import serial.tools.list_ports
```

Add these constants below `END_MARKER`:

```python
BAUD_RATE = 115200
CAPTURE_TIMEOUT_SEC = 10
CAPTURES_DIR = Path(__file__).parent.parent / "captures"
```

Append the rest of the script after `decode_image_block`:

```python
def pick_port():
    ports = list(serial.tools.list_ports.comports())
    if not ports:
        print("No serial ports found.")
        sys.exit(1)
    if len(ports) == 1:
        return ports[0].device
    print("Available serial ports:")
    for i, p in enumerate(ports):
        print(f"  [{i}] {p.device} - {p.description}")
    choice = input("Select port index: ").strip()
    return ports[int(choice)].device


def capture_one(ser):
    ser.reset_input_buffer()
    ser.write(b"c\n")

    deadline = time.monotonic() + CAPTURE_TIMEOUT_SEC
    lines = []
    collecting = False

    while time.monotonic() < deadline:
        raw = ser.readline()
        if not raw:
            continue
        line = raw.decode("ascii", errors="ignore").strip()

        if line == START_MARKER:
            collecting = True
            lines = []
            continue
        if line == END_MARKER:
            return decode_image_block(lines)
        if collecting and line:
            lines.append(line)

    raise TimeoutError("Timed out waiting for image from device")


def save_image(data):
    CAPTURES_DIR.mkdir(exist_ok=True)
    timestamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    path = CAPTURES_DIR / f"capture_{timestamp}.jpg"
    path.write_bytes(data)
    return path


def open_image(path):
    system = platform.system()
    if system == "Windows":
        os.startfile(path)
    elif system == "Darwin":
        subprocess.run(["open", str(path)], check=False)
    else:
        subprocess.run(["xdg-open", str(path)], check=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="Serial port, e.g. COM5")
    args = parser.parse_args()

    port = args.port or pick_port()
    print(f"Connecting to {port} at {BAUD_RATE} baud...")

    with serial.Serial(port, BAUD_RATE, timeout=1) as ser:
        time.sleep(2)  # let the board finish resetting after the port opens
        print("Connected. Press Enter to capture, Ctrl+C to quit.")
        while True:
            try:
                input()
            except KeyboardInterrupt:
                print("\nExiting.")
                break

            try:
                image_data = capture_one(ser)
            except TimeoutError as exc:
                print(f"Error: {exc}")
                continue
            except ValueError as exc:
                print(f"Error decoding image: {exc}")
                continue

            path = save_image(image_data)
            print(f"Saved {path}")
            open_image(path)


if __name__ == "__main__":
    main()
```

- [ ] **Step 2: Re-run the Task 4 unit test to confirm nothing broke**

Run: `pytest tools/test_capture_photo.py -v`
Expected: PASS — `1 passed` (the appended code doesn't change `decode_image_block`).

- [ ] **Step 3: Install the runtime dependency and sanity-check the script loads**

Run (with `tools/venv` activated): `pip install -r tools/requirements.txt`
Run: `python tools/capture_photo.py --help`
Expected: argparse help text listing `--port`, no import errors.

- [ ] **Step 4: Commit**

```bash
git add tools/capture_photo.py
git commit -m "Add serial capture loop: send command, decode, save, open image"
```

---

### Task 6: End-to-end hardware verification

**Files:** none (manual verification only — no code changes)

**Interfaces:** none — this task consumes the finished firmware (Tasks 1-2) and script (Tasks 3-5) as black boxes.

- [ ] **Step 1: Flash the firmware**

Run: `pio run -e seeed_xiao_esp32s3 -t upload`
Expected: `SUCCESS`, board resets and starts running the new sketch.

- [ ] **Step 2: Open a serial monitor and confirm the ready message**

Run: `pio device monitor -e seeed_xiao_esp32s3`
Expected: prints `Ready. Send 'c' to capture.` within ~1-2 seconds of reset. Close the monitor afterward (only one process can hold the serial port at a time).

- [ ] **Step 3: Run the host script and capture a photo**

With `tools/venv` activated: `python tools/capture_photo.py --port <YOUR_COM_PORT>`
Press Enter once.
Expected: console prints `Connected. Press Enter to capture, Ctrl+C to quit.`, then after pressing Enter prints `Saved captures/capture_<timestamp>.jpg`, and the image opens automatically in the default viewer. Confirm the image is a recognizable, reasonably-exposed photo (not black/white-clipped/corrupt).

- [ ] **Step 4: Repeat capture 2-3 more times**

Press Enter a few more times without restarting the script.
Expected: each press produces a new `captures/capture_<timestamp>.jpg`, the loop doesn't hang or error, and Ctrl+C exits cleanly afterward.

- [ ] **Step 5: Commit any follow-up fixes found during hardware testing**

If Steps 1-4 surfaced a bug (e.g. timeout too short, wrong COM port handling), fix it in the relevant file from Tasks 1-5, re-run the affected step above, then:

```bash
git add -A
git commit -m "Fix issue found during end-to-end hardware verification"
```

If no issues were found, no commit is needed for this task.
