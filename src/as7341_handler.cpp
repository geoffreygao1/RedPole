#include "as7341_handler.h"
#include <Wire.h>
#include <Adafruit_AS7341.h>

// Integration time per pass = (ATIME + 1) * (ASTEP + 1) * 2.78 us, per the
// library's docs: 30 * 1800 * 2.78 us ~= 150 ms. Full scale scales with it
// ((ATIME+1)*(ASTEP+1) = 54000, under the 65535 cap), so a longer pass gives
// more counts and less noise without moving the reading closer to
// saturation. Keep ASTEP <= 2183 at this ATIME, or the cap kicks in and
// longer passes start pushing channels toward full scale. (Was 599 / ~50 ms.)
#define AS7341_ATIME 29
#define AS7341_ASTEP 1799

const char* const AS7341_CHANNEL_NAMES[AS7341_CHANNEL_COUNT] = {
    "F1 415nm", "F2 445nm", "F3 480nm", "F4 515nm", "F5 555nm",
    "F6 590nm", "F7 630nm", "F8 680nm", "Clear", "NIR",
};

static Adafruit_AS7341 as7341;

static const as7341_gain_t GAIN_STEPS[] = {
    AS7341_GAIN_0_5X, AS7341_GAIN_1X,  AS7341_GAIN_2X,   AS7341_GAIN_4X,
    AS7341_GAIN_8X,   AS7341_GAIN_16X, AS7341_GAIN_32X,  AS7341_GAIN_64X,
    AS7341_GAIN_128X, AS7341_GAIN_256X, AS7341_GAIN_512X,
};
static const char* const GAIN_LABELS[] = {
    "0.5x", "1x", "2x", "4x", "8x", "16x", "32x", "64x", "128x", "256x", "512x",
};
static const int GAIN_STEP_COUNT = sizeof(GAIN_STEPS) / sizeof(GAIN_STEPS[0]);
static int g_gainIndex = 9;  // 256x: lit Clear ~47% of full scale in the 2026-12-01 bench test; adjust with +/-

// Approximate ADC full scale: the datasheet caps the count at 65535 and, as
// I understand it, at (ATIME+1)*(ASTEP+1) -- 18000 here. The Adafruit
// library exposes no saturation flag, so this is the only clipping check we
// have; it comes from the datasheet as recalled, not something verified on
// this board, so treat "near full scale" warnings as a strong hint rather
// than proof (and a channel pinned well below this that never moves is a
// different problem).
static uint16_t fullScaleCounts() {
    uint32_t fs = (uint32_t)(AS7341_ATIME + 1) * (AS7341_ASTEP + 1);
    return (uint16_t)(fs > 65535 ? 65535 : fs);
}

bool initAs7341() {
    Wire.begin(AS7341_SDA_PIN, AS7341_SCL_PIN);
    if (!as7341.begin(AS7341_I2CADDR_DEFAULT, &Wire)) {
        return false;
    }
    return as7341.setATIME(AS7341_ATIME) &&
           as7341.setASTEP(AS7341_ASTEP) &&
           as7341.setGain(GAIN_STEPS[g_gainIndex]);
}

bool readSpectrum(SpectralReading* out, uint32_t timeoutMs) {
    if (!as7341.startReading()) {
        return false;
    }
    unsigned long start = millis();
    while (!as7341.checkReadingProgress()) {
        if (millis() - start > timeoutMs) {
            return false;
        }
        delay(1);
    }

    // Buffer layout per the library: [0..5] = F1 F2 F3 F4 Clear NIR from the
    // first pass, [6..11] = F5 F6 F7 F8 Clear NIR from the second. Clear/NIR
    // are taken from the second pass, matching the library's own
    // AS7341_CHANNEL_CLEAR / AS7341_CHANNEL_NIR.
    uint16_t buf[12];
    as7341.getAllChannels(buf);
    out->raw[0] = buf[0];
    out->raw[1] = buf[1];
    out->raw[2] = buf[2];
    out->raw[3] = buf[3];
    out->raw[4] = buf[6];
    out->raw[5] = buf[7];
    out->raw[6] = buf[8];
    out->raw[7] = buf[9];
    out->raw[8] = buf[10];
    out->raw[9] = buf[11];

    for (int i = 0; i < AS7341_CHANNEL_COUNT; i++) {
        out->basic[i] = as7341.toBasicCounts(out->raw[i]);
    }
    out->fullScale = fullScaleCounts();
    return true;
}

static bool nearFullScale(const SpectralReading& r, int channel) {
    return r.raw[channel] >= (uint32_t)r.fullScale * 95 / 100;
}

void printSpectrum(const SpectralReading& r) {
    for (int i = 0; i < AS7341_CHANNEL_COUNT; i++) {
        Serial.printf("  %-9s raw=%5u  basic=%10.3f%s\n",
                      AS7341_CHANNEL_NAMES[i], r.raw[i], r.basic[i],
                      nearFullScale(r, i) ? "   <-- at/near full scale (saturated?)" : "");
    }
}

void printSpectrumLine(const SpectralReading& r) {
    for (int i = 0; i < AS7341_CHANNEL_COUNT; i++) {
        Serial.printf("%s=%u%s ", AS7341_CHANNEL_NAMES[i], r.raw[i],
                      nearFullScale(r, i) ? "!" : "");
    }
    Serial.println();
}

void printAs7341Settings() {
    Serial.printf(
        "AS7341: gain=%s ATIME=%d ASTEP=%d -> %.1f ms/pass, full scale ~%u counts\n",
        GAIN_LABELS[g_gainIndex], AS7341_ATIME, AS7341_ASTEP,
        (AS7341_ATIME + 1) * (AS7341_ASTEP + 1) * 2.78f / 1000.0f,
        fullScaleCounts());
}

void stepAs7341Gain(int direction) {
    int next = constrain(g_gainIndex + direction, 0, GAIN_STEP_COUNT - 1);
    if (next == g_gainIndex) {
        Serial.printf("Gain already at the limit (%s).\n", GAIN_LABELS[g_gainIndex]);
        return;
    }
    if (!as7341.setGain(GAIN_STEPS[next])) {
        Serial.println("Failed to set gain.");
        return;
    }
    g_gainIndex = next;
    printAs7341Settings();
}
