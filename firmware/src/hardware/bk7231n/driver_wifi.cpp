#if defined(DEVICE_HARDWARE_BK7231N)

#include <WiFi.h>
#include "hardware/bk7231n/driver_wifi.h"

namespace Hardware::Wifi {

    /* Station mode settings, they have to be applied again after the radio wakes up */
    static void configure(const char* hostname) {
        WiFi.mode(WIFI_STA);
        WiFi.setHostname(hostname);
        WiFi.setSleep(true); // Modem sleep between beacons
    }

    void setup(const char* hostname) {
        /* Reconnects are handled by Wifi::update, like on the ESP8266 */
        WiFi.setAutoReconnect(false);
        configure(hostname);
    }

    void begin(const char* ssid, const char* pass) {
        WiFi.begin(ssid, pass);
    }

    void disconnect() {
        WiFi.disconnect(false);
    }

    void sleep() {
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
    }

    void wake(const char* hostname) {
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
