#ifndef HUE_BRIDGE_H
#define HUE_BRIDGE_H

// Talks to the Hue Bridge over Wi-Fi: HTTPS requests to its local v2 API.
// TLS runs without certificate checking (the bridge presents its own
// certificate; a known gap recorded in the design spec).

#include <Arduino.h>

#include "hue_settings.h"

#define HUE_REQUEST_TIMEOUT_MS 3000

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

// Finds a bridge on the network by mDNS (service _hue._tcp). Copies the first
// address found to ipOut and returns true; false if none answered.
bool hueDiscoverBridge(char* ipOut, size_t cap);

#endif
