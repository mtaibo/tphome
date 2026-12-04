#ifndef PINS_H
#define PINS_H

#include <stdint.h> // Lighter library than Arduino just for variable types

/* Bseed 1-gang light switch, Tuya T34 module (BK7231N). Pins read from the
 * factory firmware's user_param_key: LibreTiny's PIN_Pxx are the GPIO numbers */

#if !defined(DEVICE_TYPE_LIGHT)
    #error "Only the Bseed light switch is mapped on BK7231N so far"
#endif

namespace Pins {

    static constexpr uint8_t NO_PIN    = 255;

    // --- LEDS ---
    static constexpr uint8_t LED_STATE = 20; // On while the light is on (active high)
    static constexpr uint8_t LED_NET   = 7;  // Network status (active high)
    static constexpr uint8_t BACKLIGHT = 9;  // Backlight behind the glass (active low)

    // --- BUTTONS ---
    static constexpr uint8_t BTN_TOUCH = 8;  // Touch IC output, low while touched

    // --- RELAYS ---
    static constexpr uint8_t RELAY     = 24; // Light output (active high)

    // --- SENSORS ---
    static constexpr uint8_t ZERO_CROSS = 23; // Mains zero crossing, unused for now
}

#endif // PINS_H
