#ifndef PINS_H
#define PINS_H

#include <stdint.h> // Lighter library than Arduino just for variable types

/* Bseed light switches (1G / 2G), Tuya T34 module (BK7231N).
 * LibreTiny's PIN_Pxx values match the raw GPIO numbers.
 * Pins are stored in FlashDB (BoardPins) so a single firmware binary serves
 * both 1-gang and 2-gang switches without recompiling */

#if !defined(DEVICE_TYPE_LIGHT)
    #error "Only the Bseed light switch is mapped on BK7231N so far"
#endif

namespace Pins {

    static constexpr uint8_t MAX_CHANNELS = 2;
    static constexpr uint8_t NO_PIN       = 255;

    enum BoardPreset : uint8_t {
        PRESET_BSEED_1G = 0,
        PRESET_BSEED_2G = 1, // Placeholder until first 2G factory dump confirms pins
    };

    struct __attribute__((__packed__)) BoardPins {
        uint8_t channels;                // 1 or 2
        uint8_t ledNet;                  // Network status LED (active high)
        uint8_t backlight;               // Glass backlight (active low)
        uint8_t zeroCross;               // Mains zero crossing (unused for now)
        uint8_t btn[MAX_CHANNELS];       // Touch IC outputs (active low)
        uint8_t led[MAX_CHANNELS];       // Per-channel state LEDs (active high)
        uint8_t relay[MAX_CHANNELS];     // Per-channel relays (active high)
    };

    static_assert(sizeof(BoardPins) == 10, "BoardPins must be 10 bytes");

    /* Verified 2026-12-04 from Bseed 1G factory firmware (user_param_key) */
    inline constexpr BoardPins bseed1G() {
        return {
            1,                   // channels
            7,                   // ledNet    (P7)
            9,                   // backlight (P9, active low)
            23,                  // zeroCross (P23)
            {8,  NO_PIN},        // btn       (P8, unused)
            {20, NO_PIN},        // led       (P20, unused)
            {24, NO_PIN}         // relay     (P24, unused)
        };
    }

    inline bool isValidBoard(const BoardPins& b) {
        return b.channels >= 1 && b.channels <= MAX_CHANNELS;
    }
}

#endif // PINS_H
