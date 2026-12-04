#ifndef DRIVER_OUTPUT_H
#define DRIVER_OUTPUT_H

#include <Arduino.h>

/* _activeHigh: false for outputs that turn on with a low level (the backlight) */
template <uint8_t _pin, bool _activeHigh = true>

class OutputPin {
  public:
    static void setup() {pinMode(_pin, OUTPUT); off();}
    static inline void on() {digitalWrite(_pin, _activeHigh ? HIGH : LOW);}
    static inline void off() {digitalWrite(_pin, _activeHigh ? LOW : HIGH);}
    static inline void set(bool state) {state ? on() : off();}
};

#endif // DRIVER_OUTPUT_H
