#ifndef CAMERA_HANDLER_H
#define CAMERA_HANDLER_H

#include <esp_http_server.h>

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

void initCamera();
void initCameraAnalysis();
void deinitCamera();
void capturePhotoToRAM();
void sendPhotoBase64();
RgbAverage captureAndAnalyzeCenterColor(float radiusFraction);
// void startCameraServer(httpd_handle_t* serverHandle);
extern uint8_t* jpegCopy;
extern size_t jpegLen;

#endif