#ifndef HUE_SETTINGS_H
#define HUE_SETTINGS_H

// Everything the Hue feature remembers across reboots: Wi-Fi login, the
// bridge's address and application key, and the lights to drive. Stored in
// flash (NVS namespace "hue"); never in the repo. The struct and the list
// operations are plain C++ (tested by "hue selftest"); load/save are in
// hue_settings.cpp.

#include <stddef.h>

#define HUE_MAX_LIGHTS 8

struct HueLight {
  char id[40];    // v2 light id (a UUID, 36 chars)
  char name[40];
};

struct HueSettings {
  char ssid[33];
  char pass[64];
  char bridgeIp[16];
  char appKey[64];
  int lightCount;
  HueLight lights[HUE_MAX_LIGHTS];
};

void hueSettingsClear(HueSettings* s);

// Appends a light. False (nothing changed) if the id is already in the list,
// the list is full, or the id does not fit. A name that is too long is cut.
bool hueSettingsAddLight(HueSettings* s, const char* id, const char* name);

// Removes the light at a 0-based index, shifting the rest down. False if out of range.
bool hueSettingsRemoveLight(HueSettings* s, int index);

// Fills any EMPTY field (network, password, bridge address, key) from the given
// build-time defaults; a field that already holds a value is kept. An empty or
// NULL default changes nothing, and a default that doesn't fit its field is
// ignored (a truncated password would only fail to join).
void hueApplyDefaults(HueSettings* s, const char* ssid, const char* pass, const char* ip, const char* key);

// Loads whatever is saved. With withDefaults (the default) it then fills
// still-empty fields from the optional private file src/hue_secrets.h
// (gitignored; copy hue_secrets.example.h) -- use that to *read* the effective
// settings. Code that edits and re-saves must pass false: otherwise the
// defaults get written into flash, where they would permanently shadow later
// changes to the private file.
void hueLoadSettings(HueSettings* out, bool withDefaults = true);

// Writes all settings. False if flash storage could not be opened or written.
bool hueSaveSettings(const HueSettings& s);

#endif
