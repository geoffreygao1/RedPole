#ifndef HUE_BRIDGE_H
#define HUE_BRIDGE_H

// Talks to the Hue Bridge over Wi-Fi: HTTPS requests to its local v2 API.
// TLS runs without certificate checking (the bridge presents its own
// certificate; a known gap recorded in the design spec).

#include <Arduino.h>

#include "hue_settings.h"

#define HUE_REQUEST_TIMEOUT_MS 3000
#define HUE_BACKOFF_MS 5000  // after a network failure, Hue calls are skipped this long

// Loads the effective settings (saved values plus the private defaults),
// puts Wi-Fi in station mode with auto-reconnect, and starts joining if a
// network is known. Returns at once; it never waits for the join.
void initHueBridge();

// The settings the module is using now. Code that edits settings loads the
// *saved-only* copy (hueLoadSettings(&s, false)), saves it, then calls
// hueReloadSettings() so this cache catches up.
const HueSettings& hueSettings();
void hueReloadSettings();

bool hueWifiUp();

// One HTTPS request to the saved bridge address, with a 3 s connect/response
// timeout, over a connection that is kept alive between calls. The key header
// is added unless useKey is false (pairing). Returns the HTTP status, or -1
// if there was no Wi-Fi/address or the request failed. Logs
// "[hue] <METHOD> <path> -> <status> in <ms> ms". body may be NULL.
int hueRequest(const char* method, const char* path, const char* body, String* responseOut,
               bool useKey = true);

// ---- controlling the saved lights -------------------------------------------

// Wi-Fi up, a key and at least one light saved, and not inside the 5 s pause
// that follows a network failure.
bool hueBridgeReady();

// Each sends one PUT per saved light, back to back, in saved order, and
// cancels any running fade first. White and color also set brightness to
// HUE_BRIGHTNESS_PERCENT and switch the light on; the color for light i is
// hueCommandForLight(i, ...). They return at once (printing one short reason
// at most once per pause) when the bridge isn't ready. A network failure
// (no answer, timeout, non-2xx) starts the pause and skips the rest of that
// burst; a per-light error (HTTP 200, non-empty "errors") is only logged.
void hueSetWhite();
void hueSetColor(uint8_t r, uint8_t g, uint8_t b);
void hueSetOff();

// How long the lights take to blend to white when a capture starts (hueSetWhite).
// hueSetColor and hueSetOff stay instant. The bridge does the blending.
#define HUE_WHITE_FADE_MS 600

// Total length of the fade after a capture (white -> orange -> measured color).
#define HUE_FADE_TOTAL_MS 3000

// Fades every saved light from where it is to the color (via hueCommandForLight)
// over totalMs. Leg 1 goes to every light now, back to back: to the warm orange
// waypoint if that light's plan has two legs, else straight to its target, with
// dynamics.duration = leg1Ms (the bridge does the fading). A second leg, to the
// target, is sent by hueBridgeTick() once leg 1 is done. Cancels any fade first.
void hueFadeTo(uint8_t r, uint8_t g, uint8_t b, uint32_t totalMs);

// Call once per loop(): sends the pending second leg (one burst to every light)
// when it is due. Never waits.
void hueBridgeTick();

// Stops a fade in progress: a pending second leg is dropped. (A leg already
// sent is not undone; the next hueSet* overrides it.)
void hueCancelFade();

// Finds a bridge on the network by mDNS (service _hue._tcp). Copies the first
// address found to ipOut and returns true; false if none answered.
bool hueDiscoverBridge(char* ipOut, size_t cap);

#endif
