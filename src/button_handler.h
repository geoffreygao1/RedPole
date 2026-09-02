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

private:
    int _pin;
    unsigned long _debounceMs;
    bool _debouncedState;
    bool _lastRawState;
    unsigned long _lastChangeTime;
    bool _pressEventPending;
};

#endif
