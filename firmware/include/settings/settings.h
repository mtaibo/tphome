#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdint.h> // Module for uint8_t and uint16_t
#include "defaults.h"

#if defined(DEVICE_TYPE_LIGHT) && defined(DEVICE_HARDWARE_BK7231N)
    #include "hardware/bk7231n/pinout.h"
#endif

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

        static constexpr uint8_t MAX_CHANNELS = Pins::MAX_CHANNELS;

        /* What a MASTER channel does when the switch powers up */
        enum PowerOn : uint8_t { POWER_ON_OFF = 0, POWER_ON_ON = 1, POWER_ON_LAST = 2 };

        /* Role of each physical touch button on a 1G/2G switch */
        enum ChannelRole : uint8_t {
            ROLE_OFF       = 0, // Unused / disabled channel
            ROLE_MASTER    = 1, // Drives local relayIdx and broadcasts STATE to peers
            ROLE_SATELLITE = 2, // No local relay load; sends TOGGLE to lightId and mirrors LED
        };

        static constexpr uint8_t CH_FLAG_LOCKED = 0x01; // Per-light admin lock

        struct __attribute__((__packed__)) ChannelBinding {
            uint16_t lightId;   // Logical light ID: (zone << 8) | device, e.g. 0x0502 = L0502
            uint8_t  role;      // ChannelRole
            uint8_t  relayIdx;  // Local relay index (0..1) or 0xFF if none
            uint8_t  powerOn;   // PowerOn
            uint8_t  flags;     // CH_FLAG_*
        };

        static_assert(sizeof(ChannelBinding) == 6, "ChannelBinding must be 6 bytes");

        struct __attribute__((__packed__)) Prefs {
            ChannelBinding ch[MAX_CHANNELS];
        };

        struct __attribute__((__packed__)) State {
            uint8_t on[MAX_CHANNELS];
        };

        extern Pins::BoardPins board;
        extern uint8_t scenes[MAX_CHANNELS]; // 0 = no scene, 1..255 = scene ID on 2s hold
        void saveBoard();
        void savePrefs();
        void saveScenes();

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
    void markStateDirty();
    void flushStateIfDue();
    void saveLock();

    void save();
    void load();
    void setup();
}

#endif // SETTINGS_H
