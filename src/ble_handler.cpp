#include "ble_handler.h"
#include <NimBLEDevice.h>
#include <math.h>

// Community-reverse-engineered Hue BLE control service and characteristics
// (never officially published by Philips/Signify) -- confirmed present on
// this specific bulb via connectAndDiscoverServices().
#define HUE_SERVICE_UUID       "932c32bd-0000-47a2-835a-a8d455b859dd"
#define HUE_POWER_CHAR_UUID    "932c32bd-0002-47a2-835a-a8d455b859dd"  // confirmed working
#define HUE_COLOR_CHAR_UUID    "932c32bd-0005-47a2-835a-a8d455b859dd"  // confirmed working
// Reported (via a public forum thread using gatttool against a Hue White
// A60) to control brightness -- not yet re-tested against this bulb since
// the bonding fix below (power/color cover the confirmed cases so far).
#define HUE_CONTROL_CHAR_UUID  "932c32bd-0007-47a2-835a-a8d455b859dd"

// Standard "Wide RGB D65" RGB->CIE-xy conversion, as published in Philips'
// now-archived Hue developer documentation and mirrored across community
// Hue libraries (e.g. node-hue-api, hue-python-rgb-converter). Not gamut-
// corrected for this specific bulb's exact primaries, but close enough to
// verify the color characteristic empirically.
static void rgbToXy(uint8_t r8, uint8_t g8, uint8_t b8, float* xOut, float* yOut) {
    float r = r8 / 255.0f;
    float g = g8 / 255.0f;
    float b = b8 / 255.0f;

    r = (r > 0.04045f) ? powf((r + 0.055f) / 1.055f, 2.4f) : (r / 12.92f);
    g = (g > 0.04045f) ? powf((g + 0.055f) / 1.055f, 2.4f) : (g / 12.92f);
    b = (b > 0.04045f) ? powf((b + 0.055f) / 1.055f, 2.4f) : (b / 12.92f);

    float X = r * 0.649926f + g * 0.103455f + b * 0.197109f;
    float Y = r * 0.234327f + g * 0.743075f + b * 0.022598f;
    float Z = r * 0.000000f + g * 0.053077f + b * 1.035763f;

    float sum = X + Y + Z;
    if (sum <= 0.0f) {
        *xOut = 0.0f;
        *yOut = 0.0f;
        return;
    }
    *xOut = X / sum;
    *yOut = Y / sum;
}

void initBle() {
    NimBLEDevice::init("RedPole-Sensor");
    // Per a community writeup controlling this exact bulb type from an ESP32
    // (https://qiita.com/riafeed/items/d03b8ec431bcbda3bb45), the Hue BLE
    // service silently ignores writes over an unbonded/unencrypted link even
    // though the GATT write itself still ACKs -- which matches everything
    // observed so far (connect succeeds, writeValue reports success, bulb
    // never visibly reacts). This negotiates a bonded, encrypted link before
    // writes are attempted.
    //
    // NOTE: the writeup also calls setOwnAddrType(BLE_OWN_ADDR_RANDOM), but
    // that's about the ESP32's *own* GAP address (irrelevant here -- the
    // bulb's random address is already handled per-connection via
    // BLE_ADDR_RANDOM below), and this NimBLE-Arduino build has host-based
    // privacy compiled out, so that call left the stack with no usable
    // address at all (connect() failed immediately, lastErr=21/ENOADDR).
    // Leaving own-address-type at its default (public) instead.
    NimBLEDevice::setSecurityAuth(true, true, true);
}

void scanForBleDevices(uint32_t durationSec) {
    Serial.println("Scanning for BLE devices...");

    NimBLEScan* scan = NimBLEDevice::getScan();
    scan->setActiveScan(true);  // active scan requests the name, not just the address
    scan->setInterval(100);
    scan->setWindow(99);

    NimBLEScanResults results = scan->start(durationSec, false);

    int count = results.getCount();
    Serial.printf("Found %d device(s):\n", count);
    for (int i = 0; i < count; i++) {
        NimBLEAdvertisedDevice device = results.getDevice(i);
        Serial.printf(
            "  [%d] address=%s name=\"%s\" rssi=%d\n",
            i,
            device.getAddress().toString().c_str(),
            device.haveName() ? device.getName().c_str() : "(no name)",
            device.haveRSSI() ? device.getRSSI() : 0);
    }

    scan->clearResults();
}

// Connects to addressStr (assumed a random address -- true for every Hue
// bulb address seen so far, identifiable from the top two bits of the
// first address byte both times) and returns its Hue control service, or
// nullptr (having already disconnected/logged why) on any failure. Caller
// owns client and must call client->disconnect() once done, even on
// success.
static NimBLERemoteService* connectToHueService(NimBLEClient* client, const char* addressStr) {
    NimBLEAddress address(addressStr, BLE_ADDR_RANDOM);
    if (!client->connect(address)) {
        Serial.printf("Connect failed. lastErr=%d\n", client->getLastError());
        return nullptr;
    }
    Serial.println("Connected.");

    NimBLERemoteService* service = client->getService(HUE_SERVICE_UUID);
    if (!service) {
        Serial.println("Hue control service not found.");
        client->disconnect();
        return nullptr;
    }
    return service;
}

// Prints a characteristic's current value as hex bytes, prefixed with
// label -- used to check whether a write actually stuck at the GATT
// layer (a write reporting "success" only means the peripheral ACKed
// receiving the bytes, not that its application logic acted on them).
static void printCharValue(const char* label, NimBLERemoteCharacteristic* ch) {
    if (!ch || !ch->canRead()) {
        Serial.printf("%s: not readable\n", label);
        return;
    }
    std::string value = ch->readValue();
    Serial.printf("%s (%d bytes): ", label, (int)value.size());
    for (unsigned char c : value) {
        Serial.printf("%02X ", c);
    }
    Serial.println();
}

void connectAndDiscoverServices(const char* addressStr) {
    Serial.printf("Connecting to %s...\n", addressStr);

    NimBLEClient* client = NimBLEDevice::createClient();
    NimBLEAddress address(addressStr, BLE_ADDR_RANDOM);

    if (!client->connect(address)) {
        Serial.printf("Connect failed. lastErr=%d\n", client->getLastError());
        NimBLEDevice::deleteClient(client);
        return;
    }
    Serial.println("Connected. Discovering services...");

    std::vector<NimBLERemoteService*>* services = client->getServices(true);
    Serial.printf("Found %d service(s):\n", (int)services->size());

    for (NimBLERemoteService* service : *services) {
        Serial.printf("Service: %s\n", service->getUUID().toString().c_str());

        std::vector<NimBLERemoteCharacteristic*>* chars = service->getCharacteristics(true);
        for (NimBLERemoteCharacteristic* ch : *chars) {
            Serial.printf(
                "  Characteristic: %s  read=%d write=%d writeNoResp=%d notify=%d\n",
                ch->getUUID().toString().c_str(),
                ch->canRead(), ch->canWrite(), ch->canWriteNoResponse(), ch->canNotify());
        }
    }

    client->disconnect();
    NimBLEDevice::deleteClient(client);
    Serial.println("Disconnected.");
}

void setHueBulbPower(const char* addressStr, bool on) {
    Serial.printf("Connecting to %s to turn %s...\n", addressStr, on ? "on" : "off");

    NimBLEClient* client = NimBLEDevice::createClient();
    NimBLERemoteService* service = connectToHueService(client, addressStr);
    if (!service) {
        NimBLEDevice::deleteClient(client);
        return;
    }

    NimBLERemoteCharacteristic* powerChar = service->getCharacteristic(HUE_POWER_CHAR_UUID);
    if (powerChar && powerChar->canWrite()) {
        uint8_t value = on ? 0x01 : 0x00;
        powerChar->writeValue(&value, 1, true);
        Serial.printf("Power write sent: %s\n", on ? "on" : "off");
        printCharValue("Power readback", powerChar);
    } else {
        Serial.println("Power characteristic not found/writable.");
    }

    client->disconnect();
    NimBLEDevice::deleteClient(client);
    Serial.println("Disconnected.");
}

void setHueBulbColor(const char* addressStr, uint8_t r, uint8_t g, uint8_t b) {
    Serial.printf("Connecting to %s to set color R=%u G=%u B=%u...\n", addressStr, r, g, b);

    NimBLEClient* client = NimBLEDevice::createClient();
    NimBLERemoteService* service = connectToHueService(client, addressStr);
    if (!service) {
        NimBLEDevice::deleteClient(client);
        return;
    }

    NimBLERemoteCharacteristic* powerChar = service->getCharacteristic(HUE_POWER_CHAR_UUID);
    if (powerChar && powerChar->canWrite()) {
        uint8_t on = 0x01;
        powerChar->writeValue(&on, 1, true);
        Serial.println("Power write sent: on");
        printCharValue("Power readback", powerChar);
    } else {
        Serial.println("Power characteristic not found/writable -- continuing anyway.");
    }

    NimBLERemoteCharacteristic* colorChar = service->getCharacteristic(HUE_COLOR_CHAR_UUID);
    if (!colorChar || !colorChar->canWrite()) {
        Serial.println("Color characteristic not found/writable.");
        client->disconnect();
        NimBLEDevice::deleteClient(client);
        return;
    }

    float x, y;
    rgbToXy(r, g, b, &x, &y);
    uint16_t xScaled = (uint16_t)(x * 65535.0f);
    uint16_t yScaled = (uint16_t)(y * 65535.0f);

    // Little-endian uint16 pair, per the community-documented format.
    uint8_t payload[4] = {
        (uint8_t)(xScaled & 0xFF), (uint8_t)((xScaled >> 8) & 0xFF),
        (uint8_t)(yScaled & 0xFF), (uint8_t)((yScaled >> 8) & 0xFF),
    };
    colorChar->writeValue(payload, 4, true);
    Serial.printf("Color write sent: x=%.4f y=%.4f (raw x=%u y=%u)\n", x, y, xScaled, yScaled);
    printCharValue("Color readback", colorChar);

    client->disconnect();
    NimBLEDevice::deleteClient(client);
    Serial.println("Disconnected.");
}

void setHueBulbBrightness(const char* addressStr, uint8_t brightness) {
    Serial.printf("Connecting to %s to set brightness=%u...\n", addressStr, brightness);

    NimBLEClient* client = NimBLEDevice::createClient();
    NimBLERemoteService* service = connectToHueService(client, addressStr);
    if (!service) {
        NimBLEDevice::deleteClient(client);
        return;
    }

    NimBLERemoteCharacteristic* ctrlChar = service->getCharacteristic(HUE_CONTROL_CHAR_UUID);
    if (!ctrlChar || !ctrlChar->canWrite()) {
        Serial.println("Control characteristic not found/writable.");
        client->disconnect();
        NimBLEDevice::deleteClient(client);
        return;
    }

    // Structured 6-byte command, per the forum-confirmed format: the first
    // 5 bytes are a fixed envelope, the last byte is the brightness value.
    uint8_t payload[6] = {0x01, 0x01, 0x01, 0x02, 0x01, brightness};
    ctrlChar->writeValue(payload, 6, true);
    Serial.println("Brightness command sent.");
    printCharValue("Control readback", ctrlChar);

    client->disconnect();
    NimBLEDevice::deleteClient(client);
    Serial.println("Disconnected.");
}
