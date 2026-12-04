#include "ota_update.h"
#include "settings.h"
#include "leds.h"
#include "hardware/board.h"

#if defined(DEVICE_TYPE_LIGHT)
    #include "lights.h"
    #include "peer.h"
#endif

#if defined(DEVICE_HARDWARE_ESP8266)
    #include <ESP8266WiFi.h>
    #include <ESP8266httpUpdate.h>
#else
    #include <WiFi.h>
    #include <Update.h>
#endif

namespace Ota {

    /* Each kind of switch asks for its own binary: the blinds keep the plain
     * /firmware they have always used, the rest add their build target */
    #if defined(DEVICE_TYPE_LIGHT) && defined(DEVICE_HARDWARE_BK7231N)
        static constexpr char PATH[] = "/firmware?target=lights"; // The control panel's "Lights" target
    #else
        static constexpr char PATH[] = "/firmware";
    #endif

    #if defined(DEVICE_HARDWARE_ESP8266)

        static bool install(const char* url) {
            WiFiClient client;
            ESPhttpUpdate.rebootOnUpdate(false);
            return ESPhttpUpdate.update(client, url) == HTTP_UPDATE_OK;
        }

    #else

        /* LibreTiny takes the UF2 file PlatformIO builds (firmware.uf2) and writes it
         * to the OTA partition, the bootloader swaps it in on reboot. A plain HTTP/1.0
         * GET: LibreTiny's HTTPClient drags in its TLS client, which doesn't link on BK7231N */
        static bool install(const char* host, const char* path) {
            WiFiClient client;
            client.setTimeout(5000);
            if (!client.connect(host, 80)) return false;

            client.printf("GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);

            /* Status line, then headers until the empty line */
            String line = client.readStringUntil('\n');
            if (line.indexOf(" 200 ") < 0) {client.stop(); return false;}

            int size = -1;
            while (client.connected() || client.available()) {
                line = client.readStringUntil('\n');
                line.trim();
                if (line.length() == 0) break;
                line.toLowerCase();
                if (line.startsWith("content-length:")) size = line.substring(15).toInt();
            }

            bool ok = false;
            if (size > 0 && Update.begin(size)) {
                ok = Update.writeStream(client) == (size_t) size && Update.end() && !Update.hasError();
                if (!ok) Update.abort();
            }

            client.stop();
            return ok;
        }

    #endif

    void start(const uint8_t* version) {

        Leds::off();
        #if defined(DEVICE_TYPE_LIGHT)
            Peer::pauseForOta();
        #endif
        /* Disable WDT around the blocking HTTP stream + flash write so a slow
         * OTA download never resets the switch mid-flash */
        Hardware::pauseWatchdog();

        /* Building firmware direction */
        char url[100];
        snprintf(url, sizeof(url), "http://%s%s", Settings::config.mqttIP, PATH);

        #if defined(DEVICE_HARDWARE_ESP8266)
            const bool installed = install(url);
        #else
            const bool installed = install(Settings::config.mqttIP, PATH);
        #endif

        Hardware::resumeWatchdog();

        if (installed) {
            memcpy(Settings::config.version, version, 3);
            Settings::save();
            Settings::reboot();
        }

        // Update failed, keep running the current firmware
        #if defined(DEVICE_TYPE_LIGHT)
            Peer::resumeAfterOta();
        #endif
        if (!Settings::locked) {
            Hardware::enableLight();
            #if defined(DEVICE_TYPE_LIGHT)
                Lights::showState();
            #endif
        }
    }
}
