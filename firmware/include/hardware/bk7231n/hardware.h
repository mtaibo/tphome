#ifndef HARDWARE_H
#define HARDWARE_H

#include "defaults.h"
#include "hardware/bk7231n/pinout.h"
#include "hardware/bk7231n/driver_input.h"
#include "hardware/bk7231n/driver_output.h"
#include "hardware/bk7231n/driver_wifi.h"

namespace Hardware { // Hardware for BK7231N (LibreTiny)

    // --- BUTTONS (runtime, 1G or 2G from Settings::board) ---
    RuntimeInputPin& btn(uint8_t ch);

    // --- RELAYS ---
    void setRelay(uint8_t relayIdx, bool state);
    void relaysOff();
    bool hasPendingRelays();
    void update();

    // --- LIGHT CONTROL (backlight, active low) ---
    void enableLight();
    void disableLight();

    // --- LED CONTROL ---
    void setState(uint8_t pin, bool state);

    // --- SYSTEM ---
    /* Why the chip last started, in the ESP8266 codes the API decodes: 0 power on,
     * 1 hw watchdog, 2 exception, 3 sw watchdog, 4 software restart, 5 sleep wake */
    uint8_t resetReason();
    void restart();
    void feedWatchdog();
    void pauseWatchdog();
    void resumeWatchdog();

    // --- GLOBAL SETUP ---
    void setup();
}

#endif // HARDWARE_H
