"""Live colour viewer for the AS7341 bring-up firmware (branch as7341-test).

Talks to the firmware's serial commands ('r' lit read, 'd' dark read,
'+'/'-' gain), turns each lit reading into an approximate on-screen colour
and shows it as a swatch next to the 8-band spectrum.

LED safety: live mode repeats single 'r' reads (LED on ~500 ms each, off on
every exit inside the firmware) instead of the firmware's 's' stream, so
closing or crashing this tool can never leave the illumination LED on.
Button-triggered reads on the device are picked up passively too.

The colour is an uncalibrated estimate: dark-subtracted counts are weighted
by the CIE 1931 2-degree colour-matching functions at each band centre,
converted XYZ -> sRGB and scaled to full brightness. It ignores the
AS7341's per-channel responsivity, so treat the hue as approximate until a
white-reference calibration exists.
"""

import argparse
import queue
import re
import sys
import threading
import time
from pathlib import Path

import serial
import serial.tools.list_ports

sys.path.insert(0, str(Path(__file__).parent))
from capture_photo import apply_color_bias, normalize_to_red, to_hex  # noqa: E402

BAUD_RATE = 115200

# Must match HUE_SHIFT_TOWARD_RED in src/color_bias.h, so the "strip
# preview" swatch shows what the NeoPixel pipeline would do with this hue.
FIRMWARE_HUE_SHIFT_TOWARD_RED = 0.6

CHANNEL_NAMES = [
    "F1 415nm", "F2 445nm", "F3 480nm", "F4 515nm", "F5 555nm",
    "F6 590nm", "F7 630nm", "F8 680nm", "Clear", "NIR",
]
BAND_NM = [415, 445, 480, 515, 555, 590, 630, 680]

# CIE 1931 2-degree colour-matching functions (x, y, z), linearly
# interpolated from the 10 nm table at each AS7341 band centre.
CMF = {
    415: (0.0889, 0.0026, 0.4265),
    445: (0.3422, 0.0305, 1.7596),
    480: (0.0956, 0.1390, 0.8130),
    515: (0.0363, 0.6065, 0.1182),
    555: (0.5140, 0.9950, 0.0063),
    590: (1.0263, 0.7570, 0.0011),
    630: (0.6424, 0.2650, 0.00005),
    680: (0.0468, 0.0170, 0.0),
}

# Rough display colour for each band's bar in the chart.
BAND_BAR_COLOURS = ["#7B00D4", "#3D00FF", "#00A8FF", "#1FFF00",
                    "#B3FF00", "#FFDF00", "#FF4F00", "#E00000"]

TABLE_HEADER = re.compile(r"^(Lit|Dark) reading")
TABLE_ROW = re.compile(r"^\s*(F\d \d+nm|Clear|NIR)\s+raw=\s*(\d+)")
SATURATION_MARKER = "<--"
STREAM_PAIR = re.compile(r"(F\d \d+nm|Clear|NIR)=(\d+)(!?)")
SETTINGS_LINE = re.compile(r"AS7341: gain=(\S+) .*full scale ~(\d+)")

LIVE_INTERVAL_MS = 300     # gap between live reads
READ_WATCHDOG_S = 3.0      # resend if a requested read never came back


class Reading:
    """One full AS7341 reading: 10 raw counts in CHANNEL_NAMES order."""

    def __init__(self, kind, raw, saturated):
        self.kind = kind            # "lit", "dark" or "stream"
        self.raw = raw              # list of 10 ints
        self.saturated = saturated  # list of 10 bools

    @property
    def is_lit(self):
        return self.kind in ("lit", "stream")


class LineParser:
    """Feeds firmware output line by line; returns a Reading when one
    completes, a ("settings", gain, full_scale) tuple for a settings line,
    else None."""

    def __init__(self):
        self._kind = None
        self._rows = {}
        self._sat = {}

    def feed(self, line):
        header = TABLE_HEADER.match(line)
        if header:
            self._kind = header.group(1).lower()
            self._rows, self._sat = {}, {}
            return None

        if self._kind is not None:
            row = TABLE_ROW.match(line)
            if row:
                name = row.group(1)
                self._rows[name] = int(row.group(2))
                self._sat[name] = SATURATION_MARKER in line
                if len(self._rows) == len(CHANNEL_NAMES):
                    reading = Reading(
                        self._kind,
                        [self._rows[n] for n in CHANNEL_NAMES],
                        [self._sat[n] for n in CHANNEL_NAMES],
                    )
                    self._kind = None
                    return reading
                return None
            self._kind = None  # table interrupted; drop the partial one

        pairs = STREAM_PAIR.findall(line)
        if len(pairs) == len(CHANNEL_NAMES):
            values = {name: (int(v), flag == "!") for name, v, flag in pairs}
            if set(values) == set(CHANNEL_NAMES):
                return Reading(
                    "stream",
                    [values[n][0] for n in CHANNEL_NAMES],
                    [values[n][1] for n in CHANNEL_NAMES],
                )

        settings = SETTINGS_LINE.search(line)
        if settings:
            return ("settings", settings.group(1), int(settings.group(2)))
        return None


def dark_subtract(lit, dark):
    if dark is None:
        return list(lit)
    return [max(0, a - b) for a, b in zip(lit, dark)]


def spectrum_to_rgb(bands):
    """bands: 8 dark-subtracted counts F1..F8. Returns ((r, g, b) 0-255
    sRGB at full brightness, (x, y) chromaticity), or None if no signal."""
    X = sum(CMF[nm][0] * c for nm, c in zip(BAND_NM, bands))
    Y = sum(CMF[nm][1] * c for nm, c in zip(BAND_NM, bands))
    Z = sum(CMF[nm][2] * c for nm, c in zip(BAND_NM, bands))
    total = X + Y + Z
    if total <= 0:
        return None
    lin = (
        3.2406 * X - 1.5372 * Y - 0.4986 * Z,
        -0.9689 * X + 1.8758 * Y + 0.0415 * Z,
        0.0557 * X - 0.2040 * Y + 1.0570 * Z,
    )
    lin = [max(0.0, c) for c in lin]  # out-of-gamut channels clip to 0
    peak = max(lin)
    if peak <= 0:
        return None
    lin = [c / peak for c in lin]

    def encode(c):
        return 12.92 * c if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055

    rgb = tuple(round(255 * encode(c)) for c in lin)
    return rgb, (X / total, Y / total)


def strip_preview(rgb):
    """What the NeoPixel pipeline (hue shift toward red, then normalize so
    R=255) would make of this colour, before the strip's own gamma."""
    biased = apply_color_bias(*rgb, shift_fraction=FIRMWARE_HUE_SHIFT_TOWARD_RED)
    return tuple(round(c) for c in normalize_to_red(*biased))


def pick_port():
    ports = list(serial.tools.list_ports.comports())
    usb = [p for p in ports if p.vid == 0x303A] or ports
    if not usb:
        print("No serial ports found.")
        sys.exit(1)
    if len(usb) == 1:
        return usb[0].device
    print("Available serial ports:")
    for i, p in enumerate(usb):
        print(f"  [{i}] {p.device} - {p.description}")
    return usb[int(input("Select port index: ").strip())].device


class SerialLink:
    """Background reader; lines land in a queue for the Tk thread."""

    def __init__(self, port):
        self.ser = serial.Serial(port, BAUD_RATE, timeout=0.2)
        self.lines = queue.Queue()
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def _run(self):
        while not self._stop.is_set():
            try:
                raw = self.ser.readline()
            except serial.SerialException as exc:
                self.lines.put(("error", str(exc)))
                return
            if raw:
                self.lines.put(("line", raw.decode("ascii", errors="replace").rstrip()))

    def send(self, cmd):
        self.ser.write((cmd + "\n").encode("ascii"))

    def close(self):
        self._stop.set()
        self._thread.join(timeout=1)
        self.ser.close()


class ViewerApp:
    def __init__(self, root, link):
        import tkinter as tk

        self.tk = tk
        self.root = root
        self.link = link
        self.parser = LineParser()
        self.dark = None
        self.full_scale = 54000  # default ATIME/ASTEP; updated from the settings line
        self.gain = "?"
        self.live = False
        self.pending_since = None  # time a lit read was requested, for the watchdog

        root.title("AS7341 colour")
        root.configure(padx=16, pady=16)

        swatches = tk.Frame(root)
        swatches.grid(row=0, column=0, sticky="nw")
        self.swatch = tk.Canvas(swatches, width=260, height=260, highlightthickness=1,
                                highlightbackground="#999", bg="#202020")
        self.swatch.grid(row=0, column=0, columnspan=2)
        self.hex_label = tk.Label(swatches, text="no reading yet", font=("Segoe UI", 16))
        self.hex_label.grid(row=1, column=0, columnspan=2, sticky="w", pady=(6, 0))
        self.xy_label = tk.Label(swatches, text="", fg="#666")
        self.xy_label.grid(row=2, column=0, columnspan=2, sticky="w")
        self.strip_swatch = tk.Canvas(swatches, width=60, height=36, highlightthickness=1,
                                      highlightbackground="#999", bg="#202020")
        self.strip_swatch.grid(row=3, column=0, sticky="w", pady=(10, 0))
        self.strip_label = tk.Label(swatches, text="strip preview (hue shift 0.6)", fg="#666")
        self.strip_label.grid(row=3, column=1, sticky="w", padx=(8, 0), pady=(10, 0))

        self.chart = tk.Canvas(root, width=420, height=300, highlightthickness=0)
        self.chart.grid(row=0, column=1, padx=(24, 0), sticky="n")

        buttons = tk.Frame(root)
        buttons.grid(row=1, column=0, columnspan=2, sticky="w", pady=(16, 0))
        tk.Button(buttons, text="Read (r)", width=10, command=self.request_read).pack(side="left")
        self.live_button = tk.Button(buttons, text="Live: off", width=10, command=self.toggle_live)
        self.live_button.pack(side="left", padx=6)
        tk.Button(buttons, text="Dark ref (d)", width=11, command=self.request_dark).pack(side="left")
        tk.Button(buttons, text="Gain -", width=7, command=lambda: self.link.send("-")).pack(side="left", padx=(18, 0))
        tk.Button(buttons, text="Gain +", width=7, command=lambda: self.link.send("+")).pack(side="left", padx=6)

        self.status = tk.Label(root, text="Taking a dark reference…", fg="#666", anchor="w")
        self.status.grid(row=2, column=0, columnspan=2, sticky="we", pady=(10, 0))

        root.bind("r", lambda e: self.request_read())
        root.bind("d", lambda e: self.request_dark())
        root.bind("<space>", lambda e: self.toggle_live())
        root.protocol("WM_DELETE_WINDOW", self.close)

        self.draw_chart(None)
        # Opening the port can reset some boards; give it a moment, then ask
        # for the settings (gain, full scale) -- the settings line triggers a
        # dark reference. The direct dark request covers older firmware whose
        # '?' doesn't print settings.
        root.after(1500, lambda: self.link.send("?"))
        root.after(1700, self.request_dark)
        root.after(50, self.poll)

    # --- commands -----------------------------------------------------
    def request_read(self):
        self.pending_since = time.monotonic()
        self.link.send("r")

    def request_dark(self):
        self.link.send("d")

    def toggle_live(self):
        self.live = not self.live
        self.live_button.config(text=f"Live: {'on' if self.live else 'off'}")
        if self.live and self.pending_since is None:
            self.request_read()

    def close(self):
        self.live = False
        self.link.close()
        self.root.destroy()

    # --- serial handling ----------------------------------------------
    def poll(self):
        try:
            while True:
                kind, payload = self.link.lines.get_nowait()
                if kind == "error":
                    self.live = False
                    self.status.config(text=f"Serial error: {payload}")
                    continue
                self.handle_line(payload)
        except queue.Empty:
            pass

        if self.live and self.pending_since is not None \
                and time.monotonic() - self.pending_since > READ_WATCHDOG_S:
            self.request_read()
        self.root.after(30, self.poll)

    def handle_line(self, line):
        if "NOT FOUND" in line or "failed" in line.lower():
            self.status.config(text=line.strip())
        result = self.parser.feed(line)
        if result is None:
            return
        if isinstance(result, tuple):
            _, self.gain, self.full_scale = result
            self.status.config(text=f"Gain {self.gain}. Retaking dark reference…")
            self.request_dark()  # dark counts scale with gain
            return
        if result.kind == "dark":
            self.dark = result.raw
            self.status.config(text=f"Dark reference: Clear={self.dark[8]}. "
                                    "Press Read or Live (space).")
            return
        self.show(result)
        self.pending_since = None
        if self.live:
            self.root.after(LIVE_INTERVAL_MS, self._live_tick)

    def _live_tick(self):
        if self.live and self.pending_since is None:
            self.request_read()

    # --- drawing ------------------------------------------------------
    def show(self, reading):
        signal = dark_subtract(reading.raw, self.dark)
        colour = spectrum_to_rgb(signal[:8])
        clear_pct = 100.0 * reading.raw[8] / self.full_scale if self.full_scale else 0
        sat = [CHANNEL_NAMES[i] for i, s in enumerate(reading.saturated) if s]
        notes = f"Clear {reading.raw[8]} ({clear_pct:.0f}% of full scale)"
        if self.dark is None:
            notes += " · no dark reference yet"
        if sat:
            notes += " · SATURATED: " + ", ".join(sat) + " (lower the gain)"
        self.status.config(text=notes)

        if colour is None:
            self.swatch.config(bg="#202020")
            self.hex_label.config(text="no signal above dark")
            self.xy_label.config(text="")
        else:
            rgb, (x, y) = colour
            self.swatch.config(bg=to_hex(*rgb))
            self.hex_label.config(text=f"{to_hex(*rgb)}   rgb{rgb}")
            self.xy_label.config(text=f"CIE xy {x:.3f}, {y:.3f} · brightness-normalised, uncalibrated")
            self.strip_swatch.config(bg=to_hex(*strip_preview(rgb)))
        self.draw_chart(signal)

    def draw_chart(self, signal):
        c = self.chart
        c.delete("all")
        width, height, base = 420, 300, 270
        if not signal:
            c.create_text(width / 2, height / 2, text="waiting for a reading", fill="#888")
            return
        peak = max(max(signal[:8]), 1)
        slot = width / 8
        for i, (nm, value) in enumerate(zip(BAND_NM, signal[:8])):
            x0 = i * slot + 6
            x1 = (i + 1) * slot - 6
            top = base - (value / peak) * 230
            c.create_rectangle(x0, top, x1, base, fill=BAND_BAR_COLOURS[i], outline="")
            c.create_text((x0 + x1) / 2, top - 10, text=str(value), fill="#444", font=("Segoe UI", 9))
            c.create_text((x0 + x1) / 2, base + 14, text=f"{nm}", fill="#666", font=("Segoe UI", 9))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", help="serial port, e.g. COM8 (default: pick)")
    args = parser.parse_args()

    import tkinter as tk

    link = SerialLink(args.port or pick_port())
    root = tk.Tk()
    ViewerApp(root, link)
    root.mainloop()


if __name__ == "__main__":
    main()
