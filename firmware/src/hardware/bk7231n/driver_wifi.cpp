#if defined(DEVICE_HARDWARE_BK7231N)

#include <Arduino.h>
#include <WiFi.h>
#include "hardware/bk7231n/driver_wifi.h"

extern "C" {
    #include "power_save_pub.h"
    extern unsigned int bk_wlan_dtim_rf_ps_get_sleep_time(void);
}

namespace Hardware::Wifi {

    /* Wait until MQTT has connected and finished its initial BOOT/INFO handshake
     * before engaging RF DTIM sleep, then tune ps_dtim_multi ~600 ms later.
     * Engaging sleep before MQTT connects drops ARP/SYN-ACK and delays reconnects. */
    static constexpr uint32_t DTIM_ENGAGE_DELAY_MS = 2000;
    static constexpr uint32_t DTIM_TUNE_DELAY_MS   = 600;
    static constexpr uint32_t TARGET_DTIM_MS       = 300;

    enum class PsStage : uint8_t { Awake, WaitingEngage, WaitingTune, Tuned };

    static PsStage  _psStage   = PsStage::Awake;
    static uint32_t _psSinceMs = 0;

    /* Station mode settings, they have to be applied again after the radio wakes up */
    static void configure(const char* hostname) {
        WiFi.mode(WIFI_STA);
        WiFi.setHostname(hostname);
        WiFi.setSleep(false); // Keep radio awake during association, DHCP and MQTT connect
    }

    void setup(const char* hostname) {
        /* Reconnects are handled by Wifi::update, like on the ESP8266 */
        WiFi.setAutoReconnect(false);
        configure(hostname);
    }

    void begin(const char* ssid, const char* pass) {
        _psStage = PsStage::Awake;
        WiFi.begin(ssid, pass);
    }

    void disconnect() {
        _psStage = PsStage::Awake;
        WiFi.setSleep(false);
        WiFi.disconnect(false);
    }

    void onConnected() {
        /* Stay awake until Network confirms MQTT is connected via setPowerSave(true) */
        _psStage = PsStage::Awake;
        WiFi.setSleep(false);
    }

    void setPowerSave(bool enable) {
        if (enable) {
            if (_psStage == PsStage::Awake) {
                _psStage   = PsStage::WaitingEngage;
                _psSinceMs = millis();
            }
        } else {
            if (_psStage != PsStage::Awake) {
                _psStage = PsStage::Awake;
                WiFi.setSleep(false);
            }
        }
    }

    void updatePowerSave() {
        const uint32_t now = millis();

        if (_psStage == PsStage::WaitingEngage) {
            if (now - _psSinceMs < DTIM_ENGAGE_DELAY_MS) return;
            /* power_save_dtim_enable() only takes effect once net_if_is_up() */
            WiFi.setSleep(true);
            _psStage   = PsStage::WaitingTune;
            _psSinceMs = now;
            return;
        }

        if (_psStage == PsStage::WaitingTune) {
            if (now - _psSinceMs < DTIM_TUNE_DELAY_MS) return;
            _psStage = PsStage::Tuned;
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
    }

    void sleep() {
        _psStage = PsStage::Awake;
        WiFi.setSleep(false);
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
    }

    void wake(const char* hostname) {
        _psStage = PsStage::Awake;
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
