// On-device self-test for hue_logic: run it with the serial command
// "hue selftest". There is no host compiler on the dev machine, so these
// pure-logic cases run on the board instead. One PASS/FAIL line per case.
#include <Arduino.h>
#include <math.h>
#include <string.h>
#include "hue_logic.h"

static int g_pass = 0;
static int g_total = 0;

static void check(const char* name, bool ok, const char* detail = "") {
  g_total++;
  if (ok) {
    g_pass++;
    Serial.printf("PASS %s\n", name);
  } else {
    Serial.printf("FAIL %s: %s\n", name, detail);
  }
}

static bool near(float a, float b, float tol = 0.001f) { return fabsf(a - b) <= tol; }

static HueState blankState() {
  HueState s;
  s.hasColor = false;
  s.x = 0;
  s.y = 0;
  s.hasBrightness = false;
  s.brightnessPercent = 0;
  s.on = -1;
  s.durationMs = -1;
  return s;
}

static HueState redAt30(int on, int32_t durationMs) {
  HueState s = blankState();
  hueRgbToXy(255, 0, 0, &s.x, &s.y);
  s.hasColor = true;
  s.hasBrightness = true;
  s.brightnessPercent = 30.0f;
  s.on = on;
  s.durationMs = durationMs;
  return s;
}

static void testXy() {
  float x, y;
  hueRgbToXy(255, 255, 255, &x, &y);
  check("xy_white", near(x, 0.3127f) && near(y, 0.3290f), "expected (0.3127, 0.3290)");
  hueRgbToXy(255, 0, 0, &x, &y);
  check("xy_red", near(x, 0.7350f) && near(y, 0.2650f), "expected (0.7350, 0.2650)");
  hueRgbToXy(0, 0, 0, &x, &y);
  check("xy_black", x == 0.0f && y == 0.0f, "expected exactly (0, 0)");
}

static void testBody() {
  char buf[200];
  char detail[220];

  const char* wantColor =
      "{\"color\":{\"xy\":{\"x\":0.7350,\"y\":0.2650}},\"dimming\":{\"brightness\":30.0},\"on\":{\"on\":true}}";
  int n = hueBuildStateBody(redAt30(1, -1), buf, sizeof(buf));
  snprintf(detail, sizeof(detail), "got n=%d '%s'", n, n > 0 ? buf : "");
  check("body_color", n == (int)strlen(wantColor) && strcmp(buf, wantColor) == 0, detail);

  HueState off = blankState();
  off.on = 0;
  n = hueBuildStateBody(off, buf, sizeof(buf));
  snprintf(detail, sizeof(detail), "got n=%d '%s'", n, n > 0 ? buf : "");
  check("body_off", n > 0 && strcmp(buf, "{\"on\":{\"on\":false}}") == 0, detail);

  const char* suffix = ",\"dynamics\":{\"duration\":2500}}";
  n = hueBuildStateBody(redAt30(1, 2500), buf, sizeof(buf));
  size_t len = n > 0 ? strlen(buf) : 0;
  size_t sl = strlen(suffix);
  snprintf(detail, sizeof(detail), "got n=%d '%s'", n, n > 0 ? buf : "");
  check("body_duration", n > 0 && len >= sl && strcmp(buf + len - sl, suffix) == 0, detail);

  char small[10];
  check("body_small_buffer", hueBuildStateBody(redAt30(1, -1), small, sizeof(small)) == -1,
        "expected -1 for a 10-byte buffer");
  check("body_empty", hueBuildStateBody(blankState(), buf, sizeof(buf)) == -1,
        "expected -1 when nothing is set");
}

static void testFade() {
  HueFadePlan p = huePlanFade(255, 49, 36, 3000);
  check("fade_two_legs", p.twoLegs && p.leg1Ms == 1500 && p.leg2Ms == 1500 && p.targetR == 255 &&
                             p.targetG == 49 && p.targetB == 36,
        "expected two legs of 1500 ms to the target");

  p = huePlanFade(255, 49, 36, 3001);
  check("fade_odd_total", p.twoLegs && p.leg1Ms + p.leg2Ms == 3001, "legs must sum to the total");

  p = huePlanFade(HUE_WAYPOINT_R, HUE_WAYPOINT_G, HUE_WAYPOINT_B, 3000);
  check("fade_single_at_waypoint", !p.twoLegs && p.leg1Ms == 3000 && p.leg2Ms == 0,
        "a target at the waypoint is one 3000 ms leg");

  p = huePlanFade(250, 240, 235, 3000);
  check("fade_single_near_white", !p.twoLegs && p.leg1Ms == 3000, "a near-white target is one leg");
}

static void testWifi() {
  char ssid[33];
  char pass[64];

  bool ok = hueParseWifiLine("Home pass", ssid, sizeof(ssid), pass, sizeof(pass));
  check("wifi_basic", ok && strcmp(ssid, "Home") == 0 && strcmp(pass, "pass") == 0, "Home / pass");

  ok = hueParseWifiLine("Home my pass phrase", ssid, sizeof(ssid), pass, sizeof(pass));
  check("wifi_spaces", ok && strcmp(ssid, "Home") == 0 && strcmp(pass, "my pass phrase") == 0,
        "password keeps its spaces");

  ok = hueParseWifiLine("MixedCase Pa$$W0rd!", ssid, sizeof(ssid), pass, sizeof(pass));
  check("wifi_case_symbols", ok && strcmp(ssid, "MixedCase") == 0 && strcmp(pass, "Pa$$W0rd!") == 0,
        "case and symbols kept");

  ok = hueParseWifiLine("  Net   pw  ", ssid, sizeof(ssid), pass, sizeof(pass));
  check("wifi_trim", ok && strcmp(ssid, "Net") == 0 && strcmp(pass, "pw") == 0, "outer spaces trimmed");

  check("wifi_missing", !hueParseWifiLine("OnlyName", ssid, sizeof(ssid), pass, sizeof(pass)) &&
                            !hueParseWifiLine("", ssid, sizeof(ssid), pass, sizeof(pass)),
        "a missing SSID or password must return false");

  char longSsid[48];
  memset(longSsid, 'a', 33);
  strcpy(longSsid + 33, " pw");
  char longPass[80];
  strcpy(longPass, "net ");
  memset(longPass + 4, 'b', 64);
  longPass[68] = '\0';
  check("wifi_too_long", !hueParseWifiLine(longSsid, ssid, sizeof(ssid), pass, sizeof(pass)) &&
                             !hueParseWifiLine(longPass, ssid, sizeof(ssid), pass, sizeof(pass)),
        "a 33-char SSID and a 64-char password must be rejected");
}

static void testMask() {
  char out[16];
  hueMaskSecret("", out, sizeof(out));
  check("mask_empty", strcmp(out, "(not set)") == 0, out);
  hueMaskSecret("abc", out, sizeof(out));
  check("mask_short", strcmp(out, "***") == 0, out);
  hueMaskSecret("abcdefgh", out, sizeof(out));
  check("mask_long", strcmp(out, "ab***") == 0, out);
}

void hueRunSelfTest() {
  g_pass = 0;
  g_total = 0;
  testXy();
  testBody();
  testFade();
  testWifi();
  testMask();
  Serial.printf("hue selftest: %d/%d passed\n", g_pass, g_total);
}
