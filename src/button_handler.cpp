#include "button_handler.h"

TriggerButton::TriggerButton(int pin, unsigned long debounceMs)
    : _pin(pin), _debounceMs(debounceMs),
      _debouncedState(false), _lastRawState(false),
      _lastChangeTime(0), _pressEventPending(false)
{
}

void TriggerButton::begin() {
    pinMode(_pin, INPUT_PULLUP);
    // INPUT_PULLUP: unpressed reads HIGH, pressed (grounded) reads LOW.
    bool raw = (digitalRead(_pin) == LOW);
    _lastRawState = raw;
    _debouncedState = raw;
    _lastChangeTime = millis();
}

void TriggerButton::update() {
    bool raw = (digitalRead(_pin) == LOW);  // true = pressed

    if (raw != _lastRawState) {
        _lastRawState = raw;
        _lastChangeTime = millis();
    }

    if (raw != _debouncedState && (millis() - _lastChangeTime) >= _debounceMs) {
        bool wasPressedBefore = _debouncedState;
        _debouncedState = raw;
        if (!wasPressedBefore && _debouncedState) {
            _pressEventPending = true;
        }
    }
}

bool TriggerButton::isPressed() const {
    return _debouncedState;
}

bool TriggerButton::wasPressed() {
    if (_pressEventPending) {
        _pressEventPending = false;
        return true;
    }
    return false;
}

bool TriggerButton::isPhysicallyPressed() const {
    return digitalRead(_pin) == LOW;
}
