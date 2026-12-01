#include "color_bias.h"

// Standard RGB<->HSV conversion, r/g/b/h/s/v all in [0, 1]. Verified to
// match Python's colorsys.rgb_to_hsv()/hsv_to_rgb() bit-for-bit against a
// real on-device reading (R=179.3 G=70.2 B=25.1 -> biased ~179/34/25 ->
// normalized #FF3124) despite using a differently-shaped (but equivalent)
// formula -- colorsys derives hue from per-channel distance-from-max
// ratios, this derives it from the same delta the way most graphics
// references present it.
static void rgbToHsv(float r, float g, float b, float* h, float* s, float* v) {
    float maxc = max(r, max(g, b));
    float minc = min(r, min(g, b));
    *v = maxc;
    float delta = maxc - minc;
    if (maxc <= 0.0f) {
        *s = 0.0f;
        *h = 0.0f;
        return;
    }
    *s = delta / maxc;
    if (delta <= 0.0f) {
        *h = 0.0f;
        return;
    }
    float hh;
    if (maxc == r) {
        hh = (g - b) / delta;
        if (hh < 0.0f) {
            hh += 6.0f;
        }
    } else if (maxc == g) {
        hh = (b - r) / delta + 2.0f;
    } else {
        hh = (r - g) / delta + 4.0f;
    }
    *h = hh / 6.0f;
}

// Precondition: h in [0, 1). A negative h would make `i % 6` negative in C
// (Python's colorsys wraps it into 0-5) and fall through to the default
// case. applyColorBias() below guarantees this range, so it's unreachable
// today -- keep it that way if this gets a second caller.
static void hsvToRgb(float h, float s, float v, float* r, float* g, float* b) {
    if (s <= 0.0f) {
        *r = *g = *b = v;
        return;
    }
    float hh = h * 6.0f;
    int i = (int)hh;
    float f = hh - i;
    float p = v * (1.0f - s);
    float q = v * (1.0f - s * f);
    float t = v * (1.0f - s * (1.0f - f));
    switch (i % 6) {
        case 0: *r = v; *g = t; *b = p; break;
        case 1: *r = q; *g = v; *b = p; break;
        case 2: *r = p; *g = v; *b = t; break;
        case 3: *r = p; *g = q; *b = v; break;
        case 4: *r = t; *g = p; *b = v; break;
        default: *r = v; *g = p; *b = q; break;  // i%6 == 5
    }
}

// Rotates (r, g, b)'s hue partway toward pure red (hue 0), preserving
// saturation and value -- mirrors tools/capture_photo.py's
// apply_color_bias() exactly, including which side (0.0 or 1.0) a
// past-red hue rotates toward, so a slightly-magenta hue doesn't get
// rotated the long way around through yellow/green first.
static void applyColorBias(float r, float g, float b, float* outR, float* outG, float* outB) {
    float h, s, v;
    rgbToHsv(r / 255.0f, g / 255.0f, b / 255.0f, &h, &s, &v);

    float newH;
    if (h <= 0.5f) {
        newH = h * (1.0f - HUE_SHIFT_TOWARD_RED);
    } else {
        newH = h + (1.0f - h) * HUE_SHIFT_TOWARD_RED;
        if (newH >= 1.0f) {
            newH -= 1.0f;
        }
    }

    float r2, g2, b2;
    hsvToRgb(newH, s, v, &r2, &g2, &b2);
    *outR = r2 * 255.0f;
    *outG = g2 * 255.0f;
    *outB = b2 * 255.0f;
}

// Rescales (r, g, b) so r becomes 255, preserving the G:R and B:R ratios --
// mirrors tools/capture_photo.py's normalize_to_red() exactly.
static void normalizeToRed(float r, float g, float b, float* outR, float* outG, float* outB) {
    if (r <= 0.0f) {
        *outR = 0.0f;
        *outG = 0.0f;
        *outB = 0.0f;
        return;
    }
    float scale = 255.0f / r;
    *outR = 255.0f;
    *outG = min(255.0f, g * scale);
    *outB = min(255.0f, b * scale);
}

void applyColorBiasAndNormalize(float r, float g, float b, uint8_t* outR, uint8_t* outG, uint8_t* outB) {
    float biasedR, biasedG, biasedB;
    applyColorBias(r, g, b, &biasedR, &biasedG, &biasedB);

    float normR, normG, normB;
    normalizeToRed(biasedR, biasedG, biasedB, &normR, &normG, &normB);

    *outR = (uint8_t)constrain(normR + 0.5f, 0.0f, 255.0f);
    *outG = (uint8_t)constrain(normG + 0.5f, 0.0f, 255.0f);
    *outB = (uint8_t)constrain(normB + 0.5f, 0.0f, 255.0f);
}
