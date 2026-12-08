#ifndef LED_HANDLER_H
#define LED_HANDLER_H

#include <Arduino.h>  // for IRAM_ATTR

// Set to false if the MOSFET driver turns the LED on when the gate pin is
// driven LOW instead of HIGH -- flip this one constant, nothing else.
#define LED_ACTIVE_HIGH true

#define LED_GATE_PIN 1  // D0

// Hard limit on one continuous "on", so a held button (or a stuck call) can't
// overheat the part. ledOn() starts a timer that turns the LED off this long
// after it was last switched on, whatever the rest of the firmware is doing.
#define LED_MAX_ON_MS 5000

void initLed();
void ledOn();
// IRAM_ATTR: called from the button-release interrupt (see main.cpp), which
// needs this code resident in IRAM rather than flash-cached, since it can
// fire during a flash operation (e.g. mid-camera-capture) where flash-cached
// code isn't safely executable.
void IRAM_ATTR ledOff();

#endif
