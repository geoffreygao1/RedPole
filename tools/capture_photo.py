"""Interactive serial camera test tool for the XIAO ESP32S3 Sense.

Sends a capture command over serial, decodes the base64 JPEG the
firmware streams back, saves it under captures/, and opens it with
the OS default image viewer.
"""

import argparse
import base64
import datetime
import os
import platform
import subprocess
import sys
import time
from pathlib import Path

import serial
import serial.tools.list_ports
from PIL import Image, ImageDraw, ImageEnhance, ImageStat

START_MARKER = "===IMAGE_START==="
END_MARKER = "===IMAGE_END==="
ANALYSIS_LINE_PREFIX = "Center RGB:"

# The sensor's gain is intentionally kept low (see camera_handler.cpp) to
# avoid clipping the raw RGB565 values the actual measurement reads -- that
# makes the debug JPEG look quite dim. This brightens the *displayed* copy
# only; report_channel_stats() always reads the original, unmodified file,
# so this has no effect on the reported values or the real on-device gain.
VIEW_BRIGHTNESS_FACTOR = 1.8

# Must match ANALYSIS_ROI_RADIUS_FRACTION in src/camera_handler.h -- this is
# only used to draw a visual reference over the debug image, so a mismatch
# won't break analysis, just make the overlay circle the wrong size.
ANALYSIS_ROI_RADIUS_FRACTION = 0.375

# Serial command byte for each --mode.
MODE_COMMANDS = {
    "capture": b"c",
    "analyze": b"a",
}

BAUD_RATE = 115200
CAPTURE_TIMEOUT_SEC = 10
CAPTURES_DIR = Path(__file__).parent.parent / "captures"

# Warn if a channel is this close to the sensor's 0-255 range limits --
# clipping there means real signal (brightness/color changes) is being lost.
CLIP_WARN_MARGIN = 5


def decode_image_block(lines):
    """Decode base64 text lines (as sent between START_MARKER and
    END_MARKER) into raw JPEG bytes."""
    b64_text = "".join(lines)
    return base64.b64decode(b64_text)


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


def capture_one(ser, command=b"c"):
    """Send a one-byte command and read back the framed debug image. For the
    analyze command ('a'), the firmware also prints an on-device color
    analysis line after the image -- keep reading for it and return it
    alongside the image. Returns (image_bytes, analysis_line_or_None)."""
    ser.reset_input_buffer()
    ser.write(command + b"\n")

    deadline = time.monotonic() + CAPTURE_TIMEOUT_SEC
    lines = []
    collecting = False
    image_data = None

    while time.monotonic() < deadline:
        raw = ser.readline()
        if not raw:
            continue
        deadline = time.monotonic() + CAPTURE_TIMEOUT_SEC
        line = raw.decode("ascii", errors="ignore").strip()

        if line == START_MARKER:
            collecting = True
            lines = []
            continue
        if line == END_MARKER and collecting:
            collecting = False
            image_data = decode_image_block(lines)
            if command != b"a":
                return image_data, None
            continue
        if collecting and line:
            lines.append(line)
            continue
        if image_data is not None and line.startswith(ANALYSIS_LINE_PREFIX):
            return image_data, line

    if image_data is not None:
        return image_data, None  # got the image but the analysis line never arrived
    raise TimeoutError("Timed out waiting for image from device")


def save_image(data):
    CAPTURES_DIR.mkdir(exist_ok=True)
    timestamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    path = CAPTURES_DIR / f"capture_{timestamp}.jpg"
    path.write_bytes(data)
    return path


def report_channel_stats(path):
    """Print per-channel (R/G/B) min/mean/max for a captured image, and warn
    if any channel is clipping (saturated near 0 or 255) -- a clipped
    channel can't show the brightness/color signal this rig is meant to
    measure, regardless of what's actually happening physically."""
    image = Image.open(path).convert("RGB")
    stat = ImageStat.Stat(image)

    warnings = []
    for name, (lo, hi), mean in zip("RGB", stat.extrema, stat.mean):
        print(f"  {name}: min={lo:3d}  mean={mean:6.1f}  max={hi:3d}")
        if hi >= 255 - CLIP_WARN_MARGIN:
            warnings.append(f"{name} channel near max (clipping risk)")
        if lo <= CLIP_WARN_MARGIN:
            warnings.append(f"{name} channel near 0 (crushed blacks)")

    for warning in warnings:
        print(f"  WARNING: {warning}")


def save_brightened_copy(path, factor=VIEW_BRIGHTNESS_FACTOR):
    """Save a display-only brightened copy of the image for easier viewing.
    Does not touch the original file or affect report_channel_stats."""
    image = Image.open(path).convert("RGB")
    image = ImageEnhance.Brightness(image).enhance(factor)
    bright_path = path.with_stem(path.stem + "_bright")
    image.save(bright_path)
    return bright_path


def save_roi_overlay(path, radius_fraction=ANALYSIS_ROI_RADIUS_FRACTION,
                      brightness_factor=VIEW_BRIGHTNESS_FACTOR):
    """Save a brightened, ROI-annotated copy of the image for viewing: the
    on-device analysis' circular sampling region drawn on top, so it's
    obvious which pixels the 'Center RGB' average was actually computed
    from. Brightening is display-only (see VIEW_BRIGHTNESS_FACTOR)."""
    image = Image.open(path).convert("RGB")
    image = ImageEnhance.Brightness(image).enhance(brightness_factor)
    draw = ImageDraw.Draw(image)

    cx, cy = image.width // 2, image.height // 2
    radius = int(min(image.width, image.height) * radius_fraction)

    draw.ellipse(
        (cx - radius, cy - radius, cx + radius, cy + radius),
        outline=(0, 255, 255),
        width=3,
    )

    overlay_path = path.with_stem(path.stem + "_roi")
    image.save(overlay_path)
    return overlay_path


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
    parser.add_argument(
        "--mode",
        choices=sorted(MODE_COMMANDS),
        default="capture",
        help="'capture' (default): debug image only. "
             "'analyze': debug image plus the on-device center-color analysis.",
    )
    args = parser.parse_args()
    command = MODE_COMMANDS[args.mode]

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
                image_data, analysis_line = capture_one(ser, command)
            except TimeoutError as exc:
                print(f"Error: {exc}")
                continue
            except ValueError as exc:
                print(f"Error decoding image: {exc}")
                continue

            path = save_image(image_data)
            print(f"Saved {path}")
            report_channel_stats(path)

            if args.mode != "analyze":
                bright_path = save_brightened_copy(path)
                print(f"  Brightened view: {bright_path}")
                open_image(bright_path)
                continue

            if analysis_line:
                print(f"  On-device analysis: {analysis_line}")
            else:
                print("  WARNING: no on-device analysis result received")
            overlay_path = save_roi_overlay(path)
            print(f"  ROI overlay: {overlay_path}")
            open_image(overlay_path)


if __name__ == "__main__":
    main()
