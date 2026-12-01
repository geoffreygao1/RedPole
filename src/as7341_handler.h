#ifndef AS7341_HANDLER_H
#define AS7341_HANDLER_H

#include <Arduino.h>

// XIAO ESP32S3 default I2C pins, wired to the Adafruit AS7341 breakout's
// SDA/SCL: D4 = GPIO5, D5 = GPIO6.
#define AS7341_SDA_PIN 5  // D4
#define AS7341_SCL_PIN 6  // D5

// A reading is F1-F8 (415..680 nm), Clear, NIR -- in that order.
#define AS7341_CHANNEL_COUNT 10

extern const char* const AS7341_CHANNEL_NAMES[AS7341_CHANNEL_COUNT];

struct SpectralReading {
    uint16_t raw[AS7341_CHANNEL_COUNT];
    // The library's gain/integration-normalized value (raw / (gain * ms)),
    // comparable across gain changes, unlike raw.
    float basic[AS7341_CHANNEL_COUNT];
    // Approximate ADC full scale at the current integration time -- see
    // as7341_handler.cpp for where this comes from and how sure it is.
    uint16_t fullScale;
};

// Starts I2C on the pins above and configures the sensor (integration time,
// default gain). Returns false if the sensor doesn't answer at 0x39.
bool initAs7341();

// One full measurement (two internal passes, so roughly twice the
// integration time). Non-blocking library calls with our own timeout: the
// library's blocking readAllChannels() can wait forever on a stuck sensor,
// and callers here have the illumination LED on while reading. Returns
// false on failure or timeout; *out is only valid on true.
bool readSpectrum(SpectralReading* out, uint32_t timeoutMs);

// Multi-line table (raw, basic counts, saturation warnings) / one compact line.
void printSpectrum(const SpectralReading& reading);
void printSpectrumLine(const SpectralReading& reading);

// Moves gain one step up (+1) or down (-1) through 0.5x..512x and prints
// the new settings. Gain is the main knob for avoiding saturation/underflow.
void stepAs7341Gain(int direction);

void printAs7341Settings();

#endif
