// OPTIONAL private defaults for the Hue feature. To use them:
//   1. Copy this file to src/hue_secrets.h  (that file is gitignored: it holds
//      your Wi-Fi password and the bridge key, so never commit it).
//   2. Fill in the values you want. Leave any of them "" to skip it.
//   3. Rebuild and flash.
// A value saved on the board (set with the serial commands 'wifi ...' and
// 'hue ...') always wins; these only fill fields that are still empty. That
// means a fresh or erased board joins your network with no typing, and 'hue
// forget' cannot remove a key that is set here: edit this file instead.
// Values are ordinary C strings, so symbols are fine; escape only " and \.

#define HUE_DEFAULT_WIFI_SSID "your 2.4 GHz network name"
#define HUE_DEFAULT_WIFI_PASS "your Wi-Fi password"
#define HUE_DEFAULT_BRIDGE_IP "192.168.0.100"
#define HUE_DEFAULT_APP_KEY ""  // from 'hue pair' or tools/hue_bridge.py pair
