#include <Arduino.h>
#include "led_handler.h"

void initLed() {
    pinMode(LED_GATE_PIN, OUTPUT);
    ledOff();
}

void ledOn() {
    digitalWrite(LED_GATE_PIN, LED_ACTIVE_HIGH ? HIGH : LOW);
}

void IRAM_ATTR ledOff() {
    digitalWrite(LED_GATE_PIN, LED_ACTIVE_HIGH ? LOW : HIGH);
}
