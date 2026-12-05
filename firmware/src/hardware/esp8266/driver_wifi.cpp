#if defined(DEVICE_HARDWARE_ESP8266)

#include <ESP8266WiFi.h>
#include "hardware/esp8266/driver_wifi.h"

namespace Hardware::Wifi {

    /* 16 dBm was the last value without drops; avoids 20.5 dBm TX peak current
     * spikes on the switch's non-isolated AC-DC power supply */
    static constexpr float   TX_POWER        = 16.0f;
    /* Listen every 3 beacons (~300 ms): cuts idle WiFi RX wakeups by ~3x
     * while keeping MQTT command latency imperceptible (<300 ms) */
    static constexpr uint8_t LISTEN_INTERVAL = 3;

    /* Station mode settings, they have to be applied again after the radio wakes up */
    static void configure(const char* hostname) {

        /* Set wifi on station mode to just connect and don't create any AP */
        WiFi.mode(WIFI_STA);

        /* 802.11g avoids both 11b long airtime TX and 11n MCS7 current peaks */
        WiFi.setPhyMode(WIFI_PHY_MODE_11G);

        /* Set a hostname to identify easily the device IP and MAC address on router via its deviceID */
        WiFi.hostname(hostname);

        /* Maximum modem sleep (wake every 3 beacons) + capped TX output power */
        WiFi.setSleepMode(WIFI_MODEM_SLEEP, LISTEN_INTERVAL);
        WiFi.setOutputPower(TX_POWER);
    }

    void setup(const char* hostname) {

        /* Prevent the chip from saving wifi credentials on flash memory */
        WiFi.persistent(false);

        /* Prevent the chip from reconnecting on its own */
        WiFi.setAutoConnect(false);
        WiFi.setAutoReconnect(false);

        configure(hostname);
    }

    void begin(const char* ssid, const char* pass) {
        WiFi.begin(ssid, pass);
    }

    void disconnect() {
        WiFi.disconnect(false);
    }

    void onConnected() {
        /* Re-apply modem sleep after association so SDK keeps MAX_SLEEP_T */
        WiFi.setSleepMode(WIFI_MODEM_SLEEP, LISTEN_INTERVAL);
    }

    void setPowerSave(bool) {}

    void updatePowerSave() {}

    void sleep() {
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        WiFi.forceSleepBegin();
        delay(1); // Needed for the modem to actually go to sleep
    }

    void wake(const char* hostname) {
        WiFi.forceSleepWake();
        delay(1);
        configure(hostname);
    }

    bool isConnected() {
        return WiFi.status() == WL_CONNECTED;
    }

    void macAddress(uint8_t* mac) {
        WiFi.macAddress(mac);
    }
}

#endif // DEVICE_HARDWARE_ESP8266
