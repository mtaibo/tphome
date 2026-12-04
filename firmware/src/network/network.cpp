#include <Arduino.h>

#include "network.h"
#include "settings.h"
#include "commands.h"
#include "station.h"
#include "mqtt.h"
#include "mode.h"
#include "leds.h"

namespace Network {

    /* Reboot after this long without WiFi + MQTT, the ESP8266 WiFi stack
     * sometimes gets stuck and only a restart brings it back */
    static constexpr uint32_t OFFLINE_REBOOT = 15UL * 60UL * 1000UL; // 15 min

    static uint32_t _lastOnline = 0;

    void setup() {
        /* First, so a locked switch turns its backlight off before WiFi starts */
        Mode::set(Settings::locked ? Mode::LOCKED : Mode::NORMAL);
        Wifi::setup();
        Mqtt::setup();
        Mqtt::setCallback(Commands::callback);
    }

    bool isConnected() {
        return (Wifi::isConnected() && Mqtt::isConnected());
    }

    void update(bool busy) {

        bool hadWifi = Wifi::isConnected();
        Wifi::update();

        if (Wifi::isConnected()) {
            Mqtt::update(busy);
            if (Mqtt::isConnected()) Commands::update();
        }
        else if (hadWifi) Mqtt::drop();

        uint32_t now = millis();
        if (isConnected()) _lastOnline = now;
        else if (!busy && !Mode::is(Mode::Value::CONNECTION) && now - _lastOnline >= OFFLINE_REBOOT) Settings::reboot();

        #if defined(DEVICE_TYPE_BLIND)

            if (Mode::is(Mode::Value::NORMAL)) {
                if (isConnected()) Leds::set(Pins::LED_GREEN, Leds::OFF);
                else Leds::set(Pins::LED_GREEN, Leds::ON);
            }

            if (Mode::is(Mode::Value::CONNECTION)) {
                if (Wifi::isConnected()) Leds::set(Pins::LED_MID, Leds::BLUE);
                else Leds::set(Pins::LED_MID, Leds::RED);

                if (Mqtt::isConnected()) Leds::set(Pins::LED_BTM, Leds::BLUE);
                else Leds::set(Pins::LED_BTM, Leds::RED);
            }

        #elif defined(DEVICE_TYPE_LIGHT)

            /* One network led: in normal mode on while offline, like the blinds' green one.
             * In connection mode it blinks fast without WiFi, slow without MQTT, solid when both are up */
            static int8_t shown = -1; // Blinking restarts on every Leds::set, only set it on changes

            if (Mode::is(Mode::Value::NORMAL)) {
                shown = -1;
                Leds::set(Pins::LED_NET, isConnected() ? Leds::OFF : Leds::ON);
            }

            else if (Mode::is(Mode::Value::CONNECTION)) {
                const int8_t status = isConnected() ? 2 : Wifi::isConnected() ? 1 : 0;
                if (status != shown) {
                    shown = status;
                    if (status == 2) Leds::set(Pins::LED_NET, Leds::ON);
                    else Leds::set(Pins::LED_NET, Leds::BLINK, status == 1 ? Leds::SLOW : Leds::FAST);
                }
            }

            else shown = -1;

        #endif
    }
}
