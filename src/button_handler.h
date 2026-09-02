#ifndef BUTTON_HANDLER_H
#define BUTTON_HANDLER_H

#include <Arduino.h>

class TriggerButton {
public:
    TriggerButton(int pin, unsigned long debounceMs);

    void begin();
    void update();
    bool isPressed() const;
    bool wasPressed();
    // Direct, non-debounced read of the pin RIGHT NOW -- deliberately bypasses
    // the cached debounced state, which only updates inside update() and goes
    // stale during a long blocking operation (e.g. a capture sequence) that
    // doesn't call update() again until it returns. Use this, not isPressed(),
    // for safety-critical "is it still physically held" checks mid-sequence --
    // erring toward reporting "released" (and cutting power) is the safe
    // default here, not erring toward "still held."
    bool isPhysicallyPressed() const;

private:
    int _pin;
    unsigned long _debounceMs;
    bool _debouncedState;
    bool _lastRawState;
    unsigned long _lastChangeTime;
    bool _pressEventPending;
};

#endif
