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

    /* Check inputs first so button presses take effect in the same loop cycle */
    Buttons::update();
    Actions::check();

    Network::update(busy);

    /* Update device functions and non-blocking hardware queues */
    #if defined(DEVICE_TYPE_BLIND)
        Blinds::update();
    #elif defined(DEVICE_TYPE_LIGHT)
        Lights::update();
        Hardware::update();
    #endif

    /* Update interface LEDs after logic/network changes */
    Leds::update();

    Hardware::feedWatchdog();

    /* Give the CPU generous idle time so the WiFi modem stays in DTIM sleep.
     * Drop to 5 ms while a touch or staggered relay is active for crisp responsiveness */
    #if defined(DEVICE_TYPE_LIGHT)
        const bool responsive = Buttons::isAnyPressed() || Hardware::hasPendingRelays();
        delay(responsive ? 5 : 20);
    #else
        delay(busy ? 10 : 20);
    #endif
}
