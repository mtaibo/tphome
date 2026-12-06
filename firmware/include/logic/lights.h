#ifndef LIGHTS_H
#define LIGHTS_H

#include <stdint.h>
#include "peer.h"

namespace Lights {

    void setup();                                  // Apply power-on preferences for every channel
    void set(uint8_t ch, bool on, bool force = false); // Control a channel (MQTT passes force=true; button/peer respect lock)
    void toggle(uint8_t ch, bool force = false);
    void press(uint8_t ch);                        // Physical touch on channel ch (MASTER or SATELLITE)
    bool isOn(uint8_t ch = 0);
    bool isLocked(uint8_t ch);                     // True if device-locked or channel-locked
    void setChannelLock(uint8_t ch, bool lock);    // Per-channel admin lock (persisted in Prefs)
    void showState();                              // Put every channel state LED back in NORMAL mode
    void syncSatellites();                         // Ask Masters for current state on peer connect
    void onConfigChanged();                        // Clean up orphan relays and resync LEDs/peers
    void onPeerCommand(uint16_t lightId, Peer::FrameType cmd);
    void onPeerState(uint16_t lightId, bool on, bool locked);
    void update();
}

#endif // LIGHTS_H
