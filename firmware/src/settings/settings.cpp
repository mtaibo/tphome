#include <Arduino.h>

#include "settings.h"
#include "defaults.h"
#include "leds.h"
#include "diagnostics.h"
#include "hardware/board.h"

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

    Preferences storage;

    void reboot() {
        #if defined(DEVICE_TYPE_BLIND)
            Hardware::relaysOff(); // Never leave a motor running through the wait below
        #endif
        Leds::off();
        delay(3000);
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
            prefs.powerOn = Defaults::POWER_ON;
            state.on = 0;
        #endif
        
        save();
    }

    // Save only the state settings struct, this function will be called just when
    // the blind was moving and stops
    void saveState() {
        State storedState;
        storage.begin("storage", false);
        storage.getBytes("s", &storedState, sizeof(State));
        if (memcmp(&state, &storedState, sizeof(State)) != 0) {
            storage.putBytes("s", &state, sizeof(State));
            Diagnostics::flashWrites++;
        }
        storage.end();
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

    void save() {

        // Temp variables to store current config and prefs on the flash memory
        Config storedConfig;
        Prefs storedPrefs;
        State storedState;

        storage.begin("storage", false); // Open storage on write mode (false)

        // Load the more persistent settings divisions from storage to check if they
        // are the same as the intended to save
        storage.getBytes("c", &storedConfig, sizeof(Config));
        storage.getBytes("p", &storedPrefs, sizeof(Prefs));
        storage.getBytes("s", &storedState, sizeof(State));

        // Save every settings division to storage only if the data actually changed
        if (memcmp(&config, &storedConfig, sizeof(Config)) != 0) {
            storage.putBytes("c", &config, sizeof(Config));
            Diagnostics::flashWrites++;
        }

        if (memcmp(&prefs, &storedPrefs, sizeof(Prefs)) != 0) {
            storage.putBytes("p", &prefs, sizeof(Prefs));
            Diagnostics::flashWrites++;
        }

        if (memcmp(&state, &storedState, sizeof(State)) != 0) {
            storage.putBytes("s", &state, sizeof(State));
            Diagnostics::flashWrites++;
        }

        storage.end();
    }

    void load() {

        // Open storage on flash memory on only-read mode (true)
        storage.begin("storage", true);

        // Load every settings division from storage
        size_t sizeConfig = storage.getBytes("c", &config, sizeof(Config));
        size_t sizePrefs = storage.getBytes("p", &prefs, sizeof(Prefs));
        size_t sizeState = storage.getBytes("s", &state, sizeof(State));
        locked = storage.getBool("l", false);

        storage.end();

        // Check if every block on memory exists and corresponds to its real memory size
        if (sizeConfig != sizeof(Config) || sizePrefs != sizeof(Prefs) || sizeState != sizeof(State)) defaults();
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
