import pytest

import hue_bridge as hb


def test_rgb_to_xy_matches_the_firmware_values():
    # Values the firmware logged on hardware for the same conversion.
    x, y = hb.rgb_to_xy(255, 255, 255)
    assert x == pytest.approx(0.3127, abs=0.0005)
    assert y == pytest.approx(0.3290, abs=0.0005)
    x, y = hb.rgb_to_xy(255, 0, 0)
    assert x == pytest.approx(0.7350, abs=0.0005)
    assert y == pytest.approx(0.2650, abs=0.0005)


def test_rgb_to_xy_black_does_not_divide_by_zero():
    assert hb.rgb_to_xy(0, 0, 0) == (0.0, 0.0)


def test_parse_hex_with_and_without_hash():
    assert hb.parse_hex("#FF3124") == (255, 49, 36)
    assert hb.parse_hex("ff3124") == (255, 49, 36)
    with pytest.raises(ValueError):
        hb.parse_hex("FF31")


def test_color_and_brightness_body_turns_the_light_on():
    body = hb.build_state_body(rgb=(255, 0, 0), brightness=30)
    assert body["on"] == {"on": True}
    assert body["dimming"] == {"brightness": 30.0}
    assert body["color"]["xy"] == {"x": 0.735, "y": 0.265}
    assert "dynamics" not in body


def test_off_body_is_only_the_on_flag():
    assert hb.build_state_body(on=False) == {"on": {"on": False}}


def test_explicit_off_wins_over_the_implied_on():
    assert hb.build_state_body(brightness=10, on=False)["on"] == {"on": False}


def test_transition_is_sent_as_dynamics_duration_ms():
    assert hb.build_state_body(rgb=(1, 2, 3), transition_ms=1000)["dynamics"] == {"duration": 1000}


def test_bad_inputs_are_rejected():
    with pytest.raises(ValueError):
        hb.build_state_body()
    with pytest.raises(ValueError):
        hb.build_state_body(rgb=(1, 2, 3), xy=(0.3, 0.3))
    with pytest.raises(ValueError):
        hb.build_state_body(brightness=101)
    with pytest.raises(ValueError):
        hb.build_state_body(rgb=(256, 0, 0))


def test_pair_response_shapes():
    assert hb.parse_pair_response([{"success": {"username": "abc"}}]) == ("ok", "abc")
    button = [{"error": {"type": 101, "address": "", "description": "link button not pressed"}}]
    assert hb.parse_pair_response(button) == ("link_button", None)
    other = [{"error": {"type": 7, "description": "invalid value"}}]
    assert hb.parse_pair_response(other) == ("error", "invalid value")
    assert hb.parse_pair_response({"oops": 1})[0] == "error"


def test_normalize_path_undoes_git_bash_mangling_and_adds_the_slash():
    assert hb.normalize_path("/api/config") == "/api/config"
    assert hb.normalize_path("api/config") == "/api/config"
    assert hb.normalize_path("C:/Program Files/Git/api/config") == "/api/config"
    assert hb.normalize_path(
        "C:/Users/me/AppData/Local/Programs/Git/clip/v2/resource/light"
    ) == "/clip/v2/resource/light"


LIGHTS = [
    {"id": "aaa", "metadata": {"name": "Desk lamp"}},
    {"id": "bbb", "metadata": {"name": "Hue color lamp"}},
]


def test_pick_light_by_number_name_or_id():
    assert hb.pick_light(LIGHTS, "2")["id"] == "bbb"
    assert hb.pick_light(LIGHTS, "desk LAMP")["id"] == "aaa"
    assert hb.pick_light(LIGHTS, "bbb")["id"] == "bbb"


def test_pick_light_needs_a_choice_when_there_are_several():
    with pytest.raises(ValueError):
        hb.pick_light(LIGHTS, None)
    assert hb.pick_light(LIGHTS[:1], None)["id"] == "aaa"
    with pytest.raises(ValueError):
        hb.pick_light(LIGHTS, "nope")


def test_describe_light_handles_a_white_only_light():
    text = hb.describe_light(1, {"id": "x", "metadata": {"name": "White"}, "on": {"on": True}})
    assert "no color support" in text and "White" in text
