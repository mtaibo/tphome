#ifndef STATION_H
#define STATION_H

namespace Wifi {
    void setup();
    void update();
    bool isConnected();
    bool isAsleep();   // True while WiFi radio is WIFI_OFF between reconnect probes
    bool isJoining();  // True while actively attempting to associate with the AP
}

#endif // STATION_H
