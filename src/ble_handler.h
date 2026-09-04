#ifndef BLE_HANDLER_H
#define BLE_HANDLER_H

#include <Arduino.h>

// Call once from setup() before any other BLE function.
void initBle();

// Actively scans for nearby BLE advertisers for durationSec seconds and
// prints each one's MAC address, name (if advertised), and RSSI over
// Serial -- this is purely a discovery tool, for identifying a target
// device's address (e.g. a Hue bulb) before writing connect/control code
// against it.
void scanForBleDevices(uint32_t durationSec);

// Connects to the device at addressStr (e.g. "eb:81:c5:e7:76:0a") and
// prints every service UUID and characteristic (UUID + read/write/notify
// properties) it exposes over Serial, then disconnects. Purely a discovery
// tool for identifying which characteristic actually controls something
// (e.g. a Hue bulb's color) before writing to it -- Philips has never
// published this API, so it has to be found empirically per device.
void connectAndDiscoverServices(const char* addressStr);

// Connects to a Hue bulb at addressStr, turns it on, and sets its color to
// the given RGB (converted to CIE xy chromaticity, the format Hue's BLE
// color characteristic expects), then disconnects. Targets the
// community-reverse-engineered Hue BLE control service
// (932c32bd-0000-47a2-835a-a8d455b859dd) -- unofficial, found via
// connectAndDiscoverServices() against this specific bulb. Confirmed
// working end-to-end (bulb visibly changes color) once initBle() enabled
// bonded/encrypted links -- see initBle()'s comment.
void setHueBulbColor(const char* addressStr, uint8_t r, uint8_t g, uint8_t b);

// Connects to a Hue bulb at addressStr and writes its power characteristic
// (on=true -> 0x01, on=false -> 0x00), then disconnects. Useful on its own
// as an unambiguous on/off sanity check before trusting color writes.
// Confirmed working (bulb visibly turns off/on).
void setHueBulbPower(const char* addressStr, bool on);

// Writes a 6-byte structured command "01 01 01 02 01 <brightness>" to
// characteristic 932c32bd-0007-... -- reported working against a Hue White
// A60 bulb via gatttool per a public forum thread. brightness is 1-254
// (Hue's own scale, not 0-255). Not yet empirically confirmed against this
// bulb (setHueBulbColor()/setHueBulbPower() above cover color and on/off,
// so this hasn't been re-tested since the bonding fix).
void setHueBulbBrightness(const char* addressStr, uint8_t brightness);

#endif
