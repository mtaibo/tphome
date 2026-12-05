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
        PRESET_BSEED_2G = 1,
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

    /* Verified 2026-12-04 from Bseed 1G factory firmware (MV-EU-LN-T1S-C, user_param_key) */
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

    /* Verified 2026-12-04/05 from Bseed 2G factory firmware (MV-EU-LN-T2S-C) & bench test:
     * P24 drives ch0 LED in hardware with Relay 1; P7 is dedicated network LED only */
    inline constexpr BoardPins bseed2G() {
        return {
            2,                   // channels
            7,                   // ledNet    (P7, network status LED only)
            9,                   // backlight (P9, active low)
            23,                  // zeroCross (P23)
            {6,  10},            // btn       (P6 = KEY1, P10 = KEY3 / shared with RX1)
            {NO_PIN, 22},        // led       (ch0 LED driven by P24/RL1 in HW, P22 = LED2)
            {24, 20}             // relay     (P24 = RL1, P20 = RL2)
        };
    }

    inline bool isValidBoard(const BoardPins& b) {
        return b.channels >= 1 && b.channels <= MAX_CHANNELS;
    }
}

#endif // PINS_H
