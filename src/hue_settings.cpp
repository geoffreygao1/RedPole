#include "hue_settings.h"

#include <Preferences.h>
#include <stdio.h>
#include <string.h>

// Optional private defaults. src/hue_secrets.h is gitignored; without it the
// defaults are empty and everything comes from flash (set over serial).
#if __has_include("hue_secrets.h")
#include "hue_secrets.h"
#endif
#ifndef HUE_DEFAULT_WIFI_SSID
#define HUE_DEFAULT_WIFI_SSID ""
#endif
#ifndef HUE_DEFAULT_WIFI_PASS
#define HUE_DEFAULT_WIFI_PASS ""
#endif
#ifndef HUE_DEFAULT_BRIDGE_IP
#define HUE_DEFAULT_BRIDGE_IP ""
#endif
#ifndef HUE_DEFAULT_APP_KEY
#define HUE_DEFAULT_APP_KEY ""
#endif

static const char* PREFS_NAMESPACE = "hue";

static void fillIfEmpty(char* dst, size_t cap, const char* src) {
  if (dst[0] == '\0' && src != NULL && src[0] != '\0' && strlen(src) < cap) {
    strcpy(dst, src);
  }
}

void hueApplyDefaults(HueSettings* s, const char* ssid, const char* pass, const char* ip, const char* key) {
  fillIfEmpty(s->ssid, sizeof(s->ssid), ssid);
  fillIfEmpty(s->pass, sizeof(s->pass), pass);
  fillIfEmpty(s->bridgeIp, sizeof(s->bridgeIp), ip);
  fillIfEmpty(s->appKey, sizeof(s->appKey), key);
}

void hueSettingsClear(HueSettings* s) {
  memset(s, 0, sizeof(*s));
}

bool hueSettingsAddLight(HueSettings* s, const char* id, const char* name) {
  if (s->lightCount >= HUE_MAX_LIGHTS || strlen(id) >= sizeof(s->lights[0].id)) {
    return false;
  }
  for (int i = 0; i < s->lightCount; i++) {
    if (strcmp(s->lights[i].id, id) == 0) {
      return false;
    }
  }
  HueLight& light = s->lights[s->lightCount];
  strcpy(light.id, id);
  strncpy(light.name, name, sizeof(light.name) - 1);
  light.name[sizeof(light.name) - 1] = '\0';
  s->lightCount++;
  return true;
}

bool hueSettingsRemoveLight(HueSettings* s, int index) {
  if (index < 0 || index >= s->lightCount) {
    return false;
  }
  for (int i = index; i < s->lightCount - 1; i++) {
    s->lights[i] = s->lights[i + 1];
  }
  memset(&s->lights[s->lightCount - 1], 0, sizeof(HueLight));
  s->lightCount--;
  return true;
}

void hueLoadSettings(HueSettings* out, bool withDefaults) {
  hueSettingsClear(out);
  Preferences prefs;
  // begin() fails when nothing was ever saved (the namespace doesn't exist yet);
  // that just means every field is empty and the defaults below apply.
  if (prefs.begin(PREFS_NAMESPACE, true)) {
    prefs.getString("ssid", out->ssid, sizeof(out->ssid));
    prefs.getString("pass", out->pass, sizeof(out->pass));
    prefs.getString("ip", out->bridgeIp, sizeof(out->bridgeIp));
    prefs.getString("key", out->appKey, sizeof(out->appKey));
    int count = prefs.getInt("count", 0);
    if (count < 0 || count > HUE_MAX_LIGHTS) {
      count = 0;
    }
    for (int i = 0; i < count; i++) {
      char key[12];
      snprintf(key, sizeof(key), "lid%d", i);
      prefs.getString(key, out->lights[i].id, sizeof(out->lights[i].id));
      snprintf(key, sizeof(key), "lname%d", i);
      prefs.getString(key, out->lights[i].name, sizeof(out->lights[i].name));
    }
    out->lightCount = count;
    prefs.end();
  }
  if (withDefaults) {
    hueApplyDefaults(out, HUE_DEFAULT_WIFI_SSID, HUE_DEFAULT_WIFI_PASS, HUE_DEFAULT_BRIDGE_IP,
                     HUE_DEFAULT_APP_KEY);
  }
}

bool hueSaveSettings(const HueSettings& s) {
  Preferences prefs;
  if (!prefs.begin(PREFS_NAMESPACE, false)) {
    return false;
  }
  bool ok = prefs.putString("ssid", s.ssid) == strlen(s.ssid) &&
            prefs.putString("pass", s.pass) == strlen(s.pass) &&
            prefs.putString("ip", s.bridgeIp) == strlen(s.bridgeIp) &&
            prefs.putString("key", s.appKey) == strlen(s.appKey) &&
            prefs.putInt("count", s.lightCount) > 0;
  for (int i = 0; i < HUE_MAX_LIGHTS; i++) {
    char idKey[12];
    char nameKey[12];
    snprintf(idKey, sizeof(idKey), "lid%d", i);
    snprintf(nameKey, sizeof(nameKey), "lname%d", i);
    if (i < s.lightCount) {
      ok = ok && prefs.putString(idKey, s.lights[i].id) == strlen(s.lights[i].id) &&
           prefs.putString(nameKey, s.lights[i].name) == strlen(s.lights[i].name);
    } else {
      // Drop entries left over from a longer list (only if present: removing a
      // missing key logs an error each time).
      if (prefs.isKey(idKey)) prefs.remove(idKey);
      if (prefs.isKey(nameKey)) prefs.remove(nameKey);
    }
  }
  prefs.end();
  return ok;
}
