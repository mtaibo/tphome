#ifndef HARDWARE_H
#define HARDWARE_H

#include "defaults.h"
#include "hardware/bk7231n/pinout.h"
#include "hardware/bk7231n/driver_input.h"
#include "hardware/bk7231n/driver_output.h"
#include "hardware/bk7231n/driver_wifi.h"

namespace Hardware { // Hardware for BK7231N (LibreTiny)

    // --- BUTTONS ---
    using BtnTouch = InputPin<Pins::BTN_TOUCH, Defaults::LONG_PULSE>;

    // --- LEDS ---
    using LedState  = OutputPin<Pins::LED_STATE>;
    using LedNet    = OutputPin<Pins::LED_NET>;
    using Backlight = OutputPin<Pins::BACKLIGHT, false>;

    // --- RELAYS ---
    using Relay = OutputPin<Pins::RELAY>;

    inline void relaysOff() {Relay::off();}

    // --- LIGHT CONTROL (backlight) ---
    inline void enableLight() {Backlight::on();}
    inline void disableLight() {Backlight::off();}

    // --- LED CONTROL ---
    void setState(uint8_t pin, bool state);

    // --- SYSTEM ---
    /* Why the chip last started, in the ESP8266 codes the API decodes: 0 power on,
     * 1 hw watchdog, 2 exception, 3 sw watchdog, 4 software restart, 5 sleep wake */
    uint8_t resetReason();
    void restart();

    // --- GLOBAL SETUP ---
    void setup();
}

#endif // HARDWARE_H
