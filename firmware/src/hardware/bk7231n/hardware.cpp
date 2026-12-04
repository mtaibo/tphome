#if defined(DEVICE_HARDWARE_BK7231N)

#include <Arduino.h>
#include <libretiny.h>
#include "hardware/bk7231n/hardware.h"
#include "settings.h"

namespace Hardware {

    /* Factory Bseed user_param_key: zero_t = 4 ms (delays drive after zero-cross
     * pulse so the relay's ~5-6 ms mechanical travel closes right at the next
     * 50 Hz 10 ms zero crossing, eliminating contact arcing & supply EMI spikes) */
    static constexpr uint32_t ZERO_CROSS_WAIT_MS  = 16;   // 1.6 half-cycles (bench failsafe if no AC)
    static constexpr uint32_t ZERO_CROSS_DELAY_MS = 4;    // Tuya zero_t = 4 ms
    static constexpr uint32_t RELAY_STAGGER_MS    = 50;   // Never pull two 5V coils simultaneously on 2G
    static constexpr uint32_t WDT_TIMEOUT_MS      = 10000;

    static RuntimeInputPin _buttons[Pins::MAX_CHANNELS];
    static bool     _relayState[Pins::MAX_CHANNELS] = {};
    static uint32_t _lastRelaySwitchMs = 0;

    static volatile bool _zcSeen = false;

    static void onZeroCross() {
        _zcSeen = true;
    }

    static inline void writeOut(uint8_t pin, bool state, bool activeHigh = true) {
        if (pin == Pins::NO_PIN) return;
        digitalWrite(pin, (state == activeHigh) ? HIGH : LOW);
    }

    static inline void initOut(uint8_t pin, bool activeHigh = true) {
        if (pin == Pins::NO_PIN) return;
        pinMode(pin, OUTPUT);
        writeOut(pin, false, activeHigh);
    }

    RuntimeInputPin& btn(uint8_t ch) {
        return _buttons[ch < Pins::MAX_CHANNELS ? ch : 0];
    }

    void setRelay(uint8_t relayIdx, bool state) {
        if (relayIdx >= Pins::MAX_CHANNELS) return;
        const uint8_t pin = Settings::board.relay[relayIdx];
        if (pin == Pins::NO_PIN) return;

        /* Skip if relay is already in the requested state */
        if (_relayState[relayIdx] == state) return;

        /* Stagger coil switching on 2G so the 5V supply never sees two coil inrushes at once */
        const uint32_t sinceLast = millis() - _lastRelaySwitchMs;
        if (_lastRelaySwitchMs != 0 && sinceLast < RELAY_STAGGER_MS) {
            delay(RELAY_STAGGER_MS - sinceLast);
        }

        /* On-demand zero-cross sync: IRQ is attached ONLY for this <=16 ms window,
         * so 24/7 idle CPU has zero 100 Hz interrupt wakeups */
        const uint8_t zcPin = Settings::board.zeroCross;
        if (zcPin != Pins::NO_PIN) {
            _zcSeen = false;
            attachInterrupt(digitalPinToInterrupt(zcPin), onZeroCross, FALLING);
            const uint32_t start = millis();
            while (!_zcSeen && (millis() - start) < ZERO_CROSS_WAIT_MS) {
                delay(1);
            }
            detachInterrupt(digitalPinToInterrupt(zcPin));
            if (_zcSeen) {
                delay(ZERO_CROSS_DELAY_MS);
            }
        }

        writeOut(pin, state, true);
        _relayState[relayIdx] = state;
        _lastRelaySwitchMs = millis();
    }

    void relaysOff() {
        for (uint8_t i = 0; i < Pins::MAX_CHANNELS; ++i) setRelay(i, false);
    }

    void enableLight()  { writeOut(Settings::board.backlight, true,  false); }
    void disableLight() { writeOut(Settings::board.backlight, false, false); }

    void setState(uint8_t pin, bool state) {
        if (pin == Pins::NO_PIN) return;
        if (pin == Settings::board.ledNet) { writeOut(pin, state, true); return; }
        for (uint8_t i = 0; i < Pins::MAX_CHANNELS; ++i) {
            if (pin == Settings::board.led[i]) { writeOut(pin, state, true); return; }
        }
    }

    uint8_t resetReason() {
        switch (lt_get_reboot_reason()) {
            case REBOOT_REASON_HARDWARE:  return 1;
            case REBOOT_REASON_CRASH:     return 2;
            case REBOOT_REASON_WATCHDOG:  return 3;
            case REBOOT_REASON_SOFTWARE:  return 4;
            case REBOOT_REASON_SLEEP_GPIO:
            case REBOOT_REASON_SLEEP_RTC:
            case REBOOT_REASON_SLEEP_USB: return 5;
            default: return 0; // Power on, brownout, unknown
        }
    }

    void restart() {
        lt_reboot();
    }

    void feedWatchdog() {
        lt_wdt_feed();
    }

    void pauseWatchdog() {
        lt_wdt_disable();
    }

    void resumeWatchdog() {
        lt_wdt_enable(WDT_TIMEOUT_MS);
    }

    void setup() {
        const auto& b = Settings::board;

        initOut(b.ledNet, true);
        initOut(b.backlight, false);
        if (b.zeroCross != Pins::NO_PIN) pinMode(b.zeroCross, INPUT_PULLUP);

        for (uint8_t i = 0; i < Pins::MAX_CHANNELS; ++i) {
            const bool active = i < b.channels;
            initOut(active ? b.led[i] : Pins::NO_PIN, true);
            initOut(active ? b.relay[i] : Pins::NO_PIN, true);
            _relayState[i] = false;
            _buttons[i].setup(active ? b.btn[i] : Pins::NO_PIN, Defaults::LONG_PULSE);
        }

        enableLight();
        lt_wdt_enable(WDT_TIMEOUT_MS);
    }
}

#endif // DEVICE_HARDWARE_BK7231N
