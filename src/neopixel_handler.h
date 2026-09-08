#ifndef NEOPIXEL_HANDLER_H
#define NEOPIXEL_HANDLER_H

#include <Arduino.h>

// Data pin (DIN) for the LED strip. The carrier board has two LED-strip
// connector footprints (D9/GPIO8 and D10/GPIO9). D10 was the original
// choice, but its connector/trace on this specific board turned out not
// to work (strip never responded, despite correct wiring, common ground,
// and power confirmed live) -- D9 was tested as a diagnostic swap and
// works, so it's the one actually in use.
#define LED_STRIP_PIN 8  // D9

// Number of pixels on the strip -- not yet precisely counted; correct
// this once you know the exact length. Either direction is harmless: too
// low just leaves the tail pixels dark; too high slightly undercounts the
// brightness/current margin below (see initNeoPixelStrip()'s comment).
#define LED_STRIP_PIXEL_COUNT 50

// The strip shares a single 4A 5V supply with the illumination LED and
// the ESP32/camera -- this caps the strip's own worst-case draw (all
// pixels full white) well below the full supply budget. See
// initNeoPixelStrip() for how this turns into an actual brightness value.
#define LED_STRIP_MAX_CURRENT_MA 2000
#define LED_STRIP_MA_PER_PIXEL 60  // worst case: full white, ~20mA/channel x 3 channels

// Number of interpolation steps fadeStripToColor() writes across its
// duration -- more steps means a smoother-looking transition, at the cost
// of one strip update per step.
#define LED_STRIP_FADE_STEPS 20

// Call once from setup() before any other function below.
void initNeoPixelStrip();

// Sets every pixel to solid white -- used to sync the strip with the
// physical illumination LED at the start of a capture.
void setStripWhite();

// Sets every pixel to the given RGB instantly (no fade) -- used only by
// the 't' manual test command as a quick hardware sanity check
// independent of a full capture cycle.
void setStripColor(uint8_t r, uint8_t g, uint8_t b);

// Gradually interpolates every pixel's color, over roughly durationMs
// milliseconds, from whatever color this app last set the strip to (see
// setStripWhite()/setStripColor()) to the given RGB -- used right after a
// capture to reflect the measured finger color without a jarring instant
// jump.
void fadeStripToColor(uint8_t r, uint8_t g, uint8_t b, uint32_t durationMs);

#endif
