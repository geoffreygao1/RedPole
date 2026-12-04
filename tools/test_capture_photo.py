import base64
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).parent))
from PIL import Image, ImageFilter

from capture_photo import (
    END_MARKER,
    GUIDE_COLOR,
    START_MARKER,
    FrameParser,
    LineReader,
    apply_color_bias,
    channel_summary,
    decode_image_block,
    draw_guides,
    focus_score,
    parse_analysis_detail,
    parse_camera_settings,
    roi_geometry,
    strip_color,
    normalize_to_red,
    parse_analysis_line,
    to_hex,
)


def test_decode_image_block_roundtrip():
    original = b"\xff\xd8\xff\xe0" + b"fake jpeg bytes " * 4 + b"\xff\xd9"
    encoded = base64.b64encode(original).decode("ascii")
    # Simulate the firmware's 64-char-per-line chunking.
    lines = [encoded[i:i + 64] for i in range(0, len(encoded), 64)]

    assert len(lines) > 1  # sanity check this test actually exercises multi-line joining
    result = decode_image_block(lines)

    assert result == original


def test_parse_analysis_line_extracts_means():
    line = ("Center RGB: R=183.8 (min=165 max=214) G=85.2 (min=69 max=121) "
            "B=26.2 (min=16 max=41) (n=159033 px)")

    result = parse_analysis_line(line)

    assert result == (183.8, 85.2, 26.2)


def test_parse_analysis_line_rejects_unrecognized_text():
    assert parse_analysis_line("Failed to capture analysis frame") is None


def test_normalize_to_red_scales_g_and_b_by_same_factor():
    # scale = 255/183.8 ~= 1.3875
    r, g, b = normalize_to_red(183.8, 85.2, 26.2)

    assert r == 255.0
    assert g == pytest.approx(118.2, abs=0.1)
    assert b == pytest.approx(36.3, abs=0.1)


def test_normalize_to_red_clamps_at_255():
    # A channel already brighter than r must not be scaled past 255.
    r, g, b = normalize_to_red(100.0, 200.0, 50.0)

    assert r == 255.0
    assert g == 255.0  # clamped, not 255/100 * 200 = 510
    assert b == pytest.approx(127.5, abs=0.1)


def test_normalize_to_red_handles_zero_red():
    assert normalize_to_red(0.0, 50.0, 20.0) == (0.0, 0.0, 0.0)


def test_to_hex_formats_and_rounds():
    assert to_hex(255.0, 118.2, 36.3) == "#FF7624"


def test_apply_color_bias_zero_shift_is_a_no_op():
    r, g, b = apply_color_bias(190.0, 158.0, 32.0, shift_fraction=0.0)

    assert r == pytest.approx(190.0, abs=0.5)
    assert g == pytest.approx(158.0, abs=0.5)
    assert b == pytest.approx(32.0, abs=0.5)


def test_apply_color_bias_full_shift_reaches_hue_zero_at_same_value():
    # shift_fraction=1 moves hue exactly to 0 (pure red hue). HSV only
    # forces G=B=0 there if saturation is already 1.0; this color isn't
    # fully saturated, so G and B both collapse to the original minimum
    # channel (B=32) instead -- that's correct HSV behavior, not a bug.
    r, g, b = apply_color_bias(190.0, 158.0, 32.0, shift_fraction=1.0)

    assert r == pytest.approx(190.0, abs=0.5)  # V (max channel) preserved
    assert g == pytest.approx(32.0, abs=0.5)
    assert b == pytest.approx(32.0, abs=0.5)
    assert g == pytest.approx(b, abs=0.01)  # at hue=0, G and B must be equal


def test_apply_color_bias_partial_shift_moves_g_down_without_darkening():
    # This is the case that broke the old channel-scaling approach: R and G
    # both large (orange) should become more red -- meaning G drops in
    # absolute terms -- without R (the brightness ceiling) getting dimmer.
    r, g, b = apply_color_bias(190.0, 158.0, 32.0, shift_fraction=0.5)

    assert r == pytest.approx(190.0, abs=0.5)  # value preserved, not darkened
    assert g < 158.0  # green genuinely comes down, not just relatively


def _checkerboard(size=80, cell=8):
    image = Image.new("RGB", (size, size))
    for x in range(size):
        for y in range(size):
            if (x // cell + y // cell) % 2:
                image.putpixel((x, y), (200, 80, 40))
    return image


def test_focus_score_is_higher_for_the_sharper_image():
    sharp = _checkerboard()
    blurred = sharp.filter(ImageFilter.GaussianBlur(3))
    assert focus_score(sharp) > focus_score(blurred) * 5
    assert focus_score(Image.new("RGB", (40, 40), (90, 30, 10))) == 0


def test_draw_guides_marks_the_center_without_touching_the_original():
    original = Image.new("RGB", (200, 100), (10, 10, 10))
    guided = draw_guides(original)
    assert guided.getpixel((100, 50)) == GUIDE_COLOR
    assert original.getpixel((100, 50)) == (10, 10, 10)


def test_channel_summary_flags_only_clipping_channels():
    image = Image.new("RGB", (4, 4), (255, 101, 37))
    assert channel_summary(image) == "R max 255 (clipping)   G max 101   B max 37"


def test_frame_parser_reports_a_button_capture_in_order():
    jpeg = b"\xff\xd8" + b"pixels" * 20 + b"\xff\xd9"
    encoded = base64.b64encode(jpeg).decode("ascii")
    lines = (["Ready. Send 'c' to capture", START_MARKER]
             + [encoded[i:i + 64] for i in range(0, len(encoded), 64)]
             + [END_MARKER,
                "Center RGB: R=183.8 (min=165 max=214) G=85.2 (min=69 max=121) "
                "B=40.1 (min=30 max=55) (n=1000 px)"])
    parser = FrameParser()
    events = [e for e in (parser.feed(line) for line in lines) if e]
    assert [kind for kind, _ in events] == ["device", "image", "analysis"]
    assert events[1][1] == jpeg


def test_frame_parser_reports_cancelled_and_bad_images():
    parser = FrameParser()
    assert parser.feed("Cancelled (released before capture)") == (
        "cancelled", "Cancelled (released before capture)")
    parser.feed(START_MARKER)
    parser.feed("not base64!")
    kind, _ = parser.feed(END_MARKER)
    assert kind == "bad_image"


def test_frame_parser_reports_camera_settings():
    parser = FrameParser()
    assert parser.feed("Camera settings: exposure=450 gain=3 wb=2 brightness=-1") == (
        "settings", {"exposure": 450, "gain": 3, "wb": 2, "brightness": -1})


def test_parse_camera_settings_reads_the_circle_as_floats():
    line = ("Camera settings: exposure=450 gain=3 wb=2 brightness=0 "
            "roi=0.250 roi_x=-0.100 roi_y=0.050")
    assert parse_camera_settings(line) == {
        "exposure": 450, "gain": 3, "wb": 2, "brightness": 0,
        "roi": 0.25, "roi_x": -0.1, "roi_y": 0.05}
    assert parse_camera_settings("Ready.") is None


def test_parse_analysis_detail_keeps_min_max_and_pixel_count():
    line = ("Center RGB: R=183.8 (min=165 max=255) G=85.2 (min=69 max=121) "
            "B=40.1 (min=30 max=55) (n=70685 px)")
    assert parse_analysis_detail(line) == {
        "mean": (183.8, 85.2, 40.1), "min": (165, 69, 30),
        "max": (255, 121, 55), "n": 70685}


def test_strip_color_matches_the_firmware_pipeline():
    # Same example as test_as7341_color: color_bias.cpp's input at the
    # firmware's 0.6 hue shift.
    assert strip_color((179.3, 70.2, 25.1)) == (255, 61, 36)


def test_roi_geometry_matches_the_firmware_math():
    assert roi_geometry(800, 600, 0.375) == (400, 300, 225)
    assert roi_geometry(800, 600, 0.25, x_offset=-0.1, y_offset=0.05) == (320, 330, 150)


class _ChunkedSerial:
    """Hands out the given chunks one read() at a time, then times out."""

    def __init__(self, chunks):
        self.chunks = list(chunks)
        self.reads = 0

    @property
    def in_waiting(self):
        return len(self.chunks[0]) if self.chunks else 0

    def read(self, size):
        self.reads += 1
        return self.chunks.pop(0) if self.chunks else b""


def test_line_reader_splits_bulk_reads_and_keeps_partial_lines():
    nl = b"\n"
    ser = _ChunkedSerial([b"===IMAGE_START===" + nl + b"AAAA",
                          b"BBBB" + nl + b"CC",
                          b"CC" + nl + b"===IMAGE_END===" + nl + b"Center"])
    reader = LineReader(ser)
    lines = [reader.readline() for _ in range(4)]
    assert lines == [b"===IMAGE_START===" + nl, b"AAAABBBB" + nl,
                     b"CCCC" + nl, b"===IMAGE_END===" + nl]
    assert reader.readline() == b""  # timeout: the partial line is kept...
    ser.chunks.append(b" RGB: R=1" + nl)
    assert reader.readline() == b"Center RGB: R=1" + nl  # ...and completed later
    assert ser.reads <= 6  # bulk reads, not one per byte
