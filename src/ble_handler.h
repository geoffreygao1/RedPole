#ifndef BLE_HANDLER_H
#define BLE_HANDLER_H

#include <Arduino.h>

// Call once from setup() before any other BLE function.
void initBle();

// Establishes (and leaves open) the persistent connection to the Hue bulb
// that every other Hue function in this file reuses, so the first real
// command doesn't pay a fresh BLE connect's ~1-2s handshake cost. Call once
// from setup(), after initBle(), so the link is already up by the time the
// button is first pressed.
void warmUpHueConnection(const char* addressStr);

// Actively scans for nearby BLE advertisers for durationSec seconds and
// prints each one's MAC address, name (if advertised), and RSSI over
// Serial -- this is purely a discovery tool, for identifying a target
// device's address (e.g. a Hue bulb) before writing connect/control code
// against it.
void scanForBleDevices(uint32_t durationSec);

// Connects to the device at addressStr (e.g. "eb:81:c5:e7:76:0a") -- reusing
// the persistent connection (see warmUpHueConnection()) if it's already up
// -- and prints every service UUID and characteristic (UUID +
// read/write/notify properties) it exposes over Serial. Purely a discovery
// tool for identifying which characteristic actually controls something
// (e.g. a Hue bulb's color) before writing to it -- Philips has never
// published this API, so it has to be found empirically per device.
void connectAndDiscoverServices(const char* addressStr);

// Turns a Hue bulb at addressStr on, sets its brightness to the app-standing
// 30% cap, and sets its color to the given RGB (converted to CIE xy
// chromaticity, the format Hue's BLE color characteristic expects) -- all
// over the persistent connection (see warmUpHueConnection()), so a typical
// call is just a few quick writes, not a fresh BLE connect. Targets the
// community-reverse-engineered Hue BLE control service
// (932c32bd-0000-47a2-835a-a8d455b859dd) -- unofficial, found via
// connectAndDiscoverServices() against this specific bulb. Confirmed
// working end-to-end (bulb visibly changes color/brightness) once initBle()
// enabled bonded/encrypted links -- see initBle()'s comment.
void setHueBulbColor(const char* addressStr, uint8_t r, uint8_t g, uint8_t b);

// Convenience wrapper for setHueBulbColor() using pure white -- used to sync
// the bulb with the physical illumination LED at the start of a capture.
void setHueBulbWhite(const char* addressStr);

// Gradually interpolates the bulb's color in xy (CIE chromaticity) space,
// over roughly durationMs milliseconds, from white to the given RGB -- used
// right after a capture to reflect the measured finger color without a
// jarring instant jump. Assumes the bulb is already on and white (e.g. via
// a prior setHueBulbWhite() call); does not touch power or brightness.
void fadeHueBulbToColor(const char* addressStr, uint8_t r, uint8_t g, uint8_t b, uint32_t durationMs);

// Writes a Hue bulb's power characteristic (on=true -> 0x01, on=false ->
// 0x00) over the persistent connection. Useful on its own as an
// unambiguous on/off sanity check before trusting color writes. Confirmed
// working (bulb visibly turns off/on).
void setHueBulbPower(const char* addressStr, bool on);

// Writes a 6-byte structured command "01 01 01 02 01 <brightness>" to
// characteristic 932c32bd-0007-... -- confirmed working (bulb visibly dims)
// against this bulb once bonding was enabled. brightness is 1-254 (Hue's
// own scale, not 0-255). setHueBulbColor()/setHueBulbWhite() already apply
// the app's standing 30% brightness automatically; call this directly only
// to test other levels.
void setHueBulbBrightness(const char* addressStr, uint8_t brightness);

#endif
