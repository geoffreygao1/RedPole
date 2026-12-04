// src/camera_handler.cpp

#include <Arduino.h>
#include "camera_handler.h"
#include "esp_camera.h"
#include "img_converters.h"
#include "base64.hpp"
#include <Preferences.h>

uint8_t* jpegCopy = nullptr;
size_t jpegLen = 0;

// Current settings, applied at every init (the camera is re-initialized for
// each capture, so changing these takes effect from the next capture).
static int g_aecValue = CAMERA_AEC_VALUE;
static int g_agcGain = CAMERA_AGC_GAIN;
static int g_wbMode = CAMERA_WB_MODE;
static int g_brightness = CAMERA_BRIGHTNESS;
static float g_roiRadius = ANALYSIS_ROI_RADIUS_FRACTION;
static float g_roiX = CAMERA_ROI_X;
static float g_roiY = CAMERA_ROI_Y;

static const char* PREFS_NAMESPACE = "camera";

static void resetCameraSettingsToDefaults() {
    g_aecValue = CAMERA_AEC_VALUE;
    g_agcGain = CAMERA_AGC_GAIN;
    g_wbMode = CAMERA_WB_MODE;
    g_brightness = CAMERA_BRIGHTNESS;
    g_roiRadius = ANALYSIS_ROI_RADIUS_FRACTION;
    g_roiX = CAMERA_ROI_X;
    g_roiY = CAMERA_ROI_Y;
}

void loadCameraSettings() {
    Preferences prefs;
    if (!prefs.begin(PREFS_NAMESPACE, true)) {
        return;  // nothing saved yet -- keep the defines
    }
    g_aecValue = prefs.getInt("aec", g_aecValue);
    g_agcGain = prefs.getInt("gain", g_agcGain);
    g_wbMode = prefs.getInt("wb", g_wbMode);
    g_brightness = prefs.getInt("bright", g_brightness);
    g_roiRadius = prefs.getFloat("roi", g_roiRadius);
    g_roiX = prefs.getFloat("roix", g_roiX);
    g_roiY = prefs.getFloat("roiy", g_roiY);
    prefs.end();
}

static bool saveCameraSettings() {
    Preferences prefs;
    if (!prefs.begin(PREFS_NAMESPACE, false)) {
        return false;
    }
    bool ok = prefs.putInt("aec", g_aecValue) && prefs.putInt("gain", g_agcGain) &&
              prefs.putInt("wb", g_wbMode) && prefs.putInt("bright", g_brightness) &&
              prefs.putFloat("roi", g_roiRadius) && prefs.putFloat("roix", g_roiX) &&
              prefs.putFloat("roiy", g_roiY);
    prefs.end();
    return ok;
}

static bool clearSavedCameraSettings() {
    Preferences prefs;
    if (!prefs.begin(PREFS_NAMESPACE, false)) {
        return false;
    }
    bool ok = prefs.clear();
    prefs.end();
    return ok;
}

void printCameraSettings() {
    // tools/capture_photo.py parses this line (as key=value pairs).
    Serial.printf("Camera settings: exposure=%d gain=%d wb=%d brightness=%d "
                  "roi=%.3f roi_x=%.3f roi_y=%.3f\n",
                  g_aecValue, g_agcGain, g_wbMode, g_brightness,
                  g_roiRadius, g_roiX, g_roiY);
}

bool handleCameraSettingCommand(const String& cmd) {
    if (cmd == "camera") {
        printCameraSettings();
        return true;
    }
    if (cmd == "save") {
        Serial.println(saveCameraSettings() ? "Camera settings saved (kept after reboot)."
                                            : "Saving camera settings failed.");
        printCameraSettings();
        return true;
    }
    if (cmd == "defaults") {
        bool ok = clearSavedCameraSettings();
        resetCameraSettingsToDefaults();
        Serial.println(ok ? "Saved camera settings cleared; back to the firmware defaults."
                          : "Clearing saved settings failed; defaults applied until reboot.");
        printCameraSettings();
        return true;
    }
    if (!cmd.startsWith("set ")) {
        return false;
    }
    int space = cmd.indexOf(' ', 4);
    if (space < 0) {
        Serial.println("Usage: set <exposure|gain|wb|brightness|roi|roi_x|roi_y> <value>");
        return true;
    }
    String name = cmd.substring(4, space);
    String value = cmd.substring(space + 1);
    if (name == "exposure") {
        g_aecValue = constrain(value.toInt(), 0, 1200);
    } else if (name == "gain") {
        g_agcGain = constrain(value.toInt(), 0, 30);
    } else if (name == "wb") {
        g_wbMode = constrain(value.toInt(), 0, 4);
    } else if (name == "brightness") {
        g_brightness = constrain(value.toInt(), -2, 2);
    } else if (name == "roi") {
        g_roiRadius = constrain(value.toFloat(), 0.02f, 0.5f);
    } else if (name == "roi_x") {
        g_roiX = constrain(value.toFloat(), -0.5f, 0.5f);
    } else if (name == "roi_y") {
        g_roiY = constrain(value.toFloat(), -0.5f, 0.5f);
    } else {
        Serial.println("Unknown setting. Use exposure, gain, wb, brightness, roi, roi_x or roi_y.");
        return true;
    }
    printCameraSettings();
    return true;
}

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


static void sendJpegBase64(const uint8_t* jpeg, size_t len);

void sendPhotoBase64() {
    if (!jpegCopy || jpegLen == 0) {
        Serial.println("Error: No image in RAM");
        return;
    }
    sendJpegBase64(jpegCopy, jpegLen);
}

static void sendJpegBase64(const uint8_t* jpeg, size_t len) {
    unsigned int base64Len = encode_base64_length(len);
    unsigned char* base64Buf = (unsigned char*)malloc(base64Len + 1);
    if (!base64Buf) {
        Serial.println("Error: Couldn't allocate Base64 buffer");
        return;
    }

    encode_base64((unsigned char*)jpeg, len, base64Buf);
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
    s->set_aec_value(s, g_aecValue);  // fixed exposure (default CAMERA_AEC_VALUE 300) -- sits a
                                  // bit below the ~500+ clamp ceiling (which plateaus around
                                  // R~171-177) to leave headroom while still reading bright enough.
    s->set_gain_ctrl(s, 0);       // disable AGC
    s->set_agc_gain(s, g_agcGain);  // default 0, minimum gain -- confirmed clipping-free with updated hardware
    s->set_whitebal(s, 0);        // disable AWB
    s->set_wb_mode(s, g_wbMode);  // fixed WB preset (default 2=Cloudy) -- has the highest R/G gain
                                  // ratio of the 4 fixed presets (1.554 vs 1.446), biasing more
                                  // toward red relative to green (Sunny read too orange).
    s->set_brightness(s, g_brightness);  // default 0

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

    // Same geometry as tools/capture_photo.py's draw_guides(), so the circle
    // drawn on the debug image is the region averaged here.
    int cx = (int)(fb->width / 2 + g_roiX * fb->width);
    int cy = (int)(fb->height / 2 + g_roiY * fb->height);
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

void printAnalysis(const RgbAverage& avg) {
    Serial.printf(
        "Center RGB: R=%.1f (min=%u max=%u) G=%.1f (min=%u max=%u) "
        "B=%.1f (min=%u max=%u) (n=%u px)\n",
        avg.r, avg.rMin, avg.rMax,
        avg.g, avg.gMin, avg.gMax,
        avg.b, avg.bMin, avg.bMax,
        avg.sampleCount);
}

camera_fb_t* grabAnalysisFrame() {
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
    }
    return fb;
}

RgbAverage analyzeFrame(camera_fb_t* fb) {
    return analyzeCenterColor(fb, g_roiRadius);
}

void sendFrameAsJpeg(camera_fb_t* fb) {
    uint8_t* jpeg = nullptr;
    size_t len = 0;
    if (!fb || !frame2jpg(fb, 85, &jpeg, &len)) {
        Serial.println("Error: couldn't convert the analysis frame to JPEG");
        return;
    }
    sendJpegBase64(jpeg, len);
    free(jpeg);
}

RgbAverage captureAndAnalyzeCenterColor() {
    RgbAverage result = {0, 0, 0, 0, 255, 0, 255, 0, 255, 0};
    camera_fb_t* fb = grabAnalysisFrame();
    if (!fb) {
        return result;
    }
    result = analyzeFrame(fb);
    esp_camera_fb_return(fb);
    return result;
}
