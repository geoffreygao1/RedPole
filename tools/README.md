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
