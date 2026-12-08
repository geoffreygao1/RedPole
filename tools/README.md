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

Omit `--port` to pick from a list of detected serial ports. The default
`view` mode opens a window that shows every picture the board sends,
including ones from the physical button (with the on-device color
reading when the capture completes). Space takes a picture, L toggles live view
(one capture after another, auto-stops after 60 s; the illumination LED
flashes on for each frame), G toggles the aiming guides (center crosshair
and the analysis circle), S saves the current frame to `captures/`, R
resets the best focus score. Turn the lens until the focus score peaks.

Capture/Live send `w` by default ("Measured frame": the very RGB565 frame
the color is averaged from, sent back as a JPEG, plus its analysis), or
`v` ("Camera JPEG": the camera's own JPEG, a separate frame through a
different pipeline that can look brighter/clipped compared with what's
measured). Neither touches the Hue bulb. The color boxes show the
measured average inside the analysis circle and the color sent to the bulb
(hue shift 0.6 toward red; approximate, since the bulb can't show every
color), with per-channel min/max and a CLIP flag.

The camera settings sliders (exposure, gain, brightness, white balance, and
the analysis circle's size and X/Y position) send `set <name> <value>` to
the board, used from the next capture. "Save to device" stores them in
flash so they survive a reboot (and apply to standalone button captures);
"Reset to defaults" clears that and goes back to the `CAMERA_*` defines in
`src/camera_handler.h`. These need the firmware with the `set`/`save`/`v`
commands.

`--mode capture` is the older flow: press Enter to capture a photo — it
saves to `captures/` and opens automatically. Ctrl+C to quit.

## Running the unit test

    pip install pytest
    pytest tools/test_capture_photo.py -v

## Hue Bridge test tool

`tools/hue_bridge.py` sends color/brightness commands to a Philips Hue Bridge
from this computer (local v2 API, standard library only), so you can try the
bridge and the bulb before any firmware is involved. Pair once (press the
bridge's round link button when it asks), then:

    python tools/hue_bridge.py pair
    python tools/hue_bridge.py lights
    python tools/hue_bridge.py use 1
    python tools/hue_bridge.py set --hex FF3124 --brightness 30
    python tools/hue_bridge.py set --rgb 255 150 20 --transition 1000
    python tools/hue_bridge.py off

The bridge address (default 192.168.0.100), application key, chosen light and
the bridge's certificate fingerprint are saved in `tools/.hue_bridge.json`,
which is gitignored: the key controls your lights, so never commit it. Tests:
`pytest tools/test_hue_bridge.py -v`.

## Hue Bridge from the board

The board talks to the Hue Bridge itself over Wi-Fi (HTTPS, Hue v2 local API);
no PC or Raspberry Pi is needed while it runs. On a capture it turns the
illumination LED on, then blends every saved light to white
(`HUE_WHITE_FADE_MS`), measures, then fades them white -> orange -> the
measured color (`HUE_FADE_TOTAL_MS`, 3 s; both in `src/hue_bridge.h`). The LED
stays on while the button is held, up to a hard 5 s limit (`LED_MAX_ON_MS`). A
release before the measurement turns the lights off. If the bridge can't be
reached, Hue calls pause for 5 s after a failure; the first press after the
bridge goes down can use up the LED's 5 s before the frame is taken, in which
case that capture is cancelled.

One-time setup over serial (115200 baud, e.g. the PlatformIO monitor):

    wifi <ssid> <password>      saves the network and joins it (2.4 GHz only)
    hue ip <bridge address>     or skip: 'hue pair' finds the bridge by mDNS
    hue pair                    press the round link button on the bridge when asked
    hue lights                  lists the bridge's lights, numbered
    hue add 1                   saves a light (repeat per light, up to 8)
    hue add 2

Also: `wifi` (join with the saved network and show status), `wifi clear`,
`hue remove <n>`, `hue status`, `hue forget` (drops the bridge key and the
light list), `hue selftest` (runs the on-device logic tests). `h` turns the
saved lights red and `o` turns them off, as a quick check.

Everything is saved in the board's flash. Nothing secret is committed: `hue
status` shows the password and bridge key only as "(set)". To skip typing the
Wi-Fi login, copy `src/hue_secrets.example.h` to `src/hue_secrets.h` (git-ignored)
and fill it in; those values are used only for fields not already saved.
