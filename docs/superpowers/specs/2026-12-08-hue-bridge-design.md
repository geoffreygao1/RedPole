# Hue Bridge (local HTTP API) replaces Hue-over-Bluetooth: design

Date: 2026-12-08
Branch: `hue-bridge`, started from `origin/hue-ble` (which already carries the
camera tuning/viewer work from `neopixel-strip`).

## Intent

RedPole measures the color of a fingertip with the camera and shows it on a
Philips Hue color bulb. On `hue-ble` the ESP32 talks to the bulb directly over
Bluetooth. The user has bought a Hue Bridge and wants the rig to send local
API calls to the bridge instead, so the bulb is controlled through the bridge.

The user did not say why beyond "I've purchased a bridge and would like to set
that up with the light I currently have". Known pain with the Bluetooth path
(from this project's history): the bulb accepts only one bonded controller,
the link needs bonding workarounds, and a dropped link costs seconds to
reconnect. **Update (user, during the build):** there will be N lights, not
one (a second is already on the bridge). The single signal from the camera
system must be able to send *different*, *synced* commands to each connected
light. For now every light shows the same color; different per-light
behavior comes later, so the design leaves a seam for it.

## Goals

- Button capture (changed by the user on 2026-12-08, after the first hardware
  run): the illumination LED comes on first, then the lights go white, one
  frame is measured, and the lights fade to the hue-shifted measured color.
  The LED stays on as long as the button is held, up to a hard limit of 5 s
  (`LED_MAX_ON_MS`, enforced by a timer that fires even while the firmware is
  blocked), so the user can look at their finger's color as long as they like
  without overheating the part. A cancelled capture turns the lights off.
- Up to `HUE_MAX_LIGHTS` (8) lights, each addressed by its v2 light id. One
  capture drives all selected lights together: every request for an event is
  sent back-to-back and each light fades on the bridge in parallel, so the
  lights move in sync (offset only by the request time per light).
- A single seam, `hueCommandForLight(index, r, g, b)`, decides what color a
  given light shows for a measured color. Today it returns the measured color
  for every light ("same color for now", the user's words).
- First-time setup is done from the board over serial. No secret (Wi-Fi
  password, bridge key) is ever committed to the repo.
- The board still works standalone, with no PC attached.

## Non-goals

- Groups, rooms, or scenes (each light is addressed on its own).
- Defining the different per-light behaviors now; the user has not described
  them yet. Roles/profiles are added when they do.
- Hue Entertainment streaming, the event stream, the cloud/remote API.
- Automatic bridge re-discovery after its IP changes (re-run pairing).
- Certificate validation / pinning (a later upgrade; see TLS below).
- Keeping Bluetooth control. A bulb on a bridge is controlled through the
  bridge, so the BLE code is removed on this branch (it stays on `hue-ble`).

## Anti-goals (a failure even if it technically works)

- A Wi-Fi or bridge problem that leaves the illumination LED on past its
  limit, or hangs the button/capture for more than a few seconds. The LED-off
  guarantee (release ISR cuts it; a timer cuts it at `LED_MAX_ON_MS`) is the
  project's top priority and must not depend on the network.
- Needing a PC attached for normal operation.

## Constraints and facts

Verified on this bridge (read-only queries on 2026-12-08):
- Square v2 bridge (`BSB002`), API version 1.78.0, firmware swversion
  1978753000, not factory-new, id `C42996FFFE698D02`, reachable at
  `192.168.0.100` (DHCP; the user should reserve this address in the router).
- It serves HTTPS on 443 with a per-bridge certificate: subject CN is the
  lowercase bridge id, issuer CN is `root-bridge`, valid 2017-01-01 to
  2038-01-19. Port 80 was not re-checked after the user's PC dropped a stale
  duplicate address; the design doesn't use it (v2 is HTTPS only).
- From the user's PC on the same Wi-Fi network (a PC is much faster than an
  ESP32, so these are floor values): `GET /api/config` returns 200; the v2
  endpoint answers 403 without a key, as the docs describe, so v2 is live; a
  fresh TLS connection takes about 0.10 to 0.13 s; requests reusing one
  keep-alive connection take about 14 ms each.

From Hue's "Getting started" page for the v2 API (supplied by the user):
- Base: `https://<bridge-ip>/clip/v2/resource/...`; authorize every request
  with the header `hue-application-key: <key>`. Without it: 403.
- Pairing: press the bridge's link button, then
  `POST https://<bridge-ip>/api` with body
  `{"devicetype":"app_name#instance_name","generateclientkey":true}`. Before
  the button press it returns a "link button not pressed" error; after, the
  response contains the new username, which is the application key.
- `GET .../resource/device` lists devices; each light's control service has an
  `rid` (UUID) used as `.../resource/light/<rid>`.
- Control: `PUT .../resource/light/<rid>` with `{"on":{"on":false}}`, or
  `{"dimming":{"brightness":50.0},"color":{"xy":{"x":0.4605,"y":0.2255}}}`
  (brightness is a percent; x, y in 0..1).
- Discovery options listed there: the app, mDNS, `https://discovery.meethue.com`,
  the router's DHCP table. The page says production apps should discover
  automatically and validate the certificate.

Confirmed on the real bridge from the user's PC on 2026-12-08, using
`tools/hue_bridge.py` (committed with this design; the PC tool is also the
reference for request shapes):
- Pairing works as documented; the response is
  `[{"success":{"username":"<key>"}}]` (v1-style list), and before the button
  press it is an `error` with `type` 101.
- The bulb ("Hue color lamp 1") is on the bridge, so step 0 below is done. It
  showed up in `GET /clip/v2/resource/light` with `metadata.name`, `on.on`,
  `dimming.brightness` and `color.xy`.
- `PUT .../light/<rid>` with
  `{"color":{"xy":{...}},"dimming":{"brightness":30.0},"on":{"on":true}}`
  returns HTTP 200 and `{"data":[{"rid":...,"rtype":"light"}],"errors":[]}`.
- A fade time is `{"dynamics":{"duration":<ms>}}` added to the same body. It
  was accepted at 1000, 2500 and 5000 ms with no errors, and the user saw the
  fades as smooth, with no purple swing, in both directions.
- A request took about 150 to 180 ms from the PC with a brand-new TLS
  connection each time.
- A straight fade from white to the red-orange target passes through pink
  (white mixed with red is pink). The user tried a two-step route through
  orange (white to `rgb(255,150,20)` = xy 0.5849/0.3950, then to the target,
  2.5 s each) and preferred it (see the fade route under Design).

Still not confirmed (builder checks on the board or against the Hue docs):
command rate limits (recalled as roughly 10 per second per light), the exact
JSON shape of an error response, the mDNS service name, and the TLS handshake
time and RAM cost on the ESP32-S3.

Project constraints that carry over unchanged: XIAO ESP32S3 Sense; button on
D2, illumination MOSFET on D0; the release ISR cuts the LED; the bulb's
brightness stays at the 30% cap; the displayed color is
`applyColorBiasAndNormalize()` (`HUE_SHIFT_TOWARD_RED`) of the raw reading.
Wi-Fi is 2.4 GHz only. The user wants a warning before any flash or hardware
test.

Step 0, not code: the bulb must be on the bridge before any firmware testing,
and the BLE bond to the ESP32 is then no longer used. **Done:** the bulb
("Hue color lamp 1") is on the bridge, confirmed 2026-12-08.

Assumption (user can correct): the board joins the same 2.4 GHz Wi-Fi
network and subnet as the bridge (the user's PC reaches the bridge from that
network).

## Approaches considered

- **A: drop-in module, settings saved on the board, set over serial.** (Chosen
  by me; the user did not pick one and handed me the call.) A new
  `hue_bridge` module replaces `ble_handler` with the same behaviors (white,
  color, fade, off). Wi-Fi credentials, bridge IP, application key and light id
  live in flash (NVS), set with serial commands. Matches how the camera
  settings already work; nothing secret in the repo; no reflash to change
  network. Cost: a fresh board needs a PC once for setup.
- **B: settings in a gitignored code header.** Pair once from Postman, paste
  the key into a header. Least firmware, but every change needs a reflash and
  it is easy to commit the secrets file by accident.
- **C: Entertainment streaming.** Very smooth fades, but needs a DTLS stream
  and an entertainment area, far beyond one color change. Rejected.

Calls I made inside A (the user can overrule):
- **Fades:** the bridge does the fading (`dynamics.duration`), not the ESP32.
  Decided with the user after testing on the real bulb: the fade after a
  capture goes through a warm waypoint (two requests), not straight to the
  target, because the straight white-to-red path looks pink in the middle.
  Default total length 3 s, my call, a `#define` to tune by eye (the user
  tried 1 s, 2.5 s and 5 s and found them all smooth).
- **TLS:** skip certificate verification on the LAN for now (known gap,
  recorded here). The per-bridge certificate above makes trust-on-first-use
  pinning a reasonable later upgrade.
- **API version:** v2 only (the supplied docs; v1 not used).
- **Bridge discovery:** `hue pair` finds the bridge by mDNS, with a typed IP
  (`hue ip <addr>`) as a fallback; the result is saved.

## Design

**Module.** New `src/hue_bridge.h/.cpp`; `ble_handler.*` and the NimBLE
dependency are removed. Same behaviors as the BLE module's calls: bulb to
white, bulb to an RGB color, fade to an RGB color over a duration, bulb off.
Each call now applies to **every selected light**. The target address
argument goes away because the lights are in saved settings. RGB-to-xy
conversion moves into this module (reuse the existing `rgbToXy`). Every
color/white call sets brightness 30 (percent) alongside the color in the same
request.

**Many lights.** The saved list holds up to 8 lights (id and name each). A
capture event produces one request per light in a burst: leg 1 to every light,
then, when due, leg 2 to every light. Each light's color comes from
`hueCommandForLight(index, r, g, b)` (identity for now), so each light carries
its own target and legs. A *network* failure (no answer, timeout, non-2xx)
starts the 5 s backoff and the rest of the burst is skipped at once, so a dead
bridge costs one 3 s timeout, not one per light. A *per-light* error (HTTP 200
with a non-empty `errors`, e.g. a bulb that is unreachable) is only logged and
the other lights still get their request. The bridge's recalled limit is about
10 light commands per second; if bursts of several lights need pacing, the
builder measures and spaces them. If the lights visibly drift apart in time,
the next step is Entertainment streaming, which is built for synced lights;
that is out of scope here.

**Fade route (decided with the user).** After a capture, the fade to the
measured color is two requests: first a `PUT` to a warm waypoint,
`rgb(255,150,20)` = xy (0.5849, 0.3950), with duration half the total, then,
when that leg is about done, a `PUT` to the target (the hue-shifted measured
color) with the other half. Both keep brightness at 30%. The second request
is sent from a small non-blocking timer in `loop()`, not by waiting inside
the capture function, so the button stays responsive during a multi-second
fade; a new button press cancels a pending second leg and starts a fresh
capture (the bulb-to-white request overrides whatever fade is running). If
the target is already near the waypoint, or lies beyond it, a single direct
request is fine; the builder picks the rule.

**Saved settings (NVS, its own namespace, separate from the camera's):** Wi-Fi
SSID and password, bridge IP, application key, and the list of selected lights
(count, then id and name for each, up to 8).

**Optional private defaults (added at the user's suggestion).** A gitignored
`src/hue_secrets.h` (template `src/hue_secrets.example.h`, committed) can define
`HUE_DEFAULT_WIFI_SSID`, `HUE_DEFAULT_WIFI_PASS`, `HUE_DEFAULT_BRIDGE_IP` and
`HUE_DEFAULT_APP_KEY`. They only fill fields that are still empty in flash, so
a value saved over serial always wins, and a fresh or erased board joins the
network with no typing. The file is optional (`__has_include`); the user
creates it themselves, and the build works without it. Caveat: a key set there
cannot be removed by `hue forget`.

**Serial commands (new):** `wifi <ssid> <password>` (save and connect),
`hue pair` (find bridge, wait for the link button for a bounded time, save the
key), `hue ip <addr>`, `hue lights` (list index, name, rid; selected lights
marked), `hue add <n>` and `hue remove <n>` (edit the selected list),
`hue status`, `hue forget` (clears the key and the selected list, not the
Wi-Fi). Existing test commands stay: `h`/`t` all lights red, `o` all lights
off. The BLE commands `b` and `d` are removed.
Secrets are never printed, not even in part: the password and key show only as
`(set)` or `(not set)`.

**Serial parsing.** The existing loop lowercases the whole line before
dispatching, which would corrupt an SSID or password. The `wifi` and `hue`
commands must be parsed from a copy of the line that keeps its original case.
`wifi <ssid> <password>`: the SSID is the first word and the password is the
rest of the line, so passwords may contain spaces (an SSID with spaces is not
supported in v1). Settled by me, not the user.

**Connection and failure behavior.**
- Wi-Fi joins at boot with a bounded wait, after the hardware inits (the same
  order as today), and never blocks the button, LED, or camera path.
- Keep the HTTPS connection alive between requests and reopen it when needed,
  to avoid a TLS handshake per call.
- Every request has a short connect and response timeout (about 3 s), and
  after a failure the Hue calls are skipped immediately for a short backoff
  (about 5 s), mirroring the BLE module's 3 s / 5 s. A skipped or failed call
  is logged and the capture carries on.
- Order in a button capture (user decision, 2026-12-08): illumination LED on
  first, then the lights go white. A slow or dead bridge can therefore spend
  the LED's 5 s budget before the frame is taken; then the capture is
  cancelled (lights off, message printed) rather than measuring an unlit
  finger, and the failure pause makes the next press fast. The fade starts
  while the LED is still on (the button held), and the board waits for the
  release or the limit before turning the LED off.
- Wi-Fi: turn on auto-reconnect; while Wi-Fi is down, Hue calls are skipped
  immediately (no waiting for a timeout). The board never needs a PC to
  reconnect.
- Latency: the calls are plain blocking calls on a warm keep-alive connection
  (opened at boot, reopened after a failure), with no separate task. On the
  PC a request on a warm connection takes about 14 ms, so the white call
  should be tens of milliseconds on the board. The user has said before that
  the bulb must turn white in step with the sensor LED, so the first
  measurement on hardware decides this: if the white call's typical time is
  above roughly 150 ms, revisit and make it non-blocking.
- Memory: the first step of the plan is a measured spike (connect and `PUT`
  with the camera going through its init/deinit cycle) to check the TLS
  session fits in internal RAM next to the camera buffers. If it doesn't,
  close the HTTPS connection before `initCamera()` and reopen it after. There
  is no plain-HTTP fallback, since v2 is HTTPS only.

**Capture flow.** `runFullCaptureWithIllumination()` in `main.cpp` keeps its
structure; only the Hue calls change. Boot banner and help text are updated.

## Testing

Manual hardware testing, per this project's convention (no firmware unit
tests), plus a clean PlatformIO build. Cases: pair and list lights; `h` red and
`o` off; a full button capture (white, measure, fade); early-release cancel
turns the bulb off; reboot keeps the saved settings; Wi-Fi unavailable or
bridge unreachable still gives a normal capture with the LED off and the call
skipped quickly; the 1 s class of timing for a color change; the two-leg fade looks right
(orange middle, no pink or purple) and the second leg lands on time without
blocking the button.

## Left to the builder

Function and file naming, how to parse the small JSON responses (hand-rolled
vs a library), exact timeout/backoff values, mDNS details, how status is
printed, how to split the work into commits, and confirming each
"not yet confirmed" item above.
