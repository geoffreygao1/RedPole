"""Interactive serial camera test tool for the XIAO ESP32S3 Sense.

Sends a capture command over serial, decodes the base64 JPEG the
firmware streams back, saves it under captures/, and opens it with
the OS default image viewer.
"""

import argparse
import base64
import colorsys
import datetime
import os
import platform
import re
import subprocess
import sys
import time
from pathlib import Path

import serial
import serial.tools.list_ports
from PIL import Image, ImageDraw, ImageStat

START_MARKER = "===IMAGE_START==="
END_MARKER = "===IMAGE_END==="
ANALYSIS_LINE_PREFIX = "Center RGB:"
ANALYSIS_LINE_PATTERN = re.compile(
    r"R=([\d.]+) \(min=\d+ max=\d+\) "
    r"G=([\d.]+) \(min=\d+ max=\d+\) "
    r"B=([\d.]+) \(min=\d+ max=\d+\)"
)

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


def parse_analysis_line(line):
    """Extract (r, g, b) mean values from a firmware 'Center RGB: ...' line.
    Returns None if the line doesn't match the expected format."""
    match = ANALYSIS_LINE_PATTERN.search(line)
    if not match:
        return None
    return tuple(float(x) for x in match.groups())


def normalize_to_red(r, g, b):
    """Rescale (r, g, b) so r becomes 255, preserving the G:R and B:R
    ratios -- this is chromaticity normalization: dividing out overall
    brightness (affected by finger pressure, LED drift, exposure/gain)
    to leave just the relative color, which is what actually reflects
    tissue absorption. Discards absolute intensity information entirely --
    the raw (r, g, b) this is computed from is still reported separately."""
    if r <= 0:
        return 0.0, 0.0, 0.0
    scale = 255.0 / r
    return 255.0, min(255.0, g * scale), min(255.0, b * scale)


def to_hex(r, g, b):
    return f"#{round(r):02X}{round(g):02X}{round(b):02X}"


# How far to rotate the hue toward pure red (0.0 = no change, 1.0 = fully
# red at the same saturation/value). A straight per-channel scale turned out
# to be the wrong tool: boosting R doesn't help when G is already large in
# *absolute* terms (orange/yellow is what "R and G both substantial" looks
# like, regardless of their ratio), and suppressing G/B without boosting R
# just reads as darker, not more red. A proper HSV hue rotation shifts hue
# while holding saturation and value (brightness) fixed -- purely a
# host-side display preference, never touches the actual sensor reading.
# Tune this to taste; edit and rerun, no reflash needed.
HUE_SHIFT_TOWARD_RED = 0.8


def apply_color_bias(r, g, b, shift_fraction=HUE_SHIFT_TOWARD_RED):
    """Rotate (r, g, b)'s hue partway toward pure red (hue=0), preserving
    saturation and value. shift_fraction=0 leaves it unchanged; 1 makes it
    fully red at the same brightness/saturation the original had."""
    h, s, v = colorsys.rgb_to_hsv(r / 255.0, g / 255.0, b / 255.0)

    # Red is hue 0.0 (== 1.0, hue wraps). Move partway toward whichever of
    # 0.0/1.0 is closer, so a slightly-past-red hue (e.g. magenta side)
    # doesn't get rotated the long way around through yellow/green first.
    if h <= 0.5:
        new_h = h * (1.0 - shift_fraction)
    else:
        new_h = h + (1.0 - h) * shift_fraction
        if new_h >= 1.0:
            new_h -= 1.0

    r2, g2, b2 = colorsys.hsv_to_rgb(new_h, s, v)
    return r2 * 255.0, g2 * 255.0, b2 * 255.0


def print_color_summary(rgb):
    """Print raw/normalized/color-biased hex for one (r, g, b) analysis
    result, plus the color-biased value also normalized (R->255) -- shared
    by both --mode analyze and --mode listen so they can't drift apart."""
    print(f"    raw hex: {to_hex(*rgb)}")
    print(f"    normalized (R->255): {to_hex(*normalize_to_red(*rgb))}")
    biased = apply_color_bias(*rgb)
    print(f"    color-biased (display only): {to_hex(*biased)}")
    print(f"    color-biased + normalized: {to_hex(*normalize_to_red(*biased))}")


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


def save_roi_overlay(path, rgb=None, radius_fraction=ANALYSIS_ROI_RADIUS_FRACTION):
    """Save an image dominated by the color-biased + normalized swatch (the
    color is the thing to look at), with the actual photo -- the on-device
    analysis' circular sampling region drawn on it, exactly as captured, no
    brightness alteration -- shown as a small bordered inset in the corner
    for reference. If rgb (the parsed analysis result) isn't available,
    there's no color to show, so this falls back to just the annotated
    photo at full size."""
    photo = Image.open(path).convert("RGB")
    draw = ImageDraw.Draw(photo)

    cx, cy = photo.width // 2, photo.height // 2
    radius = int(min(photo.width, photo.height) * radius_fraction)

    draw.ellipse(
        (cx - radius, cy - radius, cx + radius, cy + radius),
        outline=(0, 255, 255),
        width=3,
    )

    overlay_path = path.with_stem(path.stem + "_roi")

    if not rgb:
        photo.save(overlay_path)
        return overlay_path

    swatch_color = tuple(round(c) for c in normalize_to_red(*apply_color_bias(*rgb)))
    canvas = Image.new("RGB", photo.size, swatch_color)

    inset_size = (photo.width // 4, photo.height // 4)
    inset = photo.resize(inset_size)
    margin = 12
    canvas.paste(inset, (margin, margin))
    ImageDraw.Draw(canvas).rectangle(
        (margin - 2, margin - 2, margin + inset_size[0] + 1, margin + inset_size[1] + 1),
        outline=(255, 255, 255),
        width=3,
    )

    canvas.save(overlay_path)
    return overlay_path


def listen_for_events(ser):
    """Passively watch the serial stream and report each capture event as it
    arrives, without sending anything -- this is what actually lets you see
    button-triggered captures, since (unlike 'c'/'a') the button initiates
    a capture on its own, with nothing here to send a command in response
    to. Also picks up 'c'/'a' sent from another connection. Runs until
    interrupted (Ctrl+C)."""
    print("Listening for capture events (press the button, or send 'c'/'a' "
          "from another connection). Ctrl+C to stop.")
    lines = []
    collecting = False
    pending_path = None

    while True:
        raw = ser.readline()
        if not raw:
            continue
        text = raw.decode("ascii", errors="ignore").strip()
        if not text:
            continue

        if text == START_MARKER:
            collecting = True
            lines = []
            continue
        if text == END_MARKER and collecting:
            collecting = False
            try:
                image_data = decode_image_block(lines)
            except ValueError as exc:
                print(f"Error decoding image: {exc}")
                pending_path = None
                continue
            pending_path = save_image(image_data)
            print(f"Saved {pending_path}")
            report_channel_stats(pending_path)
            continue
        if collecting and text:
            lines.append(text)
            continue

        if ANALYSIS_LINE_PREFIX in text:
            # `in`, not startswith: a serial glitch can merge this line onto
            # the tail of a preceding debug/log line with no clean newline
            # between them (observed on hardware), so the marker isn't
            # always at position 0. parse_analysis_line() already searches
            # for the pattern anywhere in the string, so this check should
            # accept anything it would accept.
            print(f"  On-device analysis: {text}")
            rgb = parse_analysis_line(text)
            if rgb:
                print_color_summary(rgb)
            if pending_path:
                overlay_path = save_roi_overlay(pending_path, rgb=rgb)
                print(f"  ROI overlay: {overlay_path}")
                open_image(overlay_path)
            pending_path = None
            continue

        if "Cancelled" in text:
            if pending_path:
                open_image(pending_path)  # got the debug image, but no analysis ran
            pending_path = None
            continue

        print(f"  [device] {text}")  # boot messages, deinit warnings, etc.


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
        choices=[*sorted(MODE_COMMANDS), "listen"],
        default="capture",
        help="'capture' (default): send 'c', debug image only. "
             "'analyze': send 'a', debug image plus the on-device "
             "center-color analysis. 'listen': send nothing -- passively "
             "report captures as they arrive, e.g. from the physical "
             "button, which nothing here triggers.",
    )
    args = parser.parse_args()

    port = args.port or pick_port()
    print(f"Connecting to {port} at {BAUD_RATE} baud...")

    with serial.Serial(port, BAUD_RATE, timeout=1) as ser:
        time.sleep(2)  # let the board finish resetting after the port opens

        if args.mode == "listen":
            try:
                listen_for_events(ser)
            except KeyboardInterrupt:
                print("\nExiting.")
            return

        command = MODE_COMMANDS[args.mode]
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
                open_image(path)
                continue

            rgb = None
            if analysis_line:
                print(f"  On-device analysis: {analysis_line}")
                rgb = parse_analysis_line(analysis_line)
                if rgb:
                    print_color_summary(rgb)
            else:
                print("  WARNING: no on-device analysis result received")
            overlay_path = save_roi_overlay(path, rgb=rgb)
            print(f"  ROI overlay: {overlay_path}")
            open_image(overlay_path)


if __name__ == "__main__":
    main()
