#ifndef LED_HANDLER_H
#define LED_HANDLER_H

// Set to false if the MOSFET driver turns the LED on when the gate pin is
// driven LOW instead of HIGH -- flip this one constant, nothing else.
#define LED_ACTIVE_HIGH true

#define LED_GATE_PIN 2  // D1

void initLed();
void ledOn();
void ledOff();

#endif
