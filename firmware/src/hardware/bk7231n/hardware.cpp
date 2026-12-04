#if defined(DEVICE_HARDWARE_BK7231N)

#include <Arduino.h>
#include "hardware/bk7231n/hardware.h"

namespace Hardware {

    void setState(uint8_t pin, bool state) {
        switch (pin) {
            case Pins::LED_STATE: LedState::set(state); break;
            case Pins::LED_NET: LedNet::set(state); break;
        }
    }

    uint8_t resetReason() {
        switch (lt_get_reboot_reason()) {
            case REBOOT_REASON_HARDWARE: return 1;
            case REBOOT_REASON_CRASH:    return 2;
            case REBOOT_REASON_WATCHDOG: return 3;
            case REBOOT_REASON_SOFTWARE: return 4;
            case REBOOT_REASON_SLEEP_GPIO:
            case REBOOT_REASON_SLEEP_RTC:
            case REBOOT_REASON_SLEEP_USB: return 5;
            default: return 0; // Power on, brownout, unknown
        }
    }

    void restart() {
        lt_reboot();
    }

    void setup() {

        LedState::setup();
        LedNet::setup();
        Backlight::setup();

        BtnTouch::setup();

        Relay::setup();

        enableLight();
    }
}

#endif // DEVICE_HARDWARE_BK7231N
