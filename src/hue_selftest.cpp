// On-device self-test for hue_logic: run it with the serial command
// "hue selftest". There is no host compiler on the dev machine, so these
// pure-logic cases run on the board instead. One PASS/FAIL line per case.
#include <Arduino.h>
#include <math.h>
#include <string.h>
#include "hue_logic.h"
#include "hue_settings.h"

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
  check("mask_set_short", strcmp(out, "(set)") == 0, out);
  hueMaskSecret("abcdefgh", out, sizeof(out));
  check("mask_set_long", strcmp(out, "(set)") == 0, out);
  hueMaskSecret("supersecretpassword", out, sizeof(out));
  check("mask_leaks_nothing", strstr(out, "su") == nullptr && strstr(out, "rd") == nullptr, out);
}

// The saved-light list (pure operations on HueSettings; no flash involved).
static void testLights() {
  HueSettings s;
  hueSettingsClear(&s);

  bool ok = hueSettingsAddLight(&s, "id-1", "Lamp 1");
  check("lights_add", ok && s.lightCount == 1 && strcmp(s.lights[0].id, "id-1") == 0 &&
                          strcmp(s.lights[0].name, "Lamp 1") == 0,
        "one light stored with its id and name");

  check("lights_duplicate", !hueSettingsAddLight(&s, "id-1", "Lamp 1 again") && s.lightCount == 1,
        "the same id must not be added twice");

  hueSettingsClear(&s);
  bool allAdded = true;
  for (int i = 0; i < HUE_MAX_LIGHTS; i++) {
    char id[16];
    snprintf(id, sizeof(id), "id-%d", i);
    allAdded = allAdded && hueSettingsAddLight(&s, id, "L");
  }
  check("lights_max", allAdded && !hueSettingsAddLight(&s, "one-too-many", "L") &&
                          s.lightCount == HUE_MAX_LIGHTS,
        "eight lights fit, the ninth is refused");

  hueSettingsClear(&s);
  hueSettingsAddLight(&s, "a", "A");
  hueSettingsAddLight(&s, "b", "B");
  hueSettingsAddLight(&s, "c", "C");
  ok = hueSettingsRemoveLight(&s, 0);
  check("lights_remove_shifts", ok && s.lightCount == 2 && strcmp(s.lights[0].id, "b") == 0 &&
                                    strcmp(s.lights[1].id, "c") == 0,
        "removing the first light shifts the rest down");

  check("lights_remove_range", !hueSettingsRemoveLight(&s, -1) && !hueSettingsRemoveLight(&s, 2) &&
                                   s.lightCount == 2,
        "out-of-range removal changes nothing");

  char longId[41];
  memset(longId, 'x', 40);
  longId[40] = '\0';
  hueSettingsClear(&s);
  check("lights_long_id_rejected", !hueSettingsAddLight(&s, longId, "N") && s.lightCount == 0,
        "an id that does not fit its buffer is refused");

  char longName[80];
  memset(longName, 'n', 79);
  longName[79] = '\0';
  ok = hueSettingsAddLight(&s, "ok-id", longName);
  check("lights_long_name_truncated", ok && strlen(s.lights[0].name) == 39,
        "a long name is cut to fit, not rejected");
}

// Build-time defaults (from the gitignored hue_secrets.h) fill only EMPTY fields.
static void testDefaults() {
  HueSettings s;
  hueSettingsClear(&s);
  hueApplyDefaults(&s, "Net", "pw", "192.168.0.100", "KEY");
  check("defaults_fill_empty", strcmp(s.ssid, "Net") == 0 && strcmp(s.pass, "pw") == 0 &&
                                   strcmp(s.bridgeIp, "192.168.0.100") == 0 && strcmp(s.appKey, "KEY") == 0,
        "all four empty fields take the defaults");

  hueSettingsClear(&s);
  strcpy(s.ssid, "Saved");
  hueApplyDefaults(&s, "Net", "pw", "192.168.0.100", "KEY");
  check("defaults_keep_saved", strcmp(s.ssid, "Saved") == 0 && strcmp(s.pass, "pw") == 0,
        "a saved value is never overwritten");

  hueSettingsClear(&s);
  hueApplyDefaults(&s, "", "", "", "");
  check("defaults_empty_ignored", s.ssid[0] == 0 && s.pass[0] == 0 && s.bridgeIp[0] == 0 && s.appKey[0] == 0,
        "empty defaults change nothing");

  char longSsid[41];
  memset(longSsid, 's', 40);
  longSsid[40] = '\0';
  hueSettingsClear(&s);
  hueApplyDefaults(&s, longSsid, "pw", "", "");
  check("defaults_too_long_ignored", s.ssid[0] == 0 && strcmp(s.pass, "pw") == 0,
        "a default that doesn't fit is ignored, not truncated (a cut password would just fail)");
}

// Parsing the bridge's JSON answers (shapes taken from the real bridge).
static const char* LIGHTS_JSON =
    "{\"errors\":[],\"data\":["
    "{\"id\":\"aaaaaaaa-0000-0000-0000-000000000001\",\"type\":\"light\","
    "\"metadata\":{\"name\":\"Hue color lamp 1\",\"archetype\":\"sultan_bulb\"},"
    "\"on\":{\"on\":true},\"dimming\":{\"brightness\":26.0,\"min_dim_level\":0.2},"
    "\"color\":{\"xy\":{\"x\":0.4572,\"y\":0.4099}}},"
    "{\"id\":\"aaaaaaaa-0000-0000-0000-000000000002\",\"metadata\":{\"name\":\"Plain lamp\"},"
    "\"on\":{\"on\":false}}]}";

static void testParsers() {
  char key[64];
  check("pair_ok",
        hueParsePairResponse("[{\"success\":{\"username\":\"KEY123\",\"clientkey\":\"CK456\"}}]", key,
                             sizeof(key)) == HUE_PAIR_OK && strcmp(key, "KEY123") == 0,
        "the username is the application key");
  check("pair_link_button",
        hueParsePairResponse("[{\"error\":{\"type\":101,\"address\":\"\",\"description\":\"link button not pressed\"}}]",
                             key, sizeof(key)) == HUE_PAIR_LINK_BUTTON,
        "error type 101 means the button has not been pressed yet");
  check("pair_other_error",
        hueParsePairResponse("[{\"error\":{\"type\":7,\"description\":\"invalid value\"}}]", key, sizeof(key)) ==
            HUE_PAIR_ERROR,
        "any other error is an error");
  check("pair_garbage", hueParsePairResponse("not json", key, sizeof(key)) == HUE_PAIR_ERROR,
        "non-JSON is an error");
  char longKeyJson[160];
  snprintf(longKeyJson, sizeof(longKeyJson), "[{\"success\":{\"username\":\"%070d\"}}]", 7);
  check("pair_key_too_long", hueParsePairResponse(longKeyJson, key, sizeof(key)) == HUE_PAIR_ERROR,
        "a key that does not fit the buffer is an error, not a truncation");

  HueListedLight lights[4];
  int n = hueParseLights(LIGHTS_JSON, lights, 4);
  check("lights_two", n == 2 && strcmp(lights[0].id, "aaaaaaaa-0000-0000-0000-000000000001") == 0 &&
                          strcmp(lights[0].name, "Hue color lamp 1") == 0 && lights[0].on &&
                          fabsf(lights[0].brightness - 26.0f) < 0.01f && strcmp(lights[1].name, "Plain lamp") == 0 &&
                          !lights[1].on,
        "both lights with ids, names and on/off");
  check("lights_no_dimming", n == 2 && lights[1].brightness < 0.0f,
        "a light without dimming reports brightness < 0");
  check("lights_empty", hueParseLights("{\"errors\":[],\"data\":[]}", lights, 4) == 0, "an empty list is 0 lights");
  check("lights_invalid", hueParseLights("{\"oops\":1}", lights, 4) == -1 &&
                              hueParseLights("{\"data\":[{\"id\":\"x\"", lights, 4) == -1,
        "no data array, or truncated JSON, is -1");
  check("lights_capped", hueParseLights(LIGHTS_JSON, lights, 1) == 1, "stops at the buffer size");

  HueListedLight odd[2];
  int oddCount = hueParseLights(
      "{\"data\":[{\"id\":\"ab\\r\\ncd/..\",\"metadata\":{\"name\":\"Red\\u001b[31m \\u30e9\\u30f3\\u30d7\"}}]}", odd, 2);
  check("lights_sanitized", oddCount == 1 && strcmp(odd[0].id, "ab??cd???") == 0 &&
                                strcmp(odd[0].name, "Red?[31m \xe3\x83\xa9\xe3\x83\xb3\xe3\x83\x97") == 0,
        "control characters never reach the terminal; ids hold only letters, digits and '-'; UTF-8 names survive");

  HueRgb first = hueCommandForLight(0, 255, 49, 36);
  HueRgb second = hueCommandForLight(1, 255, 49, 36);
  check("light_command_same", first.r == 255 && first.g == 49 && first.b == 36 && second.r == 255 &&
                                  second.g == 49 && second.b == 36,
        "every light gets the measured color for now");

  check("response_ok", hueResponseOk("{\"data\":[{\"rid\":\"x\",\"rtype\":\"light\"}],\"errors\":[]}"),
        "empty errors array is success");
  check("response_light_error",
        !hueResponseOk("{\"errors\":[{\"description\":\"device (light) is unreachable\"}]}"),
        "a non-empty errors array is a per-light error");
  check("response_unparseable", !hueResponseOk("") && !hueResponseOk("<html>") && !hueResponseOk("{\"data\":[]}"),
        "empty, non-JSON, or no errors array is not success");
}

void hueRunSelfTest() {
  g_pass = 0;
  g_total = 0;
  testXy();
  testBody();
  testFade();
  testWifi();
  testMask();
  testLights();
  testDefaults();
  testParsers();
  Serial.printf("hue selftest: %d/%d passed\n", g_pass, g_total);
}
