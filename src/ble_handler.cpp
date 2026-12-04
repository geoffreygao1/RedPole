#include "ble_handler.h"
#include <NimBLEDevice.h>
#include <math.h>

// Community-reverse-engineered Hue BLE control service and characteristics
// (never officially published by Philips/Signify) -- confirmed present on
// this specific bulb via connectAndDiscoverServices().
#define HUE_SERVICE_UUID       "932c32bd-0000-47a2-835a-a8d455b859dd"
#define HUE_POWER_CHAR_UUID    "932c32bd-0002-47a2-835a-a8d455b859dd"  // confirmed working
#define HUE_COLOR_CHAR_UUID    "932c32bd-0005-47a2-835a-a8d455b859dd"  // confirmed working
#define HUE_CONTROL_CHAR_UUID  "932c32bd-0007-47a2-835a-a8d455b859dd"  // confirmed working (brightness)

// Standing brightness for every bulb operation -- full brightness was too
// intense to look at/measure against during testing. Hue's own brightness
// scale here is 1-254 (confirmed via the forum-documented envelope below:
// 0x05 read as ~2%, 0xfe as 100%), so 30% is roughly 0.30*254.
#define HUE_BRIGHTNESS_30_PERCENT 76

// Number of interpolation steps a color transition writes across its
// duration -- the more steps, the smoother the transition looks, at the
// cost of one BLE write per step.
#define HUE_FADE_STEPS 20

// Every setHueBulbColor() call (including setHueBulbWhite()) fades over
// this short a duration instead of jumping straight to the new color -- see
// writeHueColorXy()'s comment for why a raw instant jump caused a visible
// red -> purple -> white artifact.
#define HUE_QUICK_TRANSITION_MS 150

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

// Held open across calls instead of reconnecting per operation -- a fresh
// BLE connect handshake costs roughly 1-2s, and paying that on every single
// power/color/brightness write is what made the button-triggered "turn
// white" step lag far behind the physical illumination LED it's meant to
// sync with (by the time a capture finished, the bulb had only just turned
// white). Reused by every Hue function below; nothing here calls
// client->disconnect() -- the link just stays up.
static NimBLEClient* g_hueClient = nullptr;

// A connect attempt to an unreachable bulb (off at the wall, out of range)
// blocks for the whole connect timeout -- NimBLE's default is 30 s, far too
// long to stall a capture, so it's capped here. And after a failure, further
// attempts are skipped for HUE_RECONNECT_BACKOFF_MS, so one capture (white
// at the start, fade at the end) pays the timeout at most once.
#define HUE_CONNECT_TIMEOUT_SEC 3
#define HUE_RECONNECT_BACKOFF_MS 5000
static unsigned long g_lastConnectFailMs = 0;
static bool g_connectFailedRecently = false;

// Returns the Hue control service over the persistent connection above,
// connecting (or reconnecting, if the link dropped) only when necessary.
// Returns nullptr (having logged why) on failure.
static NimBLERemoteService* getHueService(const char* addressStr) {
    if (g_hueClient && g_hueClient->isConnected()) {
        NimBLERemoteService* service = g_hueClient->getService(HUE_SERVICE_UUID);
        if (service) {
            return service;
        }
        Serial.println("Connected, but lost the Hue service -- reconnecting.");
        g_hueClient->disconnect();
    }

    if (g_connectFailedRecently && millis() - g_lastConnectFailMs < HUE_RECONNECT_BACKOFF_MS) {
        return nullptr;  // failed moments ago -- don't stall again yet
    }

    if (!g_hueClient) {
        g_hueClient = NimBLEDevice::createClient();
        g_hueClient->setConnectTimeout(HUE_CONNECT_TIMEOUT_SEC);
    }

    Serial.printf("Connecting to %s...\n", addressStr);
    NimBLEAddress address(addressStr, BLE_ADDR_RANDOM);
    if (!g_hueClient->connect(address)) {
        Serial.printf("Bulb connect failed (lastErr=%d) -- is it powered and in range? "
                      "'b' scans for its address.\n", g_hueClient->getLastError());
        g_connectFailedRecently = true;
        g_lastConnectFailMs = millis();
        return nullptr;
    }
    g_connectFailedRecently = false;
    Serial.println("Connected.");

    NimBLERemoteService* service = g_hueClient->getService(HUE_SERVICE_UUID);
    if (!service) {
        Serial.println("Hue control service not found.");
        g_hueClient->disconnect();
        return nullptr;
    }
    return service;
}

void warmUpHueConnection(const char* addressStr) {
    getHueService(addressStr);
}

// Writes the confirmed-working 6-byte "01 01 01 02 01 <brightness>" envelope
// to the control characteristic (932c32bd-0007-...) on an already-connected
// service. brightness is 1-254 (Hue's own scale, not 0-255). Silently no-ops
// (after logging) if the characteristic isn't found/writable, since callers
// treat brightness as best-effort alongside a power/color write.
static void writeHueBrightness(NimBLERemoteService* service, uint8_t brightness) {
    NimBLERemoteCharacteristic* ctrlChar = service->getCharacteristic(HUE_CONTROL_CHAR_UUID);
    if (!ctrlChar || !ctrlChar->canWrite()) {
        Serial.println("Control characteristic not found/writable -- brightness left unchanged.");
        return;
    }
    uint8_t payload[6] = {0x01, 0x01, 0x01, 0x02, 0x01, brightness};
    ctrlChar->writeValue(payload, 6, true);
    Serial.printf("Brightness write sent: %u/254\n", brightness);
}

// Last xy this app commanded the bulb to, and whether that's actually
// happened yet -- lets the next color change fade *from* there instead of
// jumping straight to the new value.
static float g_lastHueX = 0.0f;
static float g_lastHueY = 0.0f;
static bool g_haveLastHueColor = false;

// Writes targetX/targetY to colorChar, linearly interpolating in xy
// (CIE chromaticity) space from the last color this app commanded, over
// roughly durationMs. Falls back to a single direct write if there's no
// known starting point yet (very first color write) or durationMs is 0.
//
// This fades in xy space rather than in RGB space (as an earlier version
// did, converting each interpolated RGB step to xy via the gamma-corrected
// conversion above): near white, that RGB->xy conversion is extremely
// sensitive to small rounding differences in the interpolated 8-bit RGB, so
// the computed xy wobbled off the direct path between the two endpoints --
// visible as the bulb swinging through an unrelated hue (purple) partway
// through what should have been a plain red<->white transition. A straight
// line in xy space between two in-gamut points can't do that.
static void writeHueColorXy(NimBLERemoteCharacteristic* colorChar, float targetX, float targetY, uint32_t durationMs) {
    bool doFade = g_haveLastHueColor && durationMs > 0;
    int steps = doFade ? HUE_FADE_STEPS : 1;
    float startX = doFade ? g_lastHueX : targetX;
    float startY = doFade ? g_lastHueY : targetY;
    uint32_t stepDelayMs = doFade ? (durationMs / steps) : 0;

    for (int i = 1; i <= steps; i++) {
        float t = (float)i / (float)steps;
        float x = startX + t * (targetX - startX);
        float y = startY + t * (targetY - startY);
        uint16_t xScaled = (uint16_t)(x * 65535.0f);
        uint16_t yScaled = (uint16_t)(y * 65535.0f);
        uint8_t payload[4] = {
            (uint8_t)(xScaled & 0xFF), (uint8_t)((xScaled >> 8) & 0xFF),
            (uint8_t)(yScaled & 0xFF), (uint8_t)((yScaled >> 8) & 0xFF),
        };
        // Only the final step waits for a response -- intermediate steps use
        // write-without-response so per-step BLE overhead doesn't eat into
        // the transition's own timing budget.
        bool isLastStep = (i == steps);
        colorChar->writeValue(payload, 4, isLastStep);
        if (stepDelayMs > 0) {
            delay(stepDelayMs);
        }
    }

    g_lastHueX = targetX;
    g_lastHueY = targetY;
    g_haveLastHueColor = true;
}

void connectAndDiscoverServices(const char* addressStr) {
    if (!getHueService(addressStr)) {
        return;
    }
    Serial.println("Discovering services...");

    std::vector<NimBLERemoteService*>* services = g_hueClient->getServices(true);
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
    // No disconnect -- the link stays open for reuse (see g_hueClient).
}

void setHueBulbPower(const char* addressStr, bool on) {
    NimBLERemoteService* service = getHueService(addressStr);
    if (!service) {
        return;
    }

    NimBLERemoteCharacteristic* powerChar = service->getCharacteristic(HUE_POWER_CHAR_UUID);
    if (powerChar && powerChar->canWrite()) {
        uint8_t value = on ? 0x01 : 0x00;
        powerChar->writeValue(&value, 1, true);
        Serial.printf("Power write sent: %s\n", on ? "on" : "off");
    } else {
        Serial.println("Power characteristic not found/writable.");
    }
}

void setHueBulbColor(const char* addressStr, uint8_t r, uint8_t g, uint8_t b) {
    NimBLERemoteService* service = getHueService(addressStr);
    if (!service) {
        return;
    }

    NimBLERemoteCharacteristic* powerChar = service->getCharacteristic(HUE_POWER_CHAR_UUID);
    if (powerChar && powerChar->canWrite()) {
        uint8_t on = 0x01;
        powerChar->writeValue(&on, 1, true);
    } else {
        Serial.println("Power characteristic not found/writable -- continuing anyway.");
    }

    // Standing 30% brightness cap (see HUE_BRIGHTNESS_30_PERCENT) -- applied
    // on every color write so nothing this app sets to the bulb ever comes
    // up at full/last brightness.
    writeHueBrightness(service, HUE_BRIGHTNESS_30_PERCENT);

    NimBLERemoteCharacteristic* colorChar = service->getCharacteristic(HUE_COLOR_CHAR_UUID);
    if (!colorChar || !colorChar->canWrite()) {
        Serial.println("Color characteristic not found/writable.");
        return;
    }

    float x, y;
    rgbToXy(r, g, b, &x, &y);
    // Quick (not instant) transition -- an instant jump between very
    // different colors is what caused the red -> purple -> white artifact;
    // see writeHueColorXy()'s comment.
    writeHueColorXy(colorChar, x, y, HUE_QUICK_TRANSITION_MS);
    Serial.printf("Color write sent: R=%u G=%u B=%u (x=%.4f y=%.4f)\n", r, g, b, x, y);
}

void setHueBulbWhite(const char* addressStr) {
    // Pure white -- used to sync the bulb with the physical illumination LED
    // at the start of a capture. Goes through setHueBulbColor() so it gets
    // the same power-on + 30%-brightness handling as any other color.
    setHueBulbColor(addressStr, 255, 255, 255);
}

void fadeHueBulbToColor(const char* addressStr, uint8_t r, uint8_t g, uint8_t b, uint32_t durationMs) {
    NimBLERemoteService* service = getHueService(addressStr);
    if (!service) {
        return;
    }

    NimBLERemoteCharacteristic* colorChar = service->getCharacteristic(HUE_COLOR_CHAR_UUID);
    if (!colorChar || !colorChar->canWrite()) {
        Serial.println("Color characteristic not found/writable.");
        return;
    }

    Serial.printf("Fading to R=%u G=%u B=%u over %ums...\n", r, g, b, durationMs);

    // Brightness is left untouched; only color is written. See
    // writeHueColorXy() -- fades in xy space from whatever color this app
    // last commanded (expected to be white, from setHueBulbWhite()).
    float x, y;
    rgbToXy(r, g, b, &x, &y);
    writeHueColorXy(colorChar, x, y, durationMs);
    Serial.println("Fade complete.");
}

void setHueBulbBrightness(const char* addressStr, uint8_t brightness) {
    NimBLERemoteService* service = getHueService(addressStr);
    if (!service) {
        return;
    }
    writeHueBrightness(service, brightness);
}
