#include <Arduino.h>

#include "network.h"
#include "settings.h"
#include "commands.h"
#include "station.h"
#include "mqtt.h"
#include "mode.h"
#include "leds.h"

#if defined(DEVICE_TYPE_LIGHT)
    #include "peer.h"
    #include "lights.h"
    #include "buttons.h"
#endif
#include "hardware/board.h"

namespace Network {

    #if defined(DEVICE_TYPE_BLIND)
        /* Reboot after this long without WiFi + MQTT, the ESP8266 WiFi stack
         * sometimes gets stuck and only a restart brings it back */
        static constexpr uint32_t OFFLINE_REBOOT = 15UL * 60UL * 1000UL; // 15 min
        static uint32_t _lastOnline = 0;
    #endif

    void setup() {
        /* First, so a locked switch turns its backlight off before WiFi starts */
        Mode::set(Settings::locked ? Mode::LOCKED : Mode::NORMAL);
        Wifi::setup();
        Mqtt::setup();
        Mqtt::setCallback(Commands::callback);
        #if defined(DEVICE_TYPE_LIGHT)
            Peer::setup();
        #endif
    }

    bool isConnected() {
        return (Wifi::isConnected() && Mqtt::isConnected());
    }

    void update(bool busy) {

        const bool hadWifi = Wifi::isConnected();
        const bool hadMqtt = Mqtt::isConnected();
        Wifi::update();

        if (Wifi::isConnected()) {
            if (!hadWifi) Mqtt::resetBackoff();
            Mqtt::update(busy);
            Hardware::Wifi::setPowerSave(Mqtt::isConnected());
            if (Mqtt::isConnected()) {
                /* Re-sync TPCloud immediately when MQTT comes back after an outage */
                if (!hadMqtt) Commands::publishState();
                Commands::update();
            }
        }
        else if (hadWifi) Mqtt::drop();

        #if defined(DEVICE_TYPE_LIGHT)
            Peer::update();
        #endif

        #if defined(DEVICE_TYPE_BLIND)

            uint32_t now = millis();
            if (isConnected()) _lastOnline = now;
            else if (!busy && !Mode::is(Mode::Value::CONNECTION) && now - _lastOnline >= OFFLINE_REBOOT) Settings::reboot();

            static int8_t shownNormal = -1;
            static int8_t shownConn   = -1;

            if (Mode::is(Mode::Value::NORMAL)) {
                shownConn = -1;
                const int8_t online = isConnected() ? 1 : 0;
                if (online != shownNormal) {
                    shownNormal = online;
                    Leds::set(Pins::LED_GREEN, online ? Leds::OFF : Leds::ON);
                }
            }

            else if (Mode::is(Mode::Value::CONNECTION)) {
                shownNormal = -1;
                const int8_t status = (Wifi::isConnected() ? 1 : 0) | (Mqtt::isConnected() ? 2 : 0);
                if (status != shownConn) {
                    shownConn = status;
                    Leds::set(Pins::LED_MID, (status & 1) ? Leds::BLUE : Leds::RED);
                    Leds::set(Pins::LED_BTM, (status & 2) ? Leds::BLUE : Leds::RED);
                }
            }

            else { shownNormal = -1; shownConn = -1; }

        #elif defined(DEVICE_TYPE_LIGHT)

            /* One network led: in normal mode on while offline, like the blinds' green one.
             * In connection mode it blinks fast without WiFi, slow without MQTT, solid when both are up */
            static int8_t shownNormal = -1;
            static int8_t shownConn   = -1; // Blinking restarts on every Leds::set, only set it on changes
            const uint8_t netLed = Settings::board.ledNet;

            if (Mode::is(Mode::Value::NORMAL)) {
                shownConn = -1;
                /* 0 = offline (LED on), 1 = online (LED off), 2 = 2 s scene armed (red LED on) */
                const int8_t normalState = Buttons::isSceneArmed() ? 2 : (isConnected() ? 1 : 0);
                if (normalState != shownNormal) {
                    shownNormal = normalState;
                    if (normalState == 1) {
                        bool shared = false;
                        for (uint8_t ch = 0; ch < Settings::board.channels && ch < Settings::MAX_CHANNELS; ++ch) {
                            if (Settings::board.led[ch] == netLed) shared = true;
                        }
                        if (shared) Lights::showState();
                        else Leds::set(netLed, Leds::OFF);
                    } else {
                        Leds::set(netLed, Leds::ON);
                    }
                }
            }

            else if (Mode::is(Mode::Value::CONNECTION)) {
                shownNormal = -1;
                const int8_t status = isConnected() ? 2 : Wifi::isConnected() ? 1 : 0;
                if (status != shownConn) {
                    shownConn = status;
                    if (status == 2) Leds::set(netLed, Leds::ON);
                    else Leds::set(netLed, Leds::BLINK, status == 1 ? Leds::SLOW : Leds::FAST);
                }
            }

            else { shownNormal = -1; shownConn = -1; }

        #endif
    }
}
