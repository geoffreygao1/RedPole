#include <Arduino.h>
#include "led_handler.h"
#include "esp_timer.h"

static esp_timer_handle_t g_cutoffTimer = nullptr;

// Runs in the esp_timer task, not in loop(): so the LED goes off at the hard
// limit even when loop() is stuck in a network or camera call.
static void cutoffCallback(void*) {
    ledOff();
}

void initLed() {
    pinMode(LED_GATE_PIN, OUTPUT);
    ledOff();
    esp_timer_create_args_t args = {};
    args.callback = cutoffCallback;
    args.name = "led_cutoff";
    esp_timer_create(&args, &g_cutoffTimer);
}

void ledOn() {
    digitalWrite(LED_GATE_PIN, LED_ACTIVE_HIGH ? HIGH : LOW);
    if (g_cutoffTimer != nullptr) {
        esp_timer_stop(g_cutoffTimer);  // restart the limit from now (error if not running: fine)
        esp_timer_start_once(g_cutoffTimer, (uint64_t)LED_MAX_ON_MS * 1000);
    }
}

void IRAM_ATTR ledOff() {
    digitalWrite(LED_GATE_PIN, LED_ACTIVE_HIGH ? LOW : HIGH);
}
