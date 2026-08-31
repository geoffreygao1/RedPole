#ifndef CAMERA_HANDLER_H
#define CAMERA_HANDLER_H

#include <esp_http_server.h>

// Radius of the circular sampling region used by captureAndAnalyzeCenterColor,
// as a fraction of min(frame width, frame height). 0.25 keeps the sampled
// area away from the bright aperture-edge ring (light-pipe bleed) seen
// during exposure tuning.
#define ANALYSIS_ROI_RADIUS_FRACTION 0.25f

struct RgbAverage {
    float r, g, b;
    uint32_t sampleCount;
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