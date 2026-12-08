#include "hue_bridge.h"

#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

static HueSettings g_settings;
static WiFiClientSecure g_client;
static HTTPClient g_http;

void hueReloadSettings() {
  hueLoadSettings(&g_settings);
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
