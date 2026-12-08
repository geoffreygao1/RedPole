#ifndef HUE_LOGIC_H
#define HUE_LOGIC_H

// Pure Hue-bridge logic: no Arduino, no network, no flash. Everything here is
// covered by the on-device self-test (serial: "hue selftest", hue_selftest.cpp).

#include <stdint.h>
#include <stddef.h>

// Standing brightness for every color/white request (percent, v2 API scale).
#define HUE_BRIGHTNESS_PERCENT 30.0f

// Warm waypoint the fade passes through so the middle looks orange, not pink
// (white mixed with red is pink). xy 0.5849, 0.3950.
#define HUE_WAYPOINT_R 255
#define HUE_WAYPOINT_G 150
#define HUE_WAYPOINT_B 20

// sRGB (0-255) to CIE xy, the "Wide RGB D65" conversion Hue documents. Same
// math as tools/hue_bridge.py's rgb_to_xy(). Black gives (0, 0).
void hueRgbToXy(uint8_t r, uint8_t g, uint8_t b, float* x, float* y);

// What a PUT to /clip/v2/resource/light/<id> should change.
struct HueState {
  bool hasColor;
  float x, y;
  bool hasBrightness;
  float brightnessPercent;
  int on;             // -1 unset, 0 off, 1 on
  int32_t durationMs;  // < 0 unset
};

// Writes the request body, keys in the order color, dimming, on, dynamics.
// Returns its length, or -1 if the buffer is too small or nothing is set.
int hueBuildStateBody(const HueState& s, char* out, size_t cap);

// A fade after a capture: either one request straight to the target, or two
// (to the warm waypoint, then to the target).
struct HueFadePlan {
  bool twoLegs;
  uint8_t targetR, targetG, targetB;
  uint32_t leg1Ms, leg2Ms;  // single leg: leg1Ms == total, leg2Ms == 0
};
HueFadePlan huePlanFade(uint8_t r, uint8_t g, uint8_t b, uint32_t totalMs);

// Parses the text after "wifi ": the SSID is the first word, the password is
// the rest of the line (spaces kept). Case is kept and outer whitespace is
// trimmed. False if either is missing or does not fit its buffer (the caps
// include the terminating NUL: 33 / 64 for 32-char SSIDs and 63-char passwords).
bool hueParseWifiLine(const char* rest, char* ssid, size_t ssidCap, char* pass, size_t passCap);

// "(not set)" for empty, "(set)" otherwise. Reveals nothing about the secret.
void hueMaskSecret(const char* secret, char* out, size_t cap);

// The bridge's answer to POST /api (the pairing request).
enum HuePairResult { HUE_PAIR_OK, HUE_PAIR_LINK_BUTTON, HUE_PAIR_ERROR };
// On HUE_PAIR_OK the new application key is copied to keyOut; a key that does
// not fit keyCap (including the NUL) or malformed JSON gives HUE_PAIR_ERROR.
HuePairResult hueParsePairResponse(const char* json, char* keyOut, size_t keyCap);

// One light from GET /clip/v2/resource/light.
struct HueListedLight {
  char id[40];
  char name[40];
  bool on;
  float brightness;  // percent; < 0 if the light has no dimming
};
// Parses the list into out (at most maxLights). Returns how many were stored,
// or -1 if the JSON is malformed or has no "data" array. The strings come from
// the network, so control characters in a name become '?' and an id keeps only
// letters, digits and '-' (anything else becomes '?'): they are printed to the
// terminal and the id goes into a request path.
int hueParseLights(const char* json, HueListedLight* out, int maxLights);

// The color one light is sent. This is the one place per-light behavior will
// go (offsets, a different hue, a delay...); today every light gets the
// measured color.
struct HueRgb {
  uint8_t r, g, b;
};
HueRgb hueCommandForLight(int lightIndex, uint8_t r, uint8_t g, uint8_t b);

// True if a PUT's answer has an empty "errors" array. False for a non-empty
// one (e.g. a bulb that is unreachable), for malformed JSON, or when there is
// no "errors" array at all.
bool hueResponseOk(const char* json);

// Defined in hue_selftest.cpp (which needs Arduino's Serial).
void hueRunSelfTest();

#endif
