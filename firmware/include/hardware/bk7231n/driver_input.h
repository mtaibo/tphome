#ifndef BK7231N_DRIVER_INPUT_H
#define BK7231N_DRIVER_INPUT_H

/* Plain Arduino calls, the compile-time pin reader works on both chips */
#include "hardware/esp8266/driver_input.h"
#include "hardware/bk7231n/pinout.h"

/* Runtime-pin equivalent of InputPin, used by unified 1G/2G light switches
 * whose channel GPIOs come from FlashDB (BoardPins) */
class RuntimeInputPin {

  private:
    uint8_t  _pin = Pins::NO_PIN;
    uint16_t _maxTime = 500;
    bool     _wasPressed = false;
    bool     _waitingRelease = false;
    uint16_t _startTime = 0;

  public:
    void setup(uint8_t pin, uint16_t maxTime) {
        _pin = pin;
        _maxTime = maxTime;
        _wasPressed = false;
        _waitingRelease = false;
        _startTime = 0;
        if (_pin != Pins::NO_PIN) pinMode(_pin, INPUT_PULLUP);
    }

    inline uint8_t pin() const { return _pin; }
    inline bool isPressed() const { return _pin != Pins::NO_PIN && digitalRead(_pin) == LOW; }

    uint16_t getDuration() {
        if (_pin == Pins::NO_PIN) return 0;

        uint16_t now = (uint16_t)(millis() / 10);

        if (isPressed() && !_waitingRelease) {
            if (_wasPressed) {
                uint16_t duration = now - _startTime;
                if (duration > _maxTime) {
                    _waitingRelease = true;
                    return duration;
                }
            } else {
                _startTime = now;
                _wasPressed = true;
                _waitingRelease = false;
            }
        } else if (!isPressed() && _wasPressed) {
            uint16_t duration = now - _startTime;
            _startTime = 0;
            _wasPressed = false;
            _waitingRelease = false;
            return duration;
        }

        return 0;
    }
};

#endif // BK7231N_DRIVER_INPUT_H
