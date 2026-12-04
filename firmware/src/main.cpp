#include <Arduino.h>

#include "settings.h"
#include "network.h"
#include "actions.h"
#include "leds.h"
#include "buttons.h"
#include "hardware/board.h"

#if defined(DEVICE_TYPE_BLIND)
    #include "blinds.h"
#elif defined(DEVICE_TYPE_LIGHT)
    #include "lights.h"
#endif

void setup() {
    Settings::setup();
    Hardware::setup();
    #if defined(DEVICE_TYPE_LIGHT)
        Lights::setup(); // Before the network, so the light is back right after a power cut
    #endif
    Network::setup();
}

void loop() {

    #if defined(DEVICE_TYPE_BLIND)
        const bool busy = !Blinds::isIdle();
    #else
        const bool busy = false;
    #endif

    Network::update(busy);

    /* Check inputs */
    Actions::check();

    /* Update interface */
    Leds::update();
    Buttons::update();

    /* Update device functions */
    #if defined(DEVICE_TYPE_BLIND)
        Blinds::update();
    #elif defined(DEVICE_TYPE_LIGHT)
        Lights::update();
    #endif

    Hardware::feedWatchdog();

    /* Give the CPU generous idle time so the WiFi modem stays in DTIM sleep.
     * 20 ms idle (50 Hz) halves CPU wakeups 24/7 while keeping 10 ms precision
     * while a blind motor is actively moving */
    delay(busy ? 10 : 20);
}
