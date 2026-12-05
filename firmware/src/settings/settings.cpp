#include <Arduino.h>

#include "settings.h"
#include "defaults.h"
#include "leds.h"
#include "mqtt.h"
#include "diagnostics.h"
#include "hardware/board.h"
#if defined(DEVICE_TYPE_LIGHT)
    #include "peer.h"
#endif

#if defined(DEVICE_HARDWARE_ESP8266)
    #include <Preferences.h> // Lib to save information on flash memory
#else
    #include "hardware/bk7231n/storage.h"
    using Preferences = KvStorage;
#endif

namespace Settings {

    Config config;
    Prefs prefs;
    State state;
    bool locked = false;

    #if defined(DEVICE_TYPE_LIGHT)
        Pins::BoardPins board = Pins::bseed1G();
        uint8_t scenes[MAX_CHANNELS] = {0, 0};
    #endif

    Preferences storage;

    static constexpr uint32_t STATE_SAVE_DELAY_MS = 1500;
    static bool     _stateDirty   = false;
    static uint32_t _stateDirtyAt = 0;

    #if defined(DEVICE_TYPE_LIGHT)
        /* Parse "Lzzdd" into packed 16-bit ID (zone << 8 | device), 0 if not a light ID */
        static uint16_t parseLightId(const char* id) {
            if (!id || strlen(id) < 5 || id[0] != 'L') return 0;
            const uint8_t zone = (uint8_t)((id[1] - '0') * 10 + (id[2] - '0'));
            const uint8_t dev  = (uint8_t)((id[3] - '0') * 10 + (id[4] - '0'));
            return (uint16_t)((zone << 8) | dev);
        }

        static void initLightDefaults(uint8_t powerOn0, uint8_t on0) {
            memset(&prefs, 0, sizeof(Prefs));
            memset(&state, 0, sizeof(State));

            prefs.ch[0] = {
                parseLightId(config.deviceID),
                ROLE_MASTER,
                0,
                powerOn0 <= POWER_ON_LAST ? powerOn0 : Defaults::POWER_ON,
                0
            };

            if (board.channels >= 2) {
                prefs.ch[1] = {0, ROLE_MASTER, 1, Defaults::POWER_ON, 0};
            } else {
                prefs.ch[1] = {0, ROLE_OFF, 0xFF, Defaults::POWER_ON, 0};
            }

            state.on[0] = on0 ? 1 : 0;
            state.on[1] = 0;
        }
    #endif

    void reboot() {
        #if defined(DEVICE_TYPE_BLIND)
            Hardware::relaysOff(); // Never leave a motor running through the wait below
        #endif
        if (_stateDirty) saveState();
        Leds::off();
        /* Let any final MQTT ack/info flush, then turn off the radios before rebooting */
        delay(100);
        Mqtt::drop();
        #if defined(DEVICE_TYPE_LIGHT)
            Peer::pauseForOta();
        #endif
        Hardware::Wifi::sleep();
        for (uint8_t i = 0; i < 10; ++i) {
            Hardware::feedWatchdog();
            delay(100);
        }
        Hardware::restart();
    }

    // Clear every division on the storage to set
    // default settings again
    void reset() {
        storage.begin("storage", false);
        storage.clear();
        storage.end();
        reboot();
    }

    void defaults() {

        /* --------------   Identification  -------------- */
        uint8_t mac[6];
        Hardware::Wifi::macAddress(mac);
        snprintf(config.deviceID, Sizes::ID, "%02X%02X", mac[4], mac[5]);

        /* -----------------   Network   ----------------- */
        strlcpy(config.wifiSSID, WIFI_SSID, Sizes::WIFI);
        strlcpy(config.wifiPass, WIFI_PASS, Sizes::WIFI);
        strlcpy(config.mqttIP, MQTT_IP, Sizes::MQTT);
        strlcpy(config.mqttUser, MQTT_USER, Sizes::MQTT);
        strlcpy(config.mqttPass, MQTT_PASS, Sizes::MQTT);
        config.mqttPort = MQTT_PORT;

        /* --------  Preferences & Initial State  -------- */
        #if defined(DEVICE_TYPE_BLIND)
            prefs.upTime = Defaults::UP_TIME;
            prefs.downTime = Defaults::DOWN_TIME;
            prefs.downPosition = Defaults::DOWN_POSITION;
            prefs.invertedRelays = Defaults::INVERTED_RELAYS;
            state.currentPosition = Defaults::START_POSITION;
        #elif defined(DEVICE_TYPE_LIGHT)
            board = Pins::bseed1G();
            scenes[0] = 0;
            scenes[1] = 0;
            initLightDefaults(Defaults::POWER_ON, 0);
            saveBoard();
            saveScenes();
        #endif

        save();
    }

    // Save only the state settings struct, this function will be called just when
    // the blind stops or a light with POWER_ON_LAST changes state
    void saveState() {
        _stateDirty = false;
        State storedState;
        storage.begin("storage", false);
        size_t sz = storage.getBytes("s", &storedState, sizeof(State));
        if (sz != sizeof(State) || memcmp(&state, &storedState, sizeof(State)) != 0) {
            storage.putBytes("s", &state, sizeof(State));
            Diagnostics::flashWrites++;
        }
        storage.end();
    }

    void markStateDirty() {
        _stateDirty = true;
        _stateDirtyAt = millis();
    }

    void flushStateIfDue() {
        if (_stateDirty && (millis() - _stateDirtyAt) >= STATE_SAVE_DELAY_MS) {
            saveState();
        }
    }

    /* Its own key, so devices from before the lock keep their stored settings */
    void saveLock() {
        storage.begin("storage", false);
        if (storage.getBool("l", false) != locked) {
            storage.putBool("l", locked);
            Diagnostics::flashWrites++;
        }
        storage.end();
    }

    #if defined(DEVICE_TYPE_LIGHT)
        void saveBoard() {
            Pins::BoardPins storedBoard;
            storage.begin("storage", false);
            size_t sz = storage.getBytes("b", &storedBoard, sizeof(Pins::BoardPins));
            if (sz != sizeof(Pins::BoardPins) || memcmp(&board, &storedBoard, sizeof(Pins::BoardPins)) != 0) {
                storage.putBytes("b", &board, sizeof(Pins::BoardPins));
                Diagnostics::flashWrites++;
            }
            storage.end();
        }

        void savePrefs() {
            Prefs storedPrefs;
            storage.begin("storage", false);
            size_t sz = storage.getBytes("p", &storedPrefs, sizeof(Prefs));
            if (sz != sizeof(Prefs) || memcmp(&prefs, &storedPrefs, sizeof(Prefs)) != 0) {
                storage.putBytes("p", &prefs, sizeof(Prefs));
                Diagnostics::flashWrites++;
            }
            storage.end();
        }

        void saveScenes() {
            uint8_t stored[MAX_CHANNELS] = {0, 0};
            storage.begin("storage", false);
            size_t sz = storage.getBytes("x", stored, sizeof(stored));
            if (sz != sizeof(stored) || memcmp(scenes, stored, sizeof(stored)) != 0) {
                storage.putBytes("x", scenes, sizeof(scenes));
                Diagnostics::flashWrites++;
            }
            storage.end();
        }
    #endif

    void save() {

        // Temp variables to store current config and prefs on the flash memory
        Config storedConfig;
        Prefs storedPrefs;
        State storedState;

        storage.begin("storage", false); // Open storage on write mode (false)

        size_t szC = storage.getBytes("c", &storedConfig, sizeof(Config));
        size_t szP = storage.getBytes("p", &storedPrefs, sizeof(Prefs));
        size_t szS = storage.getBytes("s", &storedState, sizeof(State));

        // Save every settings division to storage only if the data actually changed
        if (szC != sizeof(Config) || memcmp(&config, &storedConfig, sizeof(Config)) != 0) {
            storage.putBytes("c", &config, sizeof(Config));
            Diagnostics::flashWrites++;
        }

        if (szP != sizeof(Prefs) || memcmp(&prefs, &storedPrefs, sizeof(Prefs)) != 0) {
            storage.putBytes("p", &prefs, sizeof(Prefs));
            Diagnostics::flashWrites++;
        }

        if (szS != sizeof(State) || memcmp(&state, &storedState, sizeof(State)) != 0) {
            storage.putBytes("s", &state, sizeof(State));
            Diagnostics::flashWrites++;
        }

        storage.end();
    }

    void load() {

        // Open storage on flash memory on read-only mode (true)
        storage.begin("storage", true);

        size_t sizeConfig = storage.getBytes("c", &config, sizeof(Config));
        size_t sizePrefs  = storage.getBytes("p", &prefs, sizeof(Prefs));
        size_t sizeState  = storage.getBytes("s", &state, sizeof(State));
        locked = storage.getBool("l", false);

        #if defined(DEVICE_TYPE_LIGHT)
            size_t sizeBoard  = storage.getBytes("b", &board, sizeof(Pins::BoardPins));
            size_t sizeScenes = storage.getBytes("x", scenes, sizeof(scenes));
            if (sizeScenes != sizeof(scenes)) {
                scenes[0] = 0;
                scenes[1] = 0;
            }
        #endif

        storage.end();

        #if defined(DEVICE_TYPE_BLIND)

            if (sizeConfig != sizeof(Config) || sizePrefs != sizeof(Prefs) || sizeState != sizeof(State)) {
                defaults();
            }

        #elif defined(DEVICE_TYPE_LIGHT)

            if (sizeConfig != sizeof(Config)) {
                defaults();
                return;
            }

            /* Preserve existing WiFi/MQTT/deviceID when OTA-upgrading from v1.0.x */
            if (sizeBoard != sizeof(Pins::BoardPins) || !Pins::isValidBoard(board)) {
                board = Pins::bseed1G();
                saveBoard();
            }

            if (sizePrefs != sizeof(Prefs) || sizeState != sizeof(State)) {
                /* v1.0.x stored 1-byte Prefs (powerOn) and 1-byte State (on) */
                const uint8_t oldPowerOn = (sizePrefs == 1)
                    ? *reinterpret_cast<const uint8_t*>(&prefs)
                    : Defaults::POWER_ON;
                const uint8_t oldOn = (sizeState == 1)
                    ? *reinterpret_cast<const uint8_t*>(&state)
                    : 0;
                initLightDefaults(oldPowerOn, oldOn);
                save();
            }

        #endif
    }

    void setup() {
        load();

        /* A build that knows its own version reports it, so a switch flashed by hand
         * doesn't say 0.0.0 and an OTA shows the new image really booted */
        #if defined(FIRMWARE_VERSION)
            const uint8_t built[] = {FIRMWARE_VERSION};
            memcpy(config.version, built, 3);
        #endif
    }
}
