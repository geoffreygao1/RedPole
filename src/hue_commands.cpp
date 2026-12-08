#include "hue_commands.h"

#include <WiFi.h>
#include <string.h>

#include "hue_logic.h"
#include "hue_settings.h"

#define WIFI_JOIN_WAIT_MS 15000

static const char* USAGE =
    "Hue setup: 'wifi', 'wifi <ssid> <password>', 'wifi clear', 'hue ip <addr>', 'hue status', "
    "'hue forget', 'hue selftest'.";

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
    Serial.println(hueSaveSettings(s) ? "Forgot the saved Wi-Fi login (private defaults, if any, apply again)."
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
  Serial.println(hueSaveSettings(s) ? "Saved the bridge address." : "Could not save to flash.");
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
  Serial.println(hueSaveSettings(s) ? "Cleared the bridge key and the light list (Wi-Fi kept)."
                                    : "Could not save to flash.");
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
