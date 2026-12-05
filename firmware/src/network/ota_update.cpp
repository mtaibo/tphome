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
         * GET: LibreTiny's HTTPClient drags in its TLS client, which doesn't link on BK7231N.
         * Streams in 1 KB chunks while feeding the hardware WDT so a stalled link aborts
         * cleanly and a frozen driver always reboots instead of hanging dark */
        static bool install(const char* host, const char* path) {
            WiFiClient client;
            client.setTimeout(5000);
            if (!client.connect(host, 80)) return false;

            client.printf("GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);

            /* Status line, then headers until the empty line */
            String line = client.readStringUntil('\n');
            Hardware::feedWatchdog();
            if (line.indexOf(" 200 ") < 0) {client.stop(); return false;}

            int size = -1;
            while (client.connected() || client.available()) {
                line = client.readStringUntil('\n');
                Hardware::feedWatchdog();
                line.trim();
                if (line.length() == 0) break;
                line.toLowerCase();
                if (line.startsWith("content-length:")) size = line.substring(15).toInt();
            }

            bool ok = false;
            if (size > 0 && Update.begin(size)) {
                uint8_t buf[1024];
                size_t written = 0;
                uint32_t lastData = millis();

                while (written < (size_t) size) {
                    Hardware::feedWatchdog();
                    const int avail = client.available();
                    if (avail > 0) {
                        const size_t want = min((size_t) avail, min(sizeof(buf), (size_t) size - written));
                        const int n = client.read(buf, want);
                        if (n > 0) {
                            if (Update.write(buf, (size_t) n) != (size_t) n) break;
                            written += (size_t) n;
                            lastData = millis();
                            continue;
                        }
                    }
                    if (!client.connected() && !client.available()) break;
                    if (millis() - lastData >= 8000) break; // Abort cleanly on stalled stream
                    delay(2);
                }

                Hardware::feedWatchdog();
                ok = (written == (size_t) size) && Update.end() && !Update.hasError();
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
        /* Wake WiFi fully before downloading ~2.4 MB so DTIM sleep never stalls TCP */
        Hardware::Wifi::setPowerSave(false);
        Hardware::feedWatchdog();

        /* Building firmware direction */
        char url[100];
        snprintf(url, sizeof(url), "http://%s%s", Settings::config.mqttIP, PATH);

        #if defined(DEVICE_HARDWARE_ESP8266)
            Hardware::pauseWatchdog();
            const bool installed = install(url);
            Hardware::resumeWatchdog();
        #else
            const bool installed = install(Settings::config.mqttIP, PATH);
        #endif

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
