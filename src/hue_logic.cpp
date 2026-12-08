#include "hue_logic.h"

#include <ArduinoJson.h>
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void hueRgbToXy(uint8_t r8, uint8_t g8, uint8_t b8, float* xOut, float* yOut) {
  float r = r8 / 255.0f;
  float g = g8 / 255.0f;
  float b = b8 / 255.0f;

  r = (r > 0.04045f) ? powf((r + 0.055f) / 1.055f, 2.4f) : (r / 12.92f);
  g = (g > 0.04045f) ? powf((g + 0.055f) / 1.055f, 2.4f) : (g / 12.92f);
  b = (b > 0.04045f) ? powf((b + 0.055f) / 1.055f, 2.4f) : (b / 12.92f);

  float X = r * 0.649926f + g * 0.103455f + b * 0.197109f;
  float Y = r * 0.234327f + g * 0.743075f + b * 0.022598f;
  float Z = g * 0.053077f + b * 1.035763f;

  float sum = X + Y + Z;
  if (sum <= 0.0f) {
    *xOut = 0.0f;
    *yOut = 0.0f;
    return;
  }
  *xOut = X / sum;
  *yOut = Y / sum;
}

// Appends formatted text at out[*len]; false if it would not fit.
static bool appendf(char* out, size_t cap, size_t* len, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  int n = vsnprintf(out + *len, cap - *len, fmt, args);
  va_end(args);
  if (n < 0 || (size_t)n >= cap - *len) {
    return false;
  }
  *len += (size_t)n;
  return true;
}

int hueBuildStateBody(const HueState& s, char* out, size_t cap) {
  if (!s.hasColor && !s.hasBrightness && s.on < 0 && s.durationMs < 0) {
    return -1;
  }
  size_t len = 0;
  bool first = true;
  if (cap == 0 || !appendf(out, cap, &len, "{")) {
    return -1;
  }
  if (s.hasColor) {
    if (!appendf(out, cap, &len, "\"color\":{\"xy\":{\"x\":%.4f,\"y\":%.4f}}", s.x, s.y)) return -1;
    first = false;
  }
  if (s.hasBrightness) {
    if (!appendf(out, cap, &len, "%s\"dimming\":{\"brightness\":%.1f}", first ? "" : ",",
                 s.brightnessPercent)) return -1;
    first = false;
  }
  if (s.on >= 0) {
    if (!appendf(out, cap, &len, "%s\"on\":{\"on\":%s}", first ? "" : ",", s.on ? "true" : "false")) return -1;
    first = false;
  }
  if (s.durationMs >= 0) {
    if (!appendf(out, cap, &len, "%s\"dynamics\":{\"duration\":%ld}", first ? "" : ",",
                 (long)s.durationMs)) return -1;
  }
  if (!appendf(out, cap, &len, "}")) {
    return -1;
  }
  return (int)len;
}

// Extra distance from white the target must have, beyond the waypoint's, before
// a two-leg fade is worth it. Keeps targets near the waypoint to one request.
#define HUE_TWO_LEG_MARGIN 0.02f

HueFadePlan huePlanFade(uint8_t r, uint8_t g, uint8_t b, uint32_t totalMs) {
  float wx, wy, px, py, tx, ty;
  hueRgbToXy(255, 255, 255, &wx, &wy);
  hueRgbToXy(HUE_WAYPOINT_R, HUE_WAYPOINT_G, HUE_WAYPOINT_B, &px, &py);
  hueRgbToXy(r, g, b, &tx, &ty);

  HueFadePlan plan;
  plan.targetR = r;
  plan.targetG = g;
  plan.targetB = b;
  plan.twoLegs = hypotf(tx - wx, ty - wy) > hypotf(px - wx, py - wy) + HUE_TWO_LEG_MARGIN;
  if (plan.twoLegs) {
    plan.leg1Ms = totalMs / 2;
    plan.leg2Ms = totalMs - plan.leg1Ms;
  } else {
    plan.leg1Ms = totalMs;
    plan.leg2Ms = 0;
  }
  return plan;
}

bool hueParseWifiLine(const char* rest, char* ssid, size_t ssidCap, char* pass, size_t passCap) {
  const char* p = rest;
  while (*p && isspace((unsigned char)*p)) p++;

  const char* ssidStart = p;
  while (*p && !isspace((unsigned char)*p)) p++;
  size_t ssidLen = (size_t)(p - ssidStart);
  if (ssidLen == 0 || ssidLen >= ssidCap) {
    return false;
  }

  while (*p && isspace((unsigned char)*p)) p++;
  const char* passStart = p;
  const char* passEnd = p + strlen(p);
  while (passEnd > passStart && isspace((unsigned char)passEnd[-1])) passEnd--;
  size_t passLen = (size_t)(passEnd - passStart);
  if (passLen == 0 || passLen >= passCap) {
    return false;
  }

  memcpy(ssid, ssidStart, ssidLen);
  ssid[ssidLen] = '\0';
  memcpy(pass, passStart, passLen);
  pass[passLen] = '\0';
  return true;
}

void hueMaskSecret(const char* secret, char* out, size_t cap) {
  // Never echo any part of the secret, not even its length: terminal output
  // like `hue status` gets pasted into chats and screenshots.
  snprintf(out, cap, secret[0] ? "(set)" : "(not set)");
}

HuePairResult hueParsePairResponse(const char* json, char* keyOut, size_t keyCap) {
  JsonDocument doc;
  if (deserializeJson(doc, json) != DeserializationError::Ok || !doc.is<JsonArray>() ||
      doc.as<JsonArray>().size() == 0) {
    return HUE_PAIR_ERROR;
  }
  JsonObject first = doc[0];
  const char* username = first["success"]["username"];
  if (username != nullptr) {
    if (strlen(username) >= keyCap) {
      return HUE_PAIR_ERROR;
    }
    strcpy(keyOut, username);
    return HUE_PAIR_OK;
  }
  return first["error"]["type"].as<int>() == 101 ? HUE_PAIR_LINK_BUTTON : HUE_PAIR_ERROR;
}

HueRgb hueCommandForLight(int lightIndex, uint8_t r, uint8_t g, uint8_t b) {
  (void)lightIndex;  // identity for now; per-light differences go here
  HueRgb rgb = {r, g, b};
  return rgb;
}

bool hueResponseOk(const char* json) {
  JsonDocument filter;
  filter["errors"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, json, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
    return false;
  }
  return doc["errors"].is<JsonArray>() && doc["errors"].as<JsonArray>().size() == 0;
}

// Copies src to dst (size cap), replacing control characters with '?'. With
// idOnly, anything but letters, digits and '-' is replaced.
static void copySanitized(char* dst, size_t cap, const char* src, bool idOnly) {
  size_t i = 0;
  for (; src[i] != '\0' && i + 1 < cap; i++) {
    unsigned char c = (unsigned char)src[i];
    bool ok = idOnly ? (isalnum(c) || c == '-') : (c >= 0x20 && c != 0x7f);
    dst[i] = ok ? (char)c : '?';
  }
  dst[i] = '\0';
}

int hueParseLights(const char* json, HueListedLight* out, int maxLights) {
  // Keep only the fields we use; a full light object is over a kilobyte.
  JsonDocument filter;
  filter["data"][0]["id"] = true;
  filter["data"][0]["metadata"]["name"] = true;
  filter["data"][0]["on"]["on"] = true;
  filter["data"][0]["dimming"]["brightness"] = true;

  JsonDocument doc;
  if (deserializeJson(doc, json, DeserializationOption::Filter(filter)) != DeserializationError::Ok ||
      !doc["data"].is<JsonArray>()) {
    return -1;
  }
  int count = 0;
  for (JsonObject light : doc["data"].as<JsonArray>()) {
    if (count >= maxLights) {
      break;
    }
    HueListedLight& dst = out[count++];
    copySanitized(dst.id, sizeof(dst.id), light["id"] | "", true);
    copySanitized(dst.name, sizeof(dst.name), light["metadata"]["name"] | "(unnamed)", false);
    dst.on = light["on"]["on"] | false;
    dst.brightness = light["dimming"]["brightness"] | -1.0f;
  }
  return count;
}
