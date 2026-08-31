#ifndef CAMERA_HANDLER_H
#define CAMERA_HANDLER_H

#include <esp_http_server.h>

// Radius of the circular sampling region used by captureAndAnalyzeCenterColor,
// as a fraction of min(frame width, frame height). At 0.5 the circle just
// reaches the frame's shorter edge (radius == half the SVGA frame height) --
// check the --mode analyze ROI overlay after changing this to confirm it
// still stays clear of the bright aperture-edge ring (light-pipe bleed)
// identified during exposure tuning.
#define ANALYSIS_ROI_RADIUS_FRACTION 0.5f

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