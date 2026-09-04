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

#endif
