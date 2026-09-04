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

#endif
