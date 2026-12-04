#if defined(DEVICE_HARDWARE_BK7231N)

#include <Arduino.h>
#include <WiFi.h>
#include "hardware/bk7231n/driver_wifi.h"

extern "C" {
    #include "power_save_pub.h"
    extern unsigned int bk_wlan_dtim_rf_ps_get_sleep_time(void);
}

namespace Hardware::Wifi {

    /* BDK's power_save_dtim_enable_handler() runs async on the PS task and resets
     * ps_dtim_multi to 1; tune it 600 ms after connect to target ~300 ms wake interval */
    static constexpr uint32_t DTIM_TUNE_DELAY_MS = 600;
    static constexpr uint32_t TARGET_DTIM_MS     = 300;

    static bool     _dtimTunePending = false;
    static uint32_t _connectedAt     = 0;

    /* Station mode settings, they have to be applied again after the radio wakes up */
    static void configure(const char* hostname) {
        WiFi.mode(WIFI_STA);
        WiFi.setHostname(hostname);
        WiFi.setSleep(true); // Sets LibreTiny's sleep flag; re-armed after IP is up in onConnected()
    }

    void setup(const char* hostname) {
        /* Reconnects are handled by Wifi::update, like on the ESP8266 */
        WiFi.setAutoReconnect(false);
        configure(hostname);
    }

    void begin(const char* ssid, const char* pass) {
        _dtimTunePending = false;
        WiFi.begin(ssid, pass);
    }

    void disconnect() {
        _dtimTunePending = false;
        WiFi.disconnect(false);
    }

    void onConnected() {
        /* CRITICAL: power_save_dtim_enable() returns -1 before net_if_is_up().
         * Calling WiFi.setSleep(true) again now that DHCP succeeded actually
         * engages BK7231N RF DTIM sleep (~20-25 mA instead of ~75-80 mA). */
        WiFi.setSleep(true);
        _connectedAt = millis();
        _dtimTunePending = true;
    }

    void updatePowerSave() {
        if (!_dtimTunePending) return;
        if (millis() - _connectedAt < DTIM_TUNE_DELAY_MS) return;

        _dtimTunePending = false;
        const uint32_t baseMs = bk_wlan_dtim_rf_ps_get_sleep_time();
        uint8_t multi = 1;
        if (baseMs > 0 && baseMs < TARGET_DTIM_MS) {
            uint32_t calc = TARGET_DTIM_MS / baseMs;
            if (calc < 1) calc = 1;
            if (calc > 3) calc = 3;
            multi = static_cast<uint8_t>(calc);
        }
        power_save_set_dtim_multi(multi);
    }

    void sleep() {
        _dtimTunePending = false;
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
    }

    void wake(const char* hostname) {
        _dtimTunePending = false;
        configure(hostname);
    }

    bool isConnected() {
        return WiFi.status() == WL_CONNECTED;
    }

    void macAddress(uint8_t* mac) {
        WiFi.macAddress(mac);
    }
}

#endif // DEVICE_HARDWARE_BK7231N
