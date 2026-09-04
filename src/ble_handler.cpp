#include "ble_handler.h"
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>

void initBle() {
    BLEDevice::init("RedPole-Sensor");
}

void scanForBleDevices(uint32_t durationSec) {
    Serial.println("Scanning for BLE devices...");

    BLEScan* scan = BLEDevice::getScan();
    scan->setActiveScan(true);  // active scan requests the name, not just the address
    scan->setInterval(100);
    scan->setWindow(99);

    BLEScanResults results = scan->start(durationSec, false);

    int count = results.getCount();
    Serial.printf("Found %d device(s):\n", count);
    for (int i = 0; i < count; i++) {
        BLEAdvertisedDevice device = results.getDevice(i);
        Serial.printf(
            "  [%d] address=%s name=\"%s\" rssi=%d\n",
            i,
            device.getAddress().toString().c_str(),
            device.haveName() ? device.getName().c_str() : "(no name)",
            device.haveRSSI() ? device.getRSSI() : 0);
    }

    scan->clearResults();
}
