// src/camera_handler.cpp

#include <Arduino.h>
#include "camera_handler.h"
#include "esp_camera.h"
#include "base64.hpp"

uint8_t* jpegCopy = nullptr;
size_t jpegLen = 0;

void capturePhotoToRAM() {
    if (jpegCopy) {
        free(jpegCopy);
        jpegCopy = nullptr;
        jpegLen = 0;
    }

    // Discard the first frame
    camera_fb_t* temp = esp_camera_fb_get();
    if (temp) {
        esp_camera_fb_return(temp);
        delay(500);
    }

    // Use the second (fresh) frame
    camera_fb_t* fb = esp_camera_fb_get();
    if (!fb) {
        Serial.println("Failed to capture photo");
        return;
    }

    jpegLen = fb->len;
    jpegCopy = (uint8_t*)malloc(jpegLen);
    if (jpegCopy) {
        memcpy(jpegCopy, fb->buf, jpegLen);
    } else {
        Serial.println("Failed to allocate jpegCopy buffer");
    }

    esp_camera_fb_return(fb);
}


void sendPhotoBase64() {
    if (!jpegCopy || jpegLen == 0) {
        Serial.println("Error: No image in RAM");
        return;
    }

    unsigned int base64Len = encode_base64_length(jpegLen);
    unsigned char* base64Buf = (unsigned char*)malloc(base64Len + 1);
    if (!base64Buf) {
        Serial.println("Error: Couldn't allocate Base64 buffer");
        return;
    }

    encode_base64(jpegCopy, jpegLen, base64Buf);
    base64Buf[base64Len] = '\0';

    Serial.println("===IMAGE_START===");

    for (unsigned int i = 0; i < base64Len; i += 64) {
        unsigned int chunkLen = (base64Len - i < 64) ? (base64Len - i) : 64;
        char chunk[65]; 
        memcpy(chunk, &base64Buf[i], chunkLen);
        chunk[chunkLen] = '\0';
        Serial.println(chunk);  
    }
    
    Serial.println("===IMAGE_END===");

    free(base64Buf);
}


static bool initCameraWithFormat(pixformat_t format) {
    camera_config_t config = {};
    config.ledc_channel = LEDC_CHANNEL_0;
    config.ledc_timer   = LEDC_TIMER_0;
    config.pin_d0 = 15; config.pin_d1 = 17; config.pin_d2 = 18; config.pin_d3 = 16;
    config.pin_d4 = 14; config.pin_d5 = 12; config.pin_d6 = 11; config.pin_d7 = 48;
    config.pin_xclk = 10;
    config.pin_pclk = 13;
    config.pin_vsync = 38;
    config.pin_href  = 47;
    config.pin_sccb_sda = 40;
    config.pin_sccb_scl = 39;
    config.pin_pwdn  = -1;
    config.pin_reset = -1;
    config.xclk_freq_hz = 20000000;
    config.pixel_format = format;
    // Same frame size for both JPEG debug captures and raw-pixel analysis
    // captures so the exposure/gain values tuned below stay valid for
    // both -- the sensor's exposure ceiling is frame-timing dependent, so
    // changing resolution here would mean re-tuning both call sites.
    config.frame_size = FRAMESIZE_SVGA;
    // Lower number = higher quality in this driver's convention (0=best,
    // 63=worst). 6 reduces the 8x8 DCT block artifacts that show up in
    // dark/high-gain regions of the debug image; only affects PIXFORMAT_JPEG
    // captures -- the RGB565 analysis path ignores this entirely.
    config.jpeg_quality = 6;
    config.fb_count = 1;
    config.fb_location = CAMERA_FB_IN_PSRAM;   // -DBOARD_HAS_PSRAM is set in platformio.ini
    config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;

    if (esp_camera_init(&config) != ESP_OK) {
        Serial.println("Camera init failed!");
        return false;
    }

    sensor_t* s = esp_camera_sensor_get();
    s->set_vflip(s, 1);

    // Fixed exposure/gain/white-balance for repeatable captures. This is a
    // close-range (<5mm) reflectance measurement rig: what matters is that
    // the same physical light always produces the same reading, not that
    // the color matches an absolute reference. Auto exposure/gain/AWB would
    // actively normalize away the brightness/color differences we're trying
    // to measure, so everything below is pinned instead of left on auto.
    //
    // Tuned against a real finger + illumination source (see
    // tools/capture_photo.py's per-channel min/mean/max output). Clipping at
    // 255 happens in a bright ring near the aperture edge -- light bleeding
    // in from the light pipe, not the diffused-through-tissue signal -- and
    // is expected/acceptable since only the center of the frame is used.
    s->set_exposure_ctrl(s, 0);   // disable AEC
    s->set_aec_value(s, 300);     // fixed exposure -- settled after the camera replacement; sits
                                  // a bit below the ~500+ clamp ceiling (which plateaus around
                                  // R~171-177) to leave headroom while still reading bright enough.
                                  // (The "too bright / not red" symptom that briefly motivated
                                  // dropping this to 150 turned out to be the LED strip's missing
                                  // gamma correction, not the camera reading itself -- see the
                                  // neopixel_handler.cpp gamma32() fix. Reverted back to 300.)
    s->set_gain_ctrl(s, 0);       // disable AGC
    s->set_agc_gain(s, 0);        // minimum gain -- confirmed clipping-free with updated hardware
    s->set_whitebal(s, 0);        // disable AWB
    s->set_wb_mode(s, 2);         // fixed WB preset (2=Cloudy) -- has the highest R/G gain ratio of
                                  // the 4 fixed presets (1.554 vs 1.446), biasing more toward red
                                  // relative to green (Sunny read too orange).

    return true;
}

void initCamera() {
    initCameraWithFormat(PIXFORMAT_JPEG);
}

void initCameraAnalysis() {
    initCameraWithFormat(PIXFORMAT_RGB565);
}

void deinitCamera() {
    esp_err_t err = esp_camera_deinit();
    if (err != ESP_OK) {
        Serial.printf("Camera deinit failed: 0x%x\n", err);
    }
}

// Average R/G/B (each scaled to 8-bit) over a circular region centered on
// the frame, radiusFraction * min(width, height) in radius. Only supports
// RGB565 frames -- decoding JPEG on-device isn't needed since the analysis
// capture path requests RGB565 directly (see initCameraAnalysis()).
static RgbAverage analyzeCenterColor(camera_fb_t* fb, float radiusFraction) {
    RgbAverage result = {0, 0, 0, 0, 255, 0, 255, 0, 255, 0};
    if (!fb || fb->format != PIXFORMAT_RGB565) {
        return result;
    }

    int cx = fb->width / 2;
    int cy = fb->height / 2;
    int minDim = (fb->width < fb->height) ? fb->width : fb->height;
    int radius = (int)(minDim * radiusFraction);
    int radiusSq = radius * radius;

    uint32_t sumR = 0, sumG = 0, sumB = 0, count = 0;
    uint8_t rMin = 255, rMax = 0, gMin = 255, gMax = 0, bMin = 255, bMax = 0;
    uint16_t* pixels = (uint16_t*)fb->buf;

    for (int y = cy - radius; y <= cy + radius; y++) {
        if (y < 0 || y >= (int)fb->height) continue;
        for (int x = cx - radius; x <= cx + radius; x++) {
            if (x < 0 || x >= (int)fb->width) continue;
            int dx = x - cx;
            int dy = y - cy;
            if (dx * dx + dy * dy > radiusSq) continue;

            // esp32-camera delivers RGB565 pixels byte-swapped relative to
            // the CPU's native (little-endian) uint16_t layout -- confirmed
            // by cross-checking against the JPEG debug capture of the same
            // scene (G channel matched exactly; R/B didn't until swapped).
            uint16_t raw = pixels[y * fb->width + x];
            uint16_t pixel = (raw >> 8) | (raw << 8);
            uint8_t r5 = (pixel >> 11) & 0x1F;
            uint8_t g6 = (pixel >> 5) & 0x3F;
            uint8_t b5 = pixel & 0x1F;

            uint8_t r8 = (r5 << 3) | (r5 >> 2);   // scale 5-bit -> 8-bit
            uint8_t g8 = (g6 << 2) | (g6 >> 4);   // scale 6-bit -> 8-bit
            uint8_t b8 = (b5 << 3) | (b5 >> 2);   // scale 5-bit -> 8-bit

            sumR += r8; sumG += g8; sumB += b8;
            if (r8 < rMin) rMin = r8;
            if (r8 > rMax) rMax = r8;
            if (g8 < gMin) gMin = g8;
            if (g8 > gMax) gMax = g8;
            if (b8 < bMin) bMin = b8;
            if (b8 > bMax) bMax = b8;
            count++;
        }
    }

    if (count > 0) {
        result.r = (float)sumR / count;
        result.g = (float)sumG / count;
        result.b = (float)sumB / count;
        result.sampleCount = count;
        result.rMin = rMin; result.rMax = rMax;
        result.gMin = gMin; result.gMax = gMax;
        result.bMin = bMin; result.bMax = bMax;
    }
    return result;
}

RgbAverage captureAndAnalyzeCenterColor(float radiusFraction) {
    RgbAverage result = {0, 0, 0, 0, 255, 0, 255, 0, 255, 0};

    // Discard the first frame, same as capturePhotoToRAM(), so the sensor
    // has settled after a fresh init before the frame actually measured.
    camera_fb_t* temp = esp_camera_fb_get();
    if (temp) {
        esp_camera_fb_return(temp);
        delay(500);
    }

    camera_fb_t* fb = esp_camera_fb_get();
    if (!fb) {
        Serial.println("Failed to capture analysis frame");
        return result;
    }

    result = analyzeCenterColor(fb, radiusFraction);
    esp_camera_fb_return(fb);
    return result;
}
