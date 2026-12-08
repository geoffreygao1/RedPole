#include "hue_bridge.h"

#include "hue_logic.h"

#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

static HueSettings g_settings;
static WiFiClientSecure g_client;
static HTTPClient g_http;

static bool g_inBackoff = false;
static unsigned long g_backoffStart = 0;
static bool g_reasonShown = false;  // the "why nothing was sent" line, once per pause

void hueReloadSettings() {
  hueLoadSettings(&g_settings);
  // Settings just changed (a new address, a re-pair...): whatever failed
  // before may work now, so don't make the user wait out the pause.
  g_inBackoff = false;
  g_reasonShown = false;
}

const HueSettings& hueSettings() {
  return g_settings;
}

bool hueWifiUp() {
  return WiFi.status() == WL_CONNECTED;
}

void initHueBridge() {
  hueReloadSettings();
  g_client.setInsecure();
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  if (g_settings.ssid[0] != '\0') {
    WiFi.begin(g_settings.ssid, g_settings.pass);
  }
}

int hueRequest(const char* method, const char* path, const char* body, String* responseOut,
               bool useKey) {
  if (!hueWifiUp() || g_settings.bridgeIp[0] == '\0') {
    return -1;
  }
  unsigned long started = millis();
  String url = String("https://") + g_settings.bridgeIp + path;

  g_http.setReuse(true);  // keep the TLS connection open between requests
  g_http.setConnectTimeout(HUE_REQUEST_TIMEOUT_MS);
  g_http.setTimeout(HUE_REQUEST_TIMEOUT_MS);
  int status = -1;
  if (g_http.begin(g_client, url)) {
    g_http.addHeader("Content-Type", "application/json");
    if (useKey && g_settings.appKey[0] != '\0') {
      g_http.addHeader("hue-application-key", g_settings.appKey);
    }
    status = g_http.sendRequest(method, (uint8_t*)body, body ? strlen(body) : 0);
    if (status > 0 && responseOut != nullptr) {
      *responseOut = g_http.getString();
    }
    g_http.end();
  }
  if (status <= 0) {
    status = -1;
  }
  Serial.printf("[hue] %s %s -> %d in %lu ms\n", method, path, status, millis() - started);
  return status;
}

// ---- controlling the saved lights -------------------------------------------

static bool inBackoff() {
  if (g_inBackoff && millis() - g_backoffStart >= HUE_BACKOFF_MS) {
    g_inBackoff = false;
  }
  return g_inBackoff;
}

static void startBackoff() {
  g_inBackoff = true;
  g_backoffStart = millis();
  g_reasonShown = false;
}

// Why the bridge can't be used now, or NULL if it can.
static const char* notReadyReason() {
  if (!hueWifiUp()) return "Wi-Fi is down";
  if (g_settings.appKey[0] == '\0') return "not paired ('hue pair')";
  if (g_settings.lightCount == 0) return "no lights saved ('hue add')";
  if (inBackoff()) return "pausing after a failure";
  return nullptr;
}

bool hueBridgeReady() {
  return notReadyReason() == nullptr;
}

// True if the bridge can be used; otherwise prints why, at most once per pause.
static bool beginBurst(const char* what) {
  const char* reason = notReadyReason();
  if (reason == nullptr) {
    g_reasonShown = false;
    return true;
  }
  if (!g_reasonShown) {
    Serial.printf("[hue] %s skipped: %s\n", what, reason);
    g_reasonShown = true;
  }
  return false;
}

static HueState colorState(HueRgb rgb, int32_t durationMs) {
  HueState state = {};
  state.hasColor = true;
  hueRgbToXy(rgb.r, rgb.g, rgb.b, &state.x, &state.y);
  state.hasBrightness = true;
  state.brightnessPercent = HUE_BRIGHTNESS_PERCENT;
  state.on = 1;
  state.durationMs = durationMs;
  return state;
}

// One PUT to saved light i. False on a network failure (the pause is started
// and the caller must drop the rest of its burst); a per-light error is only logged.
static bool putLight(int i, const char* what, const HueState& state) {
  char body[160];
  char path[96];
  if (hueBuildStateBody(state, body, sizeof(body)) < 0) {
    return true;
  }
  snprintf(path, sizeof(path), "/clip/v2/resource/light/%s", g_settings.lights[i].id);
  String response;
  int status = hueRequest("PUT", path, body, &response);
  if (status < 200 || status >= 300) {
    Serial.printf("[hue] %s failed on light %d (HTTP %d); pausing %d s\n", what, i + 1, status,
                  HUE_BACKOFF_MS / 1000);
    startBackoff();
    return false;
  }
  if (!hueResponseOk(response.c_str())) {
    Serial.printf("[hue] %s: light %d ('%s') reported an error\n", what, i + 1, g_settings.lights[i].name);
  }
  return true;
}

// One instant PUT per saved light: a color (withColor) or off.
static void sendBurst(const char* what, bool withColor, uint8_t r, uint8_t g, uint8_t b,
                      int32_t durationMs = 0) {
  hueCancelFade();
  if (!beginBurst(what)) {
    return;
  }
  for (int i = 0; i < g_settings.lightCount; i++) {
    HueState state = {};
    if (withColor) {
      state = colorState(hueCommandForLight(i, r, g, b), durationMs);
    } else {
      state.on = 0;
    }
    if (!putLight(i, what, state)) {
      return;  // the rest of the burst would only time out too
    }
  }
}

void hueSetWhite() {
  sendBurst("white", true, 255, 255, 255, HUE_WHITE_FADE_MS);  // blends in, doesn't jump
}

void hueSetColor(uint8_t r, uint8_t g, uint8_t b) {
  sendBurst("color", true, r, g, b);
}

void hueSetOff() {
  sendBurst("off", false, 0, 0, 0);
}

// ---- fading ------------------------------------------------------------------

// What a light still needs after leg 1 of a two-leg fade.
struct PendingLeg2 {
  bool needed;
  HueRgb target;
  uint32_t durationMs;
};
static bool g_fadePending = false;
static unsigned long g_leg2At = 0;  // millis() when leg 2 is due
static PendingLeg2 g_leg2[HUE_MAX_LIGHTS];

void hueCancelFade() {
  g_fadePending = false;
}

void hueFadeTo(uint8_t r, uint8_t g, uint8_t b, uint32_t totalMs) {
  hueCancelFade();
  if (!beginBurst("fade")) {
    return;
  }
  unsigned long burstStart = millis();
  uint32_t leg1Ms = 0;
  bool anyLeg2 = false;
  for (int i = 0; i < g_settings.lightCount; i++) {
    HueRgb target = hueCommandForLight(i, r, g, b);
    HueFadePlan plan = huePlanFade(target.r, target.g, target.b, totalMs);
    HueRgb first = plan.twoLegs ? HueRgb{HUE_WAYPOINT_R, HUE_WAYPOINT_G, HUE_WAYPOINT_B} : target;
    g_leg2[i] = {plan.twoLegs, target, plan.leg2Ms};
    if (plan.twoLegs) {
      leg1Ms = plan.leg1Ms;
      anyLeg2 = true;
    }
    if (!putLight(i, "fade", colorState(first, (int32_t)plan.leg1Ms))) {
      return;  // pause started; no second leg
    }
  }
  if (anyLeg2) {
    // Counted from the start of the burst, so each light's second leg lands
    // about when its first one ends.
    g_leg2At = burstStart + leg1Ms;
    g_fadePending = true;
  }
}

void hueBridgeTick() {
  if (!g_fadePending || (long)(millis() - g_leg2At) < 0) {
    return;
  }
  g_fadePending = false;
  if (!beginBurst("fade leg 2")) {
    return;
  }
  for (int i = 0; i < g_settings.lightCount; i++) {
    if (g_leg2[i].needed && !putLight(i, "fade leg 2", colorState(g_leg2[i].target, (int32_t)g_leg2[i].durationMs))) {
      return;
    }
  }
}

bool hueDiscoverBridge(char* ipOut, size_t cap) {
  if (!hueWifiUp() || !MDNS.begin("redpole")) {
    return false;
  }
  int found = MDNS.queryService("hue", "tcp");
  if (found <= 0) {
    return false;
  }
  snprintf(ipOut, cap, "%s", MDNS.IP(0).toString().c_str());
  return true;
}
