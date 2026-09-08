#ifndef COLOR_BIAS_H
#define COLOR_BIAS_H

#include <Arduino.h>

// How far to rotate hue toward pure red before display (0.0 = no change,
// 1.0 = fully red at the same saturation/value). Mirrors
// tools/capture_photo.py's HUE_SHIFT_TOWARD_RED -- keep these two in sync
// if you tune one; the host tool's comment explains the rationale (a
// straight per-channel scale doesn't work; this needs a true HSV hue
// rotation that holds saturation/value fixed).
#define HUE_SHIFT_TOWARD_RED 0.65f

// Applies the same "color-biased + normalized" transform as
// tools/capture_photo.py's print_color_summary(): rotate hue partway
// toward pure red (preserving saturation/value), then rescale so R=255
// (preserving the G:R/B:R ratios) -- so the LED strip shows the same
// display-biased color the Python tool's testing found to look best.
// Purely a display preference; the on-device analysis this reads from
// (RgbAverage) is untouched.
void applyColorBiasAndNormalize(float r, float g, float b, uint8_t* outR, uint8_t* outG, uint8_t* outB);

#endif
