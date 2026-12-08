#!/usr/bin/env python3
"""Test tool: send color/brightness commands to a Philips Hue Bridge from this
computer, using the bridge's local v2 API. Standard library only.

    python tools/hue_bridge.py pair            # once: press the bridge's link button
    python tools/hue_bridge.py lights          # list lights (shows if your bulb is on the bridge)
    python tools/hue_bridge.py use 1           # remember which light to control
    python tools/hue_bridge.py set --hex FF3124 --brightness 30
    python tools/hue_bridge.py set --rgb 255 150 20 --transition 1000
    python tools/hue_bridge.py off             # / on
    python tools/hue_bridge.py raw GET /clip/v2/resource/light

The bridge address, application key and chosen light are saved in
tools/.hue_bridge.json (gitignored; the key controls your lights, so never
commit it). The first connection's TLS certificate fingerprint is saved too
and checked on later runs; the bridge's own certificate can't be verified
against a public authority, so this pins whatever it presented at pairing.
"""
import argparse
import hashlib
import http.client
import json
import re
import ssl
import sys
import time
from pathlib import Path

CONFIG_PATH = Path(__file__).with_name(".hue_bridge.json")
DEFAULT_IP = "192.168.0.100"
DEVICETYPE = "redpole#test_tool"
PAIR_WAIT_SECONDS = 30
REQUEST_TIMEOUT_SECONDS = 8


# ---------------------------------------------------------------- pure helpers

def rgb_to_xy(r, g, b):
    """sRGB (0-255) -> CIE xy, the 'Wide RGB D65' conversion Hue documents.
    Same math as rgbToXy() in the firmware, so colors match what the rig sends."""
    def linear(c):
        c = c / 255.0
        return ((c + 0.055) / 1.055) ** 2.4 if c > 0.04045 else c / 12.92

    r, g, b = linear(r), linear(g), linear(b)
    big_x = r * 0.649926 + g * 0.103455 + b * 0.197109
    big_y = r * 0.234327 + g * 0.743075 + b * 0.022598
    big_z = g * 0.053077 + b * 1.035763
    total = big_x + big_y + big_z
    if total <= 0:
        return 0.0, 0.0
    return big_x / total, big_y / total


def parse_hex(text):
    text = text.strip().lstrip("#")
    if len(text) != 6:
        raise ValueError(f"expected a 6-digit hex color like FF3124, got {text!r}")
    return int(text[0:2], 16), int(text[2:4], 16), int(text[4:6], 16)


def build_state_body(rgb=None, xy=None, brightness=None, on=None, transition_ms=None):
    """The JSON for PUT /clip/v2/resource/light/<id>. Setting a color or a
    brightness also turns the light on unless `on` says otherwise.

    The transition field (`dynamics.duration`, milliseconds) is recalled from
    Hue's v2 docs but not yet confirmed on this bridge; if it's wrong, the
    bridge's response will say so."""
    if rgb is not None and xy is not None:
        raise ValueError("give a color as --rgb/--hex or --xy, not both")
    if xy is None and rgb is not None:
        for channel in rgb:
            if not 0 <= channel <= 255:
                raise ValueError("RGB values must be 0-255")
        xy = rgb_to_xy(*rgb)

    body = {}
    if xy is not None:
        body["color"] = {"xy": {"x": round(xy[0], 4), "y": round(xy[1], 4)}}
    if brightness is not None:
        if not 0 <= brightness <= 100:
            raise ValueError("brightness is a percent, 0-100")
        body["dimming"] = {"brightness": float(brightness)}
    if on is None and body:
        on = True
    if on is not None:
        body["on"] = {"on": bool(on)}
    if transition_ms is not None:
        body["dynamics"] = {"duration": int(transition_ms)}
    if not body:
        raise ValueError("nothing to set: give a color, a brightness, or --off")
    return body


def parse_pair_response(payload):
    """The v1-style answer to POST /api -> ("ok", key) | ("link_button", None) |
    ("error", message)."""
    if not isinstance(payload, list) or not payload:
        return "error", f"unexpected response: {payload!r}"
    first = payload[0]
    if "success" in first:
        return "ok", first["success"].get("username")
    error = first.get("error", {})
    if error.get("type") == 101:
        return "link_button", None
    return "error", error.get("description", repr(first))


def normalize_path(path):
    """Make a request path usable from any shell. Git Bash rewrites an argument
    like /api/config into C:/Program Files/Git/api/config before Python sees
    it; undo that, and accept a path typed without its leading slash."""
    path = re.sub(r"^[A-Za-z]:[/\\][^?]*?Git(?=[/\\])", "", path.strip())
    path = path.replace("\\", "/")
    return path if path.startswith("/") else "/" + path


def pick_light(lights, selector):
    """selector: None (only valid if there's exactly one light), a 1-based list
    number, a light id, or a name (case-insensitive)."""
    if selector is None:
        if len(lights) == 1:
            return lights[0]
        raise ValueError("more than one light: pick one with --light (see 'lights')")
    selector = str(selector)
    if selector.isdigit() and 1 <= int(selector) <= len(lights):
        return lights[int(selector) - 1]
    for light in lights:
        if light.get("id") == selector:
            return light
    for light in lights:
        if light.get("metadata", {}).get("name", "").lower() == selector.lower():
            return light
    raise ValueError(f"no light matches {selector!r} (see 'lights')")


def describe_light(number, light):
    name = light.get("metadata", {}).get("name", "?")
    on = light.get("on", {}).get("on")
    brightness = light.get("dimming", {}).get("brightness")
    xy = light.get("color", {}).get("xy")
    parts = [f"{number}. {name}", f"id={light.get('id')}", f"on={on}"]
    if brightness is not None:
        parts.append(f"brightness={brightness:.0f}%")
    if xy:
        parts.append(f"xy=({xy['x']:.4f}, {xy['y']:.4f})")
    else:
        parts.append("(no color support)")
    return "  ".join(parts)


# --------------------------------------------------------------------- storage

def load_config():
    if CONFIG_PATH.exists():
        return json.loads(CONFIG_PATH.read_text())
    return {}


def save_config(config):
    CONFIG_PATH.write_text(json.dumps(config, indent=2))


# --------------------------------------------------------------------- network

class CertificateChanged(Exception):
    pass


def request(config, method, path, body=None, use_key=True):
    """One HTTPS request to the bridge. Returns (status, parsed_json_or_text,
    certificate_sha256). Certificate verification against a public authority
    is off (the bridge presents its own certificate); instead the fingerprint
    saved at pairing is enforced when there is one."""
    context = ssl._create_unverified_context()
    connection = http.client.HTTPSConnection(
        config.get("ip", DEFAULT_IP), 443, timeout=REQUEST_TIMEOUT_SECONDS, context=context
    )
    try:
        connection.connect()
        fingerprint = hashlib.sha256(connection.sock.getpeercert(binary_form=True)).hexdigest()
        pinned = config.get("cert_sha256")
        if pinned and pinned != fingerprint:
            raise CertificateChanged(
                "the bridge's certificate is different from the one saved at pairing. "
                "If you didn't expect that, stop. If the bridge was reset or updated, "
                "run 'pair' again to trust the new one."
            )
        headers = {"Content-Type": "application/json"}
        if use_key and config.get("key"):
            headers["hue-application-key"] = config["key"]
        connection.request(method, path, json.dumps(body) if body is not None else None, headers)
        response = connection.getresponse()
        raw = response.read().decode("utf-8", errors="replace")
    finally:
        connection.close()
    try:
        parsed = json.loads(raw) if raw else None
    except json.JSONDecodeError:
        parsed = {"_text": raw[:300]}
    return response.status, parsed, fingerprint


def need_key(config):
    if not config.get("key"):
        sys.exit("Not paired yet. Press the bridge's link button, then run: "
                 "python tools/hue_bridge.py pair")


def fetch_lights(config):
    status, payload, _ = request(config, "GET", "/clip/v2/resource/light")
    if status != 200 or not isinstance(payload, dict):
        sys.exit(f"Could not list lights (HTTP {status}): {payload}")
    return payload.get("data", [])


# -------------------------------------------------------------------- commands

def cmd_pair(args):
    config = load_config()
    config["ip"] = args.ip or config.get("ip", DEFAULT_IP)
    config.pop("cert_sha256", None)  # pairing (re)trusts the certificate it sees now
    print(f"Press the round link button on the bridge now (waiting up to {args.wait} s)...", flush=True)
    deadline = time.time() + args.wait
    while True:
        _, payload, fingerprint = request(
            config, "POST", "/api",
            {"devicetype": DEVICETYPE, "generateclientkey": True}, use_key=False,
        )
        kind, value = parse_pair_response(payload)
        if kind == "ok":
            config["key"] = value
            config["cert_sha256"] = fingerprint
            save_config(config)
            print(f"Paired. Saved to {CONFIG_PATH.name} (keep it private; don't commit it).")
            print("Next: python tools/hue_bridge.py lights")
            return 0
        if kind == "link_button" and time.time() < deadline:
            time.sleep(2)
            continue
        print("Pairing failed: link button not pressed in time." if kind == "link_button"
              else f"Pairing failed: {value}")
        return 1


def cmd_lights(args):
    config = load_config()
    need_key(config)
    lights = fetch_lights(config)
    if not lights:
        print("The bridge reports no lights. Add the bulb to the bridge in the Hue app first.")
        return 1
    for number, light in enumerate(lights, start=1):
        marker = "*" if light.get("id") == config.get("light_id") else " "
        print(marker, describe_light(number, light))
    print("(* = the light 'set'/'on'/'off' use by default; choose with: use <number|name|id>)")
    return 0


def cmd_use(args):
    config = load_config()
    need_key(config)
    light = pick_light(fetch_lights(config), args.light)
    config["light_id"] = light["id"]
    save_config(config)
    print("Using:", light.get("metadata", {}).get("name"), light["id"])
    return 0


def resolve_light_id(config, selector):
    if selector is None and config.get("light_id"):
        return config["light_id"]
    return pick_light(fetch_lights(config), selector)["id"]


def put_state(config, selector, body):
    light_id = resolve_light_id(config, selector)
    started = time.time()
    status, payload, _ = request(config, "PUT", f"/clip/v2/resource/light/{light_id}", body)
    elapsed_ms = (time.time() - started) * 1000
    print(f"PUT {json.dumps(body)}")
    print(f"-> HTTP {status} in {elapsed_ms:.0f} ms: {json.dumps(payload)}")
    errors = payload.get("errors") if isinstance(payload, dict) else None
    return 0 if status == 200 and not errors else 1


def cmd_set(args):
    config = load_config()
    need_key(config)
    rgb = parse_hex(args.hex) if args.hex else (tuple(args.rgb) if args.rgb else None)
    xy = tuple(args.xy) if args.xy else None
    body = build_state_body(rgb=rgb, xy=xy, brightness=args.brightness,
                            on=False if args.off else None, transition_ms=args.transition)
    return put_state(config, args.light, body)


def cmd_on_off(args, on):
    config = load_config()
    need_key(config)
    return put_state(config, args.light, build_state_body(on=on))


def cmd_raw(args):
    config = load_config()
    body = json.loads(args.body) if args.body else None
    status, payload, _ = request(config, args.method.upper(), normalize_path(args.path), body,
                                 use_key=bool(config.get("key")))
    print(f"HTTP {status}")
    print(json.dumps(payload, indent=2))
    return 0


def main():
    parser = argparse.ArgumentParser(description="Send color/brightness commands to a Hue Bridge.")
    sub = parser.add_subparsers(dest="command", required=True)

    pair = sub.add_parser("pair", help="get an application key (press the bridge's link button first)")
    pair.add_argument("--ip", help=f"bridge address (default {DEFAULT_IP} or the saved one)")
    pair.add_argument("--wait", type=int, default=PAIR_WAIT_SECONDS,
                      help=f"seconds to wait for the link button (default {PAIR_WAIT_SECONDS})")

    sub.add_parser("lights", help="list the bridge's lights")

    use = sub.add_parser("use", help="choose the default light")
    use.add_argument("light", help="list number, name, or id")

    for name in ("on", "off"):
        simple = sub.add_parser(name, help=f"turn the light {name}")
        simple.add_argument("--light", help="list number, name, or id (default: saved light)")

    set_cmd = sub.add_parser("set", help="set color and/or brightness")
    set_cmd.add_argument("--light", help="list number, name, or id (default: saved light)")
    color = set_cmd.add_mutually_exclusive_group()
    color.add_argument("--hex", help="color as RRGGBB, e.g. FF3124")
    color.add_argument("--rgb", nargs=3, type=int, metavar=("R", "G", "B"), help="color as 0-255 values")
    color.add_argument("--xy", nargs=2, type=float, metavar=("X", "Y"), help="CIE xy color, 0-1")
    set_cmd.add_argument("--brightness", type=float, help="percent, 0-100")
    set_cmd.add_argument("--transition", type=int, metavar="MS", help="fade time in milliseconds")
    set_cmd.add_argument("--off", action="store_true", help="turn the light off")

    raw = sub.add_parser("raw", help="send any request, e.g. raw GET /clip/v2/resource/light")
    raw.add_argument("method")
    raw.add_argument("path")
    raw.add_argument("body", nargs="?", help="JSON body")

    args = parser.parse_args()
    try:
        if args.command == "pair":
            return cmd_pair(args)
        if args.command == "lights":
            return cmd_lights(args)
        if args.command == "use":
            return cmd_use(args)
        if args.command == "on":
            return cmd_on_off(args, True)
        if args.command == "off":
            return cmd_on_off(args, False)
        if args.command == "set":
            return cmd_set(args)
        if args.command == "raw":
            return cmd_raw(args)
    except (ValueError, CertificateChanged) as exc:
        sys.exit(f"Error: {exc}")
    except OSError as exc:
        sys.exit(f"Could not reach the bridge at {load_config().get('ip', DEFAULT_IP)}: {exc}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
