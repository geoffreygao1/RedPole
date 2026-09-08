#include "neopixel_handler.h"
#include <Adafruit_NeoPixel.h>

// NEO_GRB matches WS2812B's near-universal internal wire order -- with
// this flag, strip.Color(r, g, b) below still takes true RGB order
// regardless of the hardware's wire order. If red and green ever show
// swapped on real hardware, flip this to NEO_RGB.
static Adafruit_NeoPixel strip(LED_STRIP_PIXEL_COUNT, LED_STRIP_PIN, NEO_GRB + NEO_KHZ800);

// Last color this app set the strip to, so a fade can start from there
// instead of jumping. Defaults to white; in practice setStripWhite() is
// always called before the first fadeStripToColor() in the real capture
// flow (see main.cpp), so this default is never actually relied on.
static uint8_t g_lastR = 255;
static uint8_t g_lastG = 255;
static uint8_t g_lastB = 255;

static void showSolidColor(uint8_t r, uint8_t g, uint8_t b) {
    uint32_t color = strip.Color(r, g, b);
    for (uint16_t i = 0; i < strip.numPixels(); i++) {
        strip.setPixelColor(i, color);
    }
    strip.show();
}

void initNeoPixelStrip() {
    // Derived from the current-budget constants above rather than a
    // hardcoded byte, so correcting LED_STRIP_PIXEL_COUNT later
    // automatically keeps this cap accurate instead of silently becoming
    // wrong.
    uint32_t maxBrightness =
        (uint32_t)LED_STRIP_MAX_CURRENT_MA * 255 /
        ((uint32_t)LED_STRIP_PIXEL_COUNT * LED_STRIP_MA_PER_PIXEL);
    uint8_t brightness = (uint8_t)min((uint32_t)255, maxBrightness);

    strip.begin();
    strip.setBrightness(brightness);
    strip.clear();
    strip.show();

    Serial.printf(
        "NeoPixel strip initialized: %d pixels, brightness=%u/255 (current cap %dmA)\n",
        LED_STRIP_PIXEL_COUNT, brightness, LED_STRIP_MAX_CURRENT_MA);
}

void setStripWhite() {
    showSolidColor(255, 255, 255);
    g_lastR = 255;
    g_lastG = 255;
    g_lastB = 255;
}

void setStripColor(uint8_t r, uint8_t g, uint8_t b) {
    showSolidColor(r, g, b);
    g_lastR = r;
    g_lastG = g;
    g_lastB = b;
}

void fadeStripToColor(uint8_t r, uint8_t g, uint8_t b, uint32_t durationMs) {
    uint8_t startR = g_lastR;
    uint8_t startG = g_lastG;
    uint8_t startB = g_lastB;
    uint32_t stepDelayMs = durationMs / LED_STRIP_FADE_STEPS;

    for (int i = 1; i <= LED_STRIP_FADE_STEPS; i++) {
        float t = (float)i / (float)LED_STRIP_FADE_STEPS;
        uint8_t stepR = (uint8_t)(startR + t * ((float)r - startR) + 0.5f);
        uint8_t stepG = (uint8_t)(startG + t * ((float)g - startG) + 0.5f);
        uint8_t stepB = (uint8_t)(startB + t * ((float)b - startB) + 0.5f);
        showSolidColor(stepR, stepG, stepB);
        if (stepDelayMs > 0) {
            delay(stepDelayMs);
        }
    }

    g_lastR = r;
    g_lastG = g;
    g_lastB = b;
}
