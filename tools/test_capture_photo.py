import base64
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).parent))
from capture_photo import (
    apply_color_bias,
    decode_image_block,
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
