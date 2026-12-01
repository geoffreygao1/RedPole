import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from as7341_color import (  # noqa: E402
    LineParser,
    dark_subtract,
    spectrum_to_rgb,
    strip_preview,
)

# Real firmware output from the 2026-12-01 bench test at 256x.
LIT_TABLE = """Lit reading (illumination LED on):
  F1 415nm  raw=  203  basic=     0.016
  F2 445nm  raw=  353  basic=     0.028
  F3 480nm  raw=  414  basic=     0.032
  F4 515nm  raw= 1451  basic=     0.113
  F5 555nm  raw= 2281  basic=     0.178
  F6 590nm  raw= 4846  basic=     0.378
  F7 630nm  raw= 5882  basic=     0.459
  F8 680nm  raw= 2628  basic=     0.205
  Clear     raw= 8526  basic=     0.666
  NIR       raw=  612  basic=     0.048""".splitlines()

DARK = [0, 1, 0, 0, 0, 6, 16, 14, 38, 28]


def feed_all(lines):
    parser = LineParser()
    results = [parser.feed(line) for line in lines]
    return [r for r in results if r is not None]


def test_parses_lit_table():
    (reading,) = feed_all(LIT_TABLE)
    assert reading.kind == "lit"
    assert reading.raw == [203, 353, 414, 1451, 2281, 4846, 5882, 2628, 8526, 612]
    assert not any(reading.saturated)


def test_parses_dark_table_and_saturation_marker():
    lines = ["Dark reading (illumination LED off):"] + LIT_TABLE[1:]
    lines[7] = "  F7 630nm  raw=18000  basic=     1.406   <-- at/near full scale (saturated?)"
    (reading,) = feed_all(lines)
    assert reading.kind == "dark"
    assert reading.raw[6] == 18000
    assert reading.saturated[6] and sum(reading.saturated) == 1


def test_interrupted_table_is_dropped():
    lines = LIT_TABLE[:4] + ["Read failed or timed out."] + LIT_TABLE[4:]
    assert feed_all(lines) == []


def test_parses_stream_line():
    line = ("F1 415nm=203 F2 445nm=356 F3 480nm=417 F4 515nm=1470 F5 555nm=2311 "
            "F6 590nm=4835! F7 630nm=5848 F8 680nm=2618 Clear=8522 NIR=612 ")
    (reading,) = feed_all([line])
    assert reading.kind == "stream"
    assert reading.raw[5] == 4835 and reading.saturated[5]


def test_parses_settings_line():
    line = "AS7341: gain=256x ATIME=29 ASTEP=599 -> 50.0 ms/pass, full scale ~18000 counts"
    assert feed_all([line]) == [("settings", "256x", 18000)]


def test_bench_reading_is_orange():
    (reading,) = feed_all(LIT_TABLE)
    rgb, (x, y) = spectrum_to_rgb(dark_subtract(reading.raw, DARK)[:8])
    assert rgb == (255, 150, 21)
    assert round(x, 3) == 0.514 and round(y, 3) == 0.425


def test_no_signal_returns_none():
    assert spectrum_to_rgb([0] * 8) is None


def test_dark_subtract_clamps_at_zero():
    assert dark_subtract([5, 10], [8, 3]) == [0, 7]
    assert dark_subtract([5, 10], None) == [5, 10]


def test_strip_preview_matches_firmware_pipeline():
    # color_bias.cpp's example input (R=179.3 G=70.2 B=25.1). Its comment's
    # #FF3124 result is from the old 0.8 shift; at the firmware's current 0.6
    # the hue goes 0.0488 -> 0.0195 and green lands at 43.1 -> 61 once R is
    # scaled to 255 (worked by hand from the same HSV formulas).
    assert strip_preview((179.3, 70.2, 25.1)) == (255, 61, 36)
