#ifndef CAMERA_HANDLER_H
#define CAMERA_HANDLER_H

#include <esp_http_server.h>
#include "esp_camera.h"

// Radius of the circular sampling region used by captureAndAnalyzeCenterColor,
// as a fraction of min(frame width, frame height). Check the --mode analyze
// ROI overlay after changing this to confirm it still stays clear of the
// bright aperture-edge ring (light-pipe bleed) identified during exposure
// tuning -- at 0.5 the circle reaches the frame's shorter edge exactly.
#define ANALYSIS_ROI_RADIUS_FRACTION 0.375f

struct RgbAverage {
    float r, g, b;
    uint32_t sampleCount;
    // Per-channel min/max actually seen in the sampled region, straight
    // from the raw RGB565 pixels -- the JPEG debug image is NOT a reliable
    // proxy for this (its gamma curve compresses highlights differently),
    // so clipping must be checked here, not inferred from the JPEG.
    uint8_t rMin, rMax, gMin, gMax, bMin, bMax;
};

// Default camera settings (applied at every camera init). They can be
// changed at runtime over serial ("set exposure 450" etc., see
// handleCameraSettingCommand) for tuning; runtime changes are RAM-only and
// reset on reboot, so copy the values you settle on into these defines.
#define CAMERA_AEC_VALUE 300   // fixed exposure, 0-1200 (plateaus above ~500)
#define CAMERA_AGC_GAIN 0      // fixed gain, 0-30
#define CAMERA_WB_MODE 2       // 0 auto, 1 sunny, 2 cloudy, 3 office, 4 home
#define CAMERA_BRIGHTNESS 0    // -2..2
// Analysis circle: radius as a fraction of min(width, height) (default
// ANALYSIS_ROI_RADIUS_FRACTION above), and its center offset from the frame
// center as a fraction of the width / height (+x right, +y down).
#define CAMERA_ROI_X 0.0f
#define CAMERA_ROI_Y 0.0f

// Handles "set <exposure|gain|wb|brightness|roi|roi_x|roi_y> <value>",
// "camera" (print settings), "save" (store the current settings in flash so
// they survive a reboot) and "defaults" (forget the saved settings and go
// back to the defines above). Returns false if cmd isn't one of these.
bool handleCameraSettingCommand(const String& cmd);
void printCameraSettings();
// Loads saved settings from flash, if any; call once in setup().
void loadCameraSettings();

void initCamera();
void initCameraAnalysis();
void deinitCamera();
void capturePhotoToRAM();
void sendPhotoBase64();
// Averages the analysis circle set by the roi / roi_x / roi_y settings.
RgbAverage captureAndAnalyzeCenterColor();

// The same steps split up, so a caller can turn the LED off as soon as the
// frame is in memory and also stream the frame itself: grab (after
// initCameraAnalysis), analyze, optionally send it as a JPEG (framed like
// sendPhotoBase64), then esp_camera_fb_return(). grab returns nullptr on
// failure.
camera_fb_t* grabAnalysisFrame();
RgbAverage analyzeFrame(camera_fb_t* fb);
void sendFrameAsJpeg(camera_fb_t* fb);
// Prints the "Center RGB: ..." line tools/capture_photo.py parses.
void printAnalysis(const RgbAverage& avg);
// void startCameraServer(httpd_handle_t* serverHandle);
extern uint8_t* jpegCopy;
extern size_t jpegLen;

#endif