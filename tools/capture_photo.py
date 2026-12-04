"""Interactive serial camera test tool for the XIAO ESP32S3 Sense.

Sends a capture command over serial and decodes the base64 JPEG the
firmware streams back. The default 'view' mode shows it in a window
(with aiming guides and a focus score, for adjusting the lens and
direction); the other modes save it under captures/ and open it with
the OS default image viewer.
"""

import argparse
import base64
import colorsys
import datetime
import io
import os
import platform
import queue
import re
import subprocess
import sys
import threading
import time
from pathlib import Path

import serial
import serial.tools.list_ports
from PIL import Image, ImageDraw, ImageFilter, ImageStat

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

# --mode view. Every frame is a full 'c' capture: the firmware turns the
# illumination LED on, captures, streams the JPEG and turns it off, so in
# live view the LED is on for most of each frame and off only in the gap.
LIVE_GAP_MS = 300     # pause between live frames (LED off)
LIVE_MAX_S = 60       # live view stops on its own after this long
GUIDE_COLOR = (0, 255, 255)
DISPLAY_SIZE = (720, 540)  # picture area; the 800x600 frame is scaled down to fit

# The viewer's capture commands, both followed by the on-device color
# analysis and neither touching the strip. 'w' sends back the very RGB565
# frame the color is averaged from, so the picture is exactly what's
# measured. 'v' sends the camera's JPEG instead -- a separate frame through
# a different pipeline, which can look noticeably different (brighter,
# clipped) from what's measured.
PICTURE_SOURCES = {
    "Measured frame": b"w",
    "Camera JPEG": b"v",
}

# Camera settings the firmware accepts as "set <name> <value>" and reports
# as "Camera settings: name=value ...". Sliders, in panel order:
# name -> (label, low, high, step). Exposure/gain/brightness ranges match
# the esp32-camera driver (sensor.h); roi is the analysis circle's radius as
# a fraction of the frame's shorter side, roi_x / roi_y its center offset as
# a fraction of the width / height (+ = right / down).
CAMERA_SLIDERS = {
    "exposure": ("Exposure", 0, 1200, 1),
    "gain": ("Gain", 0, 30, 1),
    "brightness": ("Brightness", -2, 2, 1),
    "roi": ("Circle size", 0.02, 0.5, 0.005),
    "roi_x": ("Circle X", -0.5, 0.5, 0.005),
    "roi_y": ("Circle Y", -0.5, 0.5, 0.005),
}
FLOAT_SETTINGS = {"roi", "roi_x", "roi_y"}
WB_MODES = ["Auto", "Sunny", "Cloudy", "Office", "Home"]  # index = wb value
SETTING_SEND_DELAY_MS = 250  # wait for the slider to stop before sending
SETTING_PAIR = re.compile(r"(\w+)=(-?\d+(?:\.\d+)?)")

# The strip's color pipeline in the firmware (color_bias.h). This file's
# HUE_SHIFT_TOWARD_RED (below, 0.8) is older and only used by --mode analyze.
FIRMWARE_HUE_SHIFT_TOWARD_RED = 0.6

ANALYSIS_DETAIL_PATTERN = re.compile(
    r"R=([\d.]+) \(min=(\d+) max=(\d+)\) "
    r"G=([\d.]+) \(min=(\d+) max=(\d+)\) "
    r"B=([\d.]+) \(min=(\d+) max=(\d+)\)"
    r"(?: \(n=(\d+) px\))?"
)


def parse_camera_settings(line):
    """'Camera settings: exposure=300 ... roi=0.375 ...' -> dict, with ints
    for the integer settings and floats for the circle."""
    if "Camera settings:" not in line:
        return None
    settings = {}
    for name, value in SETTING_PAIR.findall(line.split("Camera settings:", 1)[1]):
        settings[name] = float(value) if name in FLOAT_SETTINGS else int(float(value))
    return settings or None


def parse_analysis_detail(line):
    """The firmware's 'Center RGB:' line -> {'mean': (r, g, b), 'min': (..),
    'max': (..), 'n': pixels or None}, or None if it doesn't match."""
    match = ANALYSIS_DETAIL_PATTERN.search(line)
    if not match:
        return None
    v = match.groups()
    return {
        "mean": (float(v[0]), float(v[3]), float(v[6])),
        "min": (int(v[1]), int(v[4]), int(v[7])),
        "max": (int(v[2]), int(v[5]), int(v[8])),
        "n": int(v[9]) if v[9] is not None else None,
    }


def strip_color(rgb):
    """What the firmware sends to the strip for this reading (before the
    strip's gamma, which a screen's own gamma roughly stands in for)."""
    biased = apply_color_bias(*rgb, shift_fraction=FIRMWARE_HUE_SHIFT_TOWARD_RED)
    return tuple(round(c) for c in normalize_to_red(*biased))


class LineReader:
    """Drop-in for ser.readline() that drains the port in bulk.

    pyserial's readline() reads one byte per call, which on Windows is slow
    enough that a large picture backs up on the board. The board's USB
    serial (HWCDC) gives up on a write after 100 ms without progress and
    drops the data, so slow reading corrupted pictures ("incorrect
    padding") and delayed the lines after them. Returns b"" on timeout,
    keeping any partial line for the next call."""

    def __init__(self, ser):
        self.ser = ser
        self.buf = bytearray()

    def readline(self):
        while True:
            end = self.buf.find(b"\n")
            if end >= 0:
                line = bytes(self.buf[:end + 1])
                del self.buf[:end + 1]
                return line
            chunk = self.ser.read(max(1, self.ser.in_waiting))
            if not chunk:
                return b""
            self.buf += chunk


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
    reader = LineReader(ser)
    ser.write(command + b"\n")

    deadline = time.monotonic() + CAPTURE_TIMEOUT_SEC
    lines = []
    collecting = False
    image_data = None

    while time.monotonic() < deadline:
        raw = reader.readline()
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
    reader = LineReader(ser)

    while True:
        raw = reader.readline()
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


def focus_score(image):
    """Sharpness as the variance of the grayscale Laplacian: higher means
    sharper. Only meaningful against other frames of the same scene, so
    turn the lens and watch for the peak."""
    gray = image.convert("L")
    laplacian = gray.filter(
        ImageFilter.Kernel((3, 3), [0, 1, 0, 1, -4, 1, 0, 1, 0], scale=1, offset=128)
    )
    # PIL leaves the 1-px border unfiltered (the raw gray values), which
    # would read as fake edges, so score only the interior.
    interior = laplacian.crop((1, 1, gray.width - 1, gray.height - 1))
    return ImageStat.Stat(interior).var[0]


def roi_geometry(width, height, radius_fraction, x_offset=0.0, y_offset=0.0):
    """(cx, cy, radius) in pixels -- the same math as the firmware's
    analyzeCenterColor(), so the drawn circle is the averaged region."""
    cx = int(width / 2 + x_offset * width)
    cy = int(height / 2 + y_offset * height)
    return cx, cy, int(min(width, height) * radius_fraction)


def draw_guides(image, radius_fraction=ANALYSIS_ROI_RADIUS_FRACTION, x_offset=0.0, y_offset=0.0):
    """A copy of the image with the on-device analysis circle and a
    crosshair at its center drawn on it, for aiming the camera."""
    out = image.convert("RGB").copy()
    draw = ImageDraw.Draw(out)
    cx, cy, radius = roi_geometry(out.width, out.height, radius_fraction, x_offset, y_offset)
    draw.ellipse((cx - radius, cy - radius, cx + radius, cy + radius),
                 outline=GUIDE_COLOR, width=2)
    arm = max(radius // 6, 4)
    draw.line((cx - arm, cy, cx + arm, cy), fill=GUIDE_COLOR, width=1)
    draw.line((cx, cy - arm, cx, cy + arm), fill=GUIDE_COLOR, width=1)
    return out


def channel_summary(image):
    """One line of per-channel max values, flagging any that clip."""
    extrema = ImageStat.Stat(image.convert("RGB")).extrema
    parts = []
    for name, (_, hi) in zip("RGB", extrema):
        flag = " (clipping)" if hi >= 255 - CLIP_WARN_MARGIN else ""
        parts.append(f"{name} max {hi}{flag}")
    return "   ".join(parts)


class FrameParser:
    """Turns the firmware's serial lines into viewer events, whoever started
    the capture (the 'c' sent from here, or the physical button):
    ('image', jpeg_bytes), ('analysis', line), ('cancelled', line),
    ('bad_image', error) and ('device', line) for anything else."""

    def __init__(self):
        self.collecting = False
        self.lines = []

    def feed(self, text):
        if text == START_MARKER:
            self.collecting = True
            self.lines = []
            return None
        if self.collecting:
            if text == END_MARKER:
                self.collecting = False
                try:
                    return ("image", decode_image_block(self.lines))
                except ValueError as exc:
                    return ("bad_image", str(exc))
            if text:
                self.lines.append(text)
            return None
        if not text:
            return None
        if ANALYSIS_LINE_PREFIX in text:  # `in`: see listen_for_events
            return ("analysis", text)
        if "Cancelled" in text:
            return ("cancelled", text)
        settings = parse_camera_settings(text)
        if settings:
            return ("settings", settings)
        return ("device", text)


def read_frames(ser, events):
    """Reader thread: every line from the board goes through one parser,
    so button-triggered pictures show up the same as requested ones."""
    parser = FrameParser()
    reader = LineReader(ser)
    while True:
        try:
            raw = reader.readline()
        except (serial.SerialException, OSError, TypeError, AttributeError) as exc:
            # TypeError/AttributeError: pyserial on Windows when the port is
            # closed under a blocked read (window closed / unplugged).
            events.put(("serial_error", str(exc)))
            return
        if not raw:
            continue
        event = parser.feed(raw.decode("ascii", errors="ignore").strip())
        if event:
            events.put(event)


BG = "#111"
FG = "#eee"
CLIP_LEVEL = 255 - CLIP_WARN_MARGIN


class CameraViewer:
    """Tk window that shows every picture the board sends -- ones asked for
    with Capture/Live ('v': picture plus the on-device color analysis) and
    ones from the physical button -- with the extracted color, and sliders
    for the camera settings and the analysis circle. A reader thread parses
    the serial stream and hands events over via a queue."""

    def __init__(self, root, ser, port):
        import tkinter as tk

        self.tk = tk
        self.root = root
        self.ser = ser
        self.results = queue.Queue()
        self.busy = False            # a 'v' we sent hasn't finished (picture + color) yet
        self.request_got_image = False
        self.capture_sent_at = 0.0
        self.live_next_pending = False
        self.live = False
        self.live_started = 0.0
        self.show_guides = True
        self.last_data = None
        self.last_image = None
        self.last_source = None
        self.request_source = None
        self.best_focus = None
        self.frames = 0
        self.syncing = False
        self.device_settings = {}
        self.pending_sends = {}
        self.setting_vars = {}

        root.title(f"Camera view · {port}")
        root.configure(bg=BG)
        left = tk.Frame(root, bg=BG)
        left.grid(row=0, column=0, sticky="n", padx=8, pady=8)
        right = tk.Frame(root, bg=BG)
        right.grid(row=0, column=1, sticky="n", padx=(0, 8), pady=8)

        # Label width/height are in text units without an image, so start
        # with a blank image to give the picture area its pixel size.
        from PIL import ImageTk
        self.photo = ImageTk.PhotoImage(Image.new("RGB", DISPLAY_SIZE, (17, 17, 17)))
        self.canvas = tk.Label(left, bg=BG, image=self.photo)
        self.canvas.pack()

        self.focus_text = tk.StringVar(value="Focus: -")
        self.channel_text = tk.StringVar(value="")
        self.status = tk.StringVar(value="Connecting...")
        for var, size in ((self.focus_text, 13), (self.channel_text, 10), (self.status, 10)):
            tk.Label(left, textvariable=var, bg=BG, fg=FG, font=("Segoe UI", size),
                     wraplength=DISPLAY_SIZE[0], justify="left").pack(anchor="w", pady=(2, 0))

        buttons = tk.Frame(left, bg=BG)
        buttons.pack(fill="x", pady=(8, 0))
        self.source_var = tk.StringVar(value=next(iter(PICTURE_SOURCES)))
        self.live_button = tk.Button(buttons, text="Live (l)", width=11, command=self.toggle_live)
        for widget in (
            tk.Button(buttons, text="Capture (space)", width=14, command=self.capture),
            self.live_button,
            tk.OptionMenu(buttons, self.source_var, *PICTURE_SOURCES),
            tk.Button(buttons, text="Guides (g)", width=11, command=self.toggle_guides),
            tk.Button(buttons, text="Save picture (s)", width=14, command=self.save),
            tk.Button(buttons, text="Reset best (r)", width=13, command=self.reset_best),
        ):
            widget.pack(side="left", padx=(0, 6))

        self._build_color_panel(tk, right)
        self._build_settings_panel(tk, right)

        root.bind("<space>", lambda e: self.capture())
        root.bind("l", lambda e: self.toggle_live())
        root.bind("g", lambda e: self.toggle_guides())
        root.bind("s", lambda e: self.save())
        root.bind("r", lambda e: self.reset_best())
        root.protocol("WM_DELETE_WINDOW", self.close)

        self.status.set("Ready. Press the device button, or Space for one picture, "
                        f"L for live (LED flashes each frame, stops after {LIVE_MAX_S} s).")
        if ser is not None:
            threading.Thread(target=read_frames, args=(ser, self.results), daemon=True).start()
            self._send_line("camera")  # ask for the current settings to fill the sliders
        root.after(50, self.poll)

    # ---- layout ---------------------------------------------------------

    def _build_color_panel(self, tk, parent):
        panel = tk.LabelFrame(parent, text=" Extracted color (on-device, inside the circle) ",
                              bg=BG, fg="#aaa", padx=8, pady=6)
        panel.pack(fill="x")
        self.swatches = {}
        for col, (key, title) in enumerate((("raw", "Measured average"),
                                            ("strip", "Bulb color (approx.)"))):
            tk.Label(panel, text=title, bg=BG, fg=FG).grid(row=0, column=col, sticky="w", padx=(0, 12))
            box = tk.Frame(panel, width=170, height=90, bg="#222",
                           highlightthickness=1, highlightbackground="#555")
            box.grid(row=1, column=col, sticky="w", padx=(0, 12), pady=2)
            text = tk.StringVar(value="-")
            tk.Label(panel, textvariable=text, bg=BG, fg=FG, font=("Consolas", 10)).grid(
                row=2, column=col, sticky="w")
            self.swatches[key] = (box, text)
        self.circle_text = tk.StringVar(value="No color reading yet.")
        tk.Label(panel, textvariable=self.circle_text, bg=BG, fg=FG, font=("Consolas", 9),
                 justify="left").grid(row=3, column=0, columnspan=2, sticky="w", pady=(6, 0))

    def _build_settings_panel(self, tk, parent):
        """Sliders for the camera settings and the analysis circle. Each
        change is sent to the board and used from the next capture; the
        board echoes the new values, which is what 'On device' shows."""
        panel = tk.LabelFrame(parent, text=" Camera settings ", bg=BG, fg="#aaa", padx=8, pady=6)
        panel.pack(fill="x", pady=(8, 0))
        row = 0
        for name, (label, lo, hi, step) in CAMERA_SLIDERS.items():
            var = tk.DoubleVar(value=0.0) if name in FLOAT_SETTINGS else tk.IntVar(value=0)
            self.setting_vars[name] = var
            tk.Label(panel, text=label, bg=BG, fg=FG, width=11, anchor="w").grid(
                row=row, column=0, sticky="sw")
            tk.Scale(panel, from_=lo, to=hi, resolution=step, orient="horizontal", variable=var,
                     length=300, bg=BG, fg=FG, highlightthickness=0, troughcolor="#333",
                     command=lambda _v, n=name: self._setting_changed(n),
                     ).grid(row=row, column=1, sticky="we")
            row += 1
        self.wb_var = tk.StringVar(value=WB_MODES[2])
        tk.Label(panel, text="White bal.", bg=BG, fg=FG, width=11, anchor="w").grid(
            row=row, column=0, sticky="w")
        tk.OptionMenu(panel, self.wb_var, *WB_MODES,
                      command=lambda _v: self._setting_changed("wb")).grid(row=row, column=1, sticky="w")
        row += 1
        self.device_settings_text = tk.StringVar(value="On device: (waiting for the board)")
        tk.Label(panel, textvariable=self.device_settings_text, bg=BG, fg="#8fd",
                 font=("Consolas", 9), justify="left", wraplength=420).grid(
            row=row, column=0, columnspan=2, sticky="w", pady=(6, 0))
        row += 1
        tk.Label(panel, text="Sliders apply from the next capture and last until reboot.\n"
                             "Save to device keeps them after a reboot (button captures too).",
                 bg=BG, fg="#999", justify="left").grid(row=row, column=0, columnspan=2,
                                                       sticky="w", pady=(4, 0))
        row += 1
        actions = tk.Frame(panel, bg=BG)
        actions.grid(row=row, column=0, columnspan=2, sticky="w", pady=(6, 0))
        tk.Button(actions, text="Save to device", width=16,
                  command=self.save_settings_to_device).pack(side="left", padx=(0, 6))
        tk.Button(actions, text="Reset to defaults", width=16,
                  command=self.reset_device_settings).pack(side="left")

    # ---- settings ---------------------------------------------------------

    def _setting_value(self, name):
        if name == "wb":
            return WB_MODES.index(self.wb_var.get())
        value = self.setting_vars[name].get()
        return round(value, 3) if name in FLOAT_SETTINGS else int(value)

    def _setting_changed(self, name):
        if self.syncing:
            return
        if name in ("roi", "roi_x", "roi_y"):
            self._render()  # move the drawn circle right away
        # Debounce: dragging a slider fires many changes; send only the last.
        if name in self.pending_sends:
            self.root.after_cancel(self.pending_sends[name])
        self.pending_sends[name] = self.root.after(
            SETTING_SEND_DELAY_MS, lambda: self._send_setting(name))

    def _send_setting(self, name):
        self.pending_sends.pop(name, None)
        value = self._setting_value(name)
        # Tk can fire a slider's command later, after the syncing flag is
        # cleared, when the sliders are updated from the board's echo; this
        # check keeps that from bouncing the same value back to the board.
        if self.device_settings.get(name) == value:
            return
        text = f"{value:.3f}" if name in FLOAT_SETTINGS else str(value)
        self._send_line(f"set {name} {text}")

    def _flush_pending_settings(self):
        for name, after_id in list(self.pending_sends.items()):
            self.root.after_cancel(after_id)
            self._send_setting(name)

    def _send_line(self, text):
        try:
            self.ser.write(text.encode("ascii") + b"\n")
        except (serial.SerialException, OSError, AttributeError) as exc:
            self.status.set(f"Couldn't send '{text}': {exc}")
            return False
        return True

    def _apply_device_settings(self, settings):
        self.device_settings = dict(settings)
        self.syncing = True
        try:
            for name, var in self.setting_vars.items():
                if name in settings:
                    var.set(settings[name])
            if 0 <= settings.get("wb", -1) < len(WB_MODES):
                self.wb_var.set(WB_MODES[settings["wb"]])
        finally:
            self.syncing = False
        self.device_settings_text.set(
            "On device: " + "  ".join(f"{k}={v}" for k, v in settings.items()))
        self._render()

    def save_settings_to_device(self):
        self._flush_pending_settings()  # a slider still inside its debounce delay
        if self._send_line("save"):
            self.status.set("Saving settings to the device...")

    def reset_device_settings(self):
        from tkinter import messagebox

        if messagebox.askyesno("Reset camera settings",
                               "Forget the saved settings and go back to the firmware "
                               "defaults (camera_handler.h)?", parent=self.root):
            if self._send_line("defaults"):
                self.status.set("Resetting the device to its default settings...")

    def _roi(self):
        """The circle to draw: the sliders' values (which the board uses
        from the next capture once sent), or the firmware default before
        the board has reported its settings."""
        if not self.device_settings:
            return ANALYSIS_ROI_RADIUS_FRACTION, 0.0, 0.0
        return tuple(self._setting_value(name) for name in ("roi", "roi_x", "roi_y"))

    # ---- capturing ---------------------------------------------------------

    def capture(self):
        if self.busy:
            return
        self._flush_pending_settings()  # so this capture uses what the sliders show
        self.request_source = self.source_var.get()
        if not self._send_line(PICTURE_SOURCES[self.request_source].decode()):
            self.stop_live()
            return
        self.busy = True
        self.request_got_image = False
        self.capture_sent_at = time.monotonic()
        self.status.set("Capturing (illumination LED on)...")

    def poll(self):
        while True:
            try:
                event = self.results.get_nowait()
            except queue.Empty:
                break
            self._handle(*event)
        if self.busy and time.monotonic() - self.capture_sent_at > CAPTURE_TIMEOUT_SEC:
            self.busy = False
            self.stop_live()
            self.status.set(f"No picture/color within {CAPTURE_TIMEOUT_SEC} s -- capture timed out.")
        self.root.after(50, self.poll)

    def _handle(self, kind, payload):
        if kind == "image":
            requested = self.busy and not self.request_got_image
            if requested:
                self.request_got_image = True  # still busy until the color arrives
            try:
                image = Image.open(io.BytesIO(payload))
                image.load()
            except OSError as exc:
                self.status.set(f"Received a picture that didn't decode: {exc}")
            else:
                self._show(payload, image, self.request_source if requested else "Button")
        elif kind == "bad_image":
            if self.busy:
                self.request_got_image = True
            self.status.set(f"Received a picture that didn't decode: {payload}")
        elif kind == "analysis":
            self._show_color(payload)
            if self.busy:
                self.busy = False
                self.status.set(self.status.get().replace(" -- waiting for the color ...", "")
                                + f"   ({time.monotonic() - self.capture_sent_at:.1f} s)")
                self._schedule_live_frame()
        elif kind == "cancelled":
            self.circle_text.set(f"Button capture: {payload}")
        elif kind == "settings":
            self._apply_device_settings(payload)
        elif kind == "serial_error":
            self.busy = False
            self.stop_live()
            self.status.set(f"Serial connection lost: {payload}. Close and rerun the viewer.")
        else:  # device chatter: boot banner, camera driver logs, save/reset replies
            print(f"[device] {payload}")
            lowered = payload.lower()
            if "saved" in lowered or "cleared" in lowered or "failed" in lowered:
                self.status.set(payload)

    def _show_color(self, line):
        detail = parse_analysis_detail(line)
        if not detail:
            self.circle_text.set(line)
            return
        if not detail["n"]:
            self.circle_text.set("No color reading -- the analysis frame failed.")
            return
        raw = tuple(round(c) for c in detail["mean"])
        strip = strip_color(detail["mean"])
        for key, rgb in (("raw", raw), ("strip", strip)):
            box, text = self.swatches[key]
            box.configure(bg=to_hex(*rgb))
            text.set(f"{to_hex(*rgb)}  ({rgb[0]}, {rgb[1]}, {rgb[2]})")
        parts = []
        for name, mean, lo, hi in zip("RGB", detail["mean"], detail["min"], detail["max"]):
            flag = " CLIP" if hi >= CLIP_LEVEL else ""
            parts.append(f"{name} {mean:5.1f} [{lo}-{hi}]{flag}")
        source = f"frame {self.frames} ({self.last_source})" if self.last_source else "last capture"
        self.circle_text.set(f"Inside the circle, {detail['n']} px, {source}:\n"
                             + "   ".join(parts)
                             + f"\nBulb = hue shift {FIRMWARE_HUE_SHIFT_TOWARD_RED} toward red; "
                               "the bulb can't show every color")

    def _schedule_live_frame(self):
        if not self.live or self.live_next_pending:
            return
        if time.monotonic() - self.live_started > LIVE_MAX_S:
            self.stop_live(f"Live stopped after {LIVE_MAX_S} s. LED off.")
            return
        self.live_next_pending = True
        self.root.after(LIVE_GAP_MS, self._next_live_frame)

    def _next_live_frame(self):
        self.live_next_pending = False
        if self.live:
            self.capture()

    def _show(self, data, image, source):
        self.last_data, self.last_image, self.last_source = data, image, source
        self.frames += 1
        score = focus_score(image)
        if self.best_focus is None or score > self.best_focus:
            self.best_focus = score
        self.focus_text.set(f"Focus: {score:.2f}    best this session: {self.best_focus:.2f}"
                            "    (higher = sharper)")
        self.channel_text.set("Whole picture: " + channel_summary(image))
        waiting = " -- waiting for the color ..." if source != "Button" else ""
        self.status.set(f"Frame {self.frames} ({source}): {image.width}x{image.height}, "
                        f"{len(data)} bytes{waiting}" + ("   [LIVE]" if self.live else ""))
        self._render()

    def _render(self):
        from PIL import ImageTk

        if self.last_image is None:
            return
        if self.show_guides:
            shown = draw_guides(self.last_image, *self._roi())
        else:
            shown = self.last_image.convert("RGB")
        shown.thumbnail(DISPLAY_SIZE)
        self.photo = ImageTk.PhotoImage(shown)
        self.canvas.configure(image=self.photo)

    # ---- buttons ---------------------------------------------------------

    def toggle_live(self):
        if self.live:
            self.stop_live("Live stopped. LED off.")
            return
        self.live = True
        self.live_started = time.monotonic()
        self.live_button.configure(text="Stop live (l)", relief="sunken")
        self.capture()

    def stop_live(self, message=None):
        self.live = False
        self.live_button.configure(text="Live (l)", relief="raised")
        if message:
            self.status.set(message)

    def toggle_guides(self):
        self.show_guides = not self.show_guides
        self._render()

    def reset_best(self):
        self.best_focus = None
        self.focus_text.set("Focus: -    best reset")

    def save(self):
        if self.last_data is None:
            self.status.set("Nothing to save yet.")
            return
        path = save_image(self.last_data)
        self.status.set(f"Saved {path}")

    def close(self):
        # A capture in flight finishes on the device, which turns the LED
        # off itself at the end of the capture.
        self.live = False
        self.root.destroy()


def run_viewer(ser, port):
    import tkinter as tk

    root = tk.Tk()
    CameraViewer(root, ser, port)
    root.mainloop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="Serial port, e.g. COM5")
    parser.add_argument(
        "--mode",
        choices=["view", *sorted(MODE_COMMANDS), "listen"],
        default="view",
        help="'view' (default): a window showing each picture, with aiming "
             "guides, a focus score and a live mode, for adjusting the "
             "camera. 'capture': send 'c' on Enter, debug image only. "
             "'analyze': send 'a', debug image plus the on-device "
             "center-color analysis. 'listen': send nothing -- passively "
             "report captures as they arrive, e.g. from the physical "
             "button, which nothing here triggers.",
    )
    args = parser.parse_args()

    port = args.port or pick_port()
    print(f"Connecting to {port} at {BAUD_RATE} baud...")

    with serial.Serial(port, BAUD_RATE, timeout=1) as ser:
        if hasattr(ser, "set_buffer_size"):  # Windows: a bigger driver buffer
            # rides out short pauses on this side (see LineReader) so the
            # board doesn't stall and drop picture data.
            ser.set_buffer_size(rx_size=1 << 20, tx_size=4096)
        time.sleep(2)  # let the board finish resetting after the port opens

        if args.mode == "view":
            run_viewer(ser, port)
            return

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
