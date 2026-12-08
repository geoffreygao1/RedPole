#include "hue_commands.h"

#include <WiFi.h>
#include <string.h>

#include "hue_bridge.h"
#include "hue_logic.h"
#include "hue_settings.h"

#define WIFI_JOIN_WAIT_MS 15000

static const char* USAGE =
    "Hue setup: 'wifi', 'wifi <ssid> <password>', 'wifi clear', 'hue ip <addr>', 'hue pair', "
    "'hue lights', 'hue add <n>', 'hue remove <n>', 'hue status', 'hue forget', 'hue selftest'.";

static void joinWifi(const HueSettings& s) {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.disconnect();
  WiFi.begin(s.ssid, s.pass);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < WIFI_JOIN_WAIT_MS) {
    delay(250);
  }
  wl_status_t status = WiFi.status();
  if (status == WL_CONNECTED) {
    Serial.printf("Connected. IP %s\n", WiFi.localIP().toString().c_str());
    return;
  }
  const char* why = status == WL_NO_SSID_AVAIL   ? "network not found (out of range, or 5 GHz only)"
                    : status == WL_CONNECT_FAILED ? "connection refused (usually a wrong password)"
                    : status == WL_CONNECTION_LOST ? "connection lost"
                                                   : "timed out";
  Serial.printf("Could not join '%s': %s (status %d). Check the login; 'wifi <ssid> <password>' "
                "saves a new one, 'wifi clear' forgets the saved one.\n",
                s.ssid, why, (int)status);
}

// "wifi" alone joins with the login already known to the board (saved over
// serial, or the private defaults in src/hue_secrets.h); "wifi <ssid>
// <password>" saves a new login first; "wifi clear" forgets the saved login.
static void cmdWifi(const String& rest) {
  String trimmed = rest;
  trimmed.trim();

  if (trimmed.length() == 0) {
    HueSettings effective;
    hueLoadSettings(&effective);  // saved values, plus the private defaults
    if (effective.ssid[0] == '\0') {
      Serial.println("No Wi-Fi login known. Usage: wifi <ssid> <password>");
      return;
    }
    Serial.printf("Joining '%s' with the saved/default login (up to %d s)...\n", effective.ssid,
                  WIFI_JOIN_WAIT_MS / 1000);
    joinWifi(effective);
    return;
  }

  // Editing: start from what is actually saved, never from the defaults, or
  // the defaults would be written into flash and shadow the private file.
  HueSettings s;
  hueLoadSettings(&s, false);
  if (trimmed.equalsIgnoreCase("clear")) {
    s.ssid[0] = '\0';
    s.pass[0] = '\0';
    bool saved = hueSaveSettings(s);
    hueReloadSettings();
    Serial.println(saved ? "Forgot the saved Wi-Fi login (private defaults, if any, apply again)."
                         : "Could not save to flash.");
    return;
  }
  if (!hueParseWifiLine(rest.c_str(), s.ssid, sizeof(s.ssid), s.pass, sizeof(s.pass))) {
    Serial.println("Usage: wifi <ssid> <password>   (SSID up to 32 characters, password up to 63; "
                   "the password may contain spaces). 'wifi' alone joins with the saved login.");
    return;
  }
  if (!hueSaveSettings(s)) {
    Serial.println("Could not save the Wi-Fi settings to flash.");
    return;
  }
  hueReloadSettings();
  Serial.printf("Saved Wi-Fi network '%s'. Joining (up to %d s)...\n", s.ssid, WIFI_JOIN_WAIT_MS / 1000);
  joinWifi(s);
}

static void cmdIp(const String& arg) {
  IPAddress ip;
  if (!ip.fromString(arg)) {
    Serial.println("Usage: hue ip <address>   e.g. hue ip 192.168.0.100");
    return;
  }
  HueSettings s;
  hueLoadSettings(&s, false);  // saved values only (see cmdWifi)
  snprintf(s.bridgeIp, sizeof(s.bridgeIp), "%s", ip.toString().c_str());
  bool saved = hueSaveSettings(s);
  hueReloadSettings();
  Serial.println(saved ? "Saved the bridge address." : "Could not save to flash.");
}

static void cmdStatus() {
  HueSettings s;
  hueLoadSettings(&s);
  char masked[16];

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("Wi-Fi: connected, IP %s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("Wi-Fi: not connected");
  }
  Serial.printf("  network: %s\n", s.ssid[0] ? s.ssid : "(not set)");
  hueMaskSecret(s.pass, masked, sizeof(masked));
  Serial.printf("  password: %s\n", masked);
  Serial.printf("Bridge: %s\n", s.bridgeIp[0] ? s.bridgeIp : "(address not set)");
  hueMaskSecret(s.appKey, masked, sizeof(masked));
  Serial.printf("  key: %s\n", masked);
  Serial.printf("Lights: %d saved\n", s.lightCount);
  for (int i = 0; i < s.lightCount; i++) {
    Serial.printf("  %d. %s  id=%s\n", i + 1, s.lights[i].name, s.lights[i].id);
  }
  Serial.printf("Free heap: %u bytes (lowest since boot %u)\n", (unsigned)ESP.getFreeHeap(),
                (unsigned)ESP.getMinFreeHeap());
}

static void cmdForget() {
  HueSettings s;
  hueLoadSettings(&s, false);  // saved values only (see cmdWifi)
  s.appKey[0] = '\0';
  s.lightCount = 0;
  memset(s.lights, 0, sizeof(s.lights));
  bool saved = hueSaveSettings(s);
  hueReloadSettings();
  Serial.println(saved ? "Cleared the bridge key and the light list (Wi-Fi kept)."
                       : "Could not save to flash.");
}

// ---- bridge commands: pair, lights, add, remove -----------------------------

#define PAIR_WAIT_MS 60000
#define PAIR_POLL_MS 2000
#define LISTING_MAX 16

static HueListedLight g_listing[LISTING_MAX];  // the last 'hue lights' answer, for 'hue add'
static int g_listingCount = 0;

static void cmdPair() {
  if (!hueWifiUp()) {
    Serial.println("Not on Wi-Fi yet: run 'wifi' first.");
    return;
  }
  if (hueSettings().bridgeIp[0] == '\0') {
    char ip[16];
    Serial.println("No bridge address saved; looking for one on the network (mDNS)...");
    if (!hueDiscoverBridge(ip, sizeof(ip))) {
      Serial.println("No bridge answered. Run 'hue ip <address>' with its address, then 'hue pair'.");
      return;
    }
    Serial.printf("Found a bridge at %s.\n", ip);
    HueSettings s;
    hueLoadSettings(&s, false);
    snprintf(s.bridgeIp, sizeof(s.bridgeIp), "%s", ip);
    hueSaveSettings(s);
    hueReloadSettings();
  }

  Serial.printf("Press the round link button on the bridge at %s now (waiting up to %d s)...\n",
                hueSettings().bridgeIp, PAIR_WAIT_MS / 1000);
  unsigned long start = millis();
  while (millis() - start < PAIR_WAIT_MS) {
    String response;
    int status = hueRequest("POST", "/api", "{\"devicetype\":\"redpole#esp32\",\"generateclientkey\":true}",
                            &response, false);
    if (status < 0) {
      Serial.println("No answer from the bridge: check its address ('hue ip ...') and the Wi-Fi.");
      return;
    }
    char key[64];
    HuePairResult result = hueParsePairResponse(response.c_str(), key, sizeof(key));
    if (result == HUE_PAIR_OK) {
      HueSettings s;
      hueLoadSettings(&s, false);
      snprintf(s.appKey, sizeof(s.appKey), "%s", key);
      bool saved = hueSaveSettings(s);
      hueReloadSettings();
      Serial.println(saved ? "Paired. The key is saved on the board. Next: 'hue lights'."
                           : "Paired, but the key could not be saved to flash.");
      return;
    }
    if (result == HUE_PAIR_ERROR) {
      // Not the raw answer: when it is an oversized *success*, it holds the new key.
      Serial.printf("The bridge's answer to pairing wasn't usable (HTTP %d).\n", status);
      return;
    }
    delay(PAIR_POLL_MS);  // link button not pressed yet
  }
  Serial.println("Pairing timed out: the link button wasn't pressed in time. Run 'hue pair' again.");
}

// Fetches the bridge's light list into g_listing. False (after printing why) on failure.
static bool fetchListing() {
  if (hueSettings().appKey[0] == '\0') {
    Serial.println("Not paired yet: run 'hue pair' first.");
    return false;
  }
  String response;
  int status = hueRequest("GET", "/clip/v2/resource/light", nullptr, &response);
  if (status != 200) {
    Serial.printf("Could not list lights (HTTP %d).\n", status);
    return false;
  }
  int n = hueParseLights(response.c_str(), g_listing, LISTING_MAX);
  if (n < 0) {
    Serial.println("The bridge's answer wasn't a light list.");
    return false;
  }
  g_listingCount = n;
  return true;
}

static void cmdLights() {
  if (!fetchListing()) {
    return;
  }
  if (g_listingCount == 0) {
    Serial.println("The bridge reports no lights. Add the bulbs in the Hue app first.");
    return;
  }
  for (int i = 0; i < g_listingCount; i++) {
    bool saved = false;
    for (int j = 0; j < hueSettings().lightCount; j++) {
      saved = saved || strcmp(hueSettings().lights[j].id, g_listing[i].id) == 0;
    }
    char brightness[12] = "n/a";
    if (g_listing[i].brightness >= 0) {
      snprintf(brightness, sizeof(brightness), "%.0f%%", g_listing[i].brightness);
    }
    Serial.printf("%c %d. %s  id=%s  on=%s  brightness=%s\n", saved ? '*' : ' ', i + 1, g_listing[i].name,
                  g_listing[i].id, g_listing[i].on ? "yes" : "no", brightness);
  }
  Serial.println("(* = saved; add one with 'hue add <n>')");
}

static void cmdAdd(const String& arg) {
  int n = arg.toInt();
  if (g_listingCount == 0 && !fetchListing()) {
    return;
  }
  if (n < 1 || n > g_listingCount) {
    Serial.printf("Usage: hue add <n>   with n from 1 to %d (see 'hue lights')\n", g_listingCount);
    return;
  }
  const HueListedLight& light = g_listing[n - 1];
  HueSettings s;
  hueLoadSettings(&s, false);
  for (int i = 0; i < s.lightCount; i++) {
    if (strcmp(s.lights[i].id, light.id) == 0) {
      Serial.printf("'%s' is already saved.\n", light.name);
      return;
    }
  }
  if (!hueSettingsAddLight(&s, light.id, light.name)) {
    Serial.printf("The list is full (%d lights); remove one first.\n", HUE_MAX_LIGHTS);
    return;
  }
  bool saved = hueSaveSettings(s);
  hueReloadSettings();
  Serial.println(saved ? "Added." : "Could not save to flash.");
}

static void cmdRemove(const String& arg) {
  int n = arg.toInt();
  HueSettings s;
  hueLoadSettings(&s, false);
  if (n < 1 || !hueSettingsRemoveLight(&s, n - 1)) {
    Serial.printf("Usage: hue remove <n>   with n from 1 to %d (see 'hue status')\n", s.lightCount);
    return;
  }
  bool saved = hueSaveSettings(s);
  hueReloadSettings();
  Serial.println(saved ? "Removed." : "Could not save to flash.");
}

bool handleHueCommand(const String& originalLine) {
  String lower = originalLine;
  lower.toLowerCase();

  if (lower == "wifi" || lower.startsWith("wifi ")) {
    cmdWifi(originalLine.length() > 5 ? originalLine.substring(5) : String(""));
    return true;
  }
  if (lower == "hue" || lower.startsWith("hue ")) {
    String rest = originalLine.length() > 4 ? originalLine.substring(4) : String("");
    rest.trim();
    String restLower = rest;
    restLower.toLowerCase();
    if (restLower == "status") {
      cmdStatus();
    } else if (restLower == "forget") {
      cmdForget();
    } else if (restLower == "selftest") {
      hueRunSelfTest();
    } else if (restLower == "pair") {
      cmdPair();
    } else if (restLower == "lights") {
      cmdLights();
    } else if (restLower == "add" || restLower.startsWith("add ")) {
      String arg = rest.length() > 3 ? rest.substring(3) : String("");
      arg.trim();
      cmdAdd(arg);
    } else if (restLower == "remove" || restLower.startsWith("remove ")) {
      String arg = rest.length() > 6 ? rest.substring(6) : String("");
      arg.trim();
      cmdRemove(arg);
    } else if (restLower == "ip" || restLower.startsWith("ip ")) {
      String arg = rest.length() > 2 ? rest.substring(2) : String("");
      arg.trim();
      cmdIp(arg);
    } else {
      Serial.println(USAGE);
    }
    return true;
  }
  return false;
}
