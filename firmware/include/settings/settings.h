#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdint.h> // Module for uint8_t and uint16_t
#include "defaults.h"

namespace Settings {

    struct __attribute__((__packed__)) Config {

        // Identity
        char deviceID[Sizes::ID];

        // WiFi
        char wifiSSID[Sizes::WIFI];
        char wifiPass[Sizes::WIFI];

        // MQTT
        char mqttIP[Sizes::MQTT];
        char mqttUser[Sizes::MQTT];
        char mqttPass[Sizes::MQTT];
        uint16_t mqttPort;

        // Firmware version
        uint8_t version[Sizes::VERSION];
    };

    #if defined(DEVICE_TYPE_BLIND)

        struct __attribute__((__packed__)) Prefs {
            uint16_t upTime;
            uint16_t downTime;
            uint16_t downPosition;
            bool invertedRelays;
        };

        struct __attribute__((__packed__)) State {
            uint16_t currentPosition;
        };

    #elif defined(DEVICE_TYPE_LIGHT)

        /* What the light does when the switch powers up */
        enum PowerOn : uint8_t { POWER_ON_OFF = 0, POWER_ON_ON = 1, POWER_ON_LAST = 2 };

        struct __attribute__((__packed__)) Prefs {
            uint8_t powerOn;
        };

        struct __attribute__((__packed__)) State {
            uint8_t on;
        };

    #endif

    extern Config config;
    extern Prefs prefs;
    extern State state;

    /* Admin lock: no movement, no buttons and every led off. Only an admin
     * can clear it from tphome, so it is kept in flash across reboots */
    extern bool locked;

    void reboot();
    void reset();
    void defaults();

    void saveState();
    void saveLock();

    void save();
    void load();
    void setup();
}

#endif // SETTINGS_H