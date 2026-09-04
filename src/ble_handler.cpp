#include "ble_handler.h"
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <BLEClient.h>
#include <BLERemoteService.h>
#include <BLERemoteCharacteristic.h>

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

void connectAndDiscoverServices(const char* addressStr) {
    Serial.printf("Connecting to %s...\n", addressStr);

    BLEClient* client = BLEDevice::createClient();
    BLEAddress address(addressStr);

    // The top two bits of this address's first byte (0xEB = 0b111010xx)
    // indicate a random static address, not public -- connect() defaults
    // to BLE_ADDR_TYPE_PUBLIC, which silently hangs against a random-type
    // peer instead of failing fast. Confirmed via hardware: omitting this
    // caused the connect call to hang indefinitely with no error.
    if (!client->connect(address, BLE_ADDR_TYPE_RANDOM)) {
        Serial.println("Connect failed.");
        return;
    }
    Serial.println("Connected. Discovering services...");

    std::map<std::string, BLERemoteService*>* services = client->getServices();
    Serial.printf("Found %d service(s):\n", (int)services->size());

    for (auto& servicePair : *services) {
        BLERemoteService* service = servicePair.second;
        Serial.printf("Service: %s\n", service->getUUID().toString().c_str());

        std::map<std::string, BLERemoteCharacteristic*>* chars = service->getCharacteristics();
        for (auto& charPair : *chars) {
            BLERemoteCharacteristic* ch = charPair.second;
            Serial.printf(
                "  Characteristic: %s  read=%d write=%d writeNoResp=%d notify=%d\n",
                ch->getUUID().toString().c_str(),
                ch->canRead(), ch->canWrite(), ch->canWriteNoResponse(), ch->canNotify());
        }
    }

    client->disconnect();
    Serial.println("Disconnected.");
}
