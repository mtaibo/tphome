#ifndef PEER_H
#define PEER_H

#include <stdint.h>

/* Hybrid peer-to-peer light synchronization (no Raspberry Pi required):
 * - WiFi connected (normal): UDP LAN (unicast to cached master IP + multicast
 *   239.255.72.1:47832, 2x DTIM-friendly send); BLE stays in rwip_sleep() so
 *   WiFi.setSleep(true) keeps idle draw at ~25 mA.
 * - WiFi asleep (router down, WIFI_OFF): BLE 5.1 passive scan + 180 ms
 *   advertising bursts so multi-way switches survive full WiFi outages. */

namespace Peer {

    enum class FrameType : uint8_t {
        CMD_TOGGLE = 0x01,
        CMD_ON     = 0x02,
        CMD_OFF    = 0x03,
        STATE      = 0x10,
        STATE_REQ  = 0x11,
    };

    struct __attribute__((__packed__)) PeerFrame {
        uint16_t companyId; // 0xFFFF (private)
        uint8_t  magicVer;  // 0xA1 (magic 0xA, protocol v1)
        uint8_t  type;      // FrameType
        uint16_t lightId;   // e.g. 0x0502 -> L0502
        uint16_t srcMac2;   // Last 2 bytes of sender MAC
        uint16_t seq;       // Monotonic counter in RAM (dedup per srcMac2)
        uint8_t  state;     // bit0=on, bit1=locked
        uint8_t  ttl;       // 0 or 1 (not covered by MIC so 1-hop relay works cleanly)
        uint32_t mic;       // 32-bit SipHash-2-4 tag over bytes 0..10
    };

    static_assert(sizeof(PeerFrame) == 16, "PeerFrame must be 16 bytes");

    void setup();
    void update();
    void stopBleForWifi();
    void pauseForOta();
    void resumeAfterOta();

    bool isReady(); // True when either UDP (WiFi up) or BLE (WiFi asleep) can transmit

    void sendCommand(uint16_t lightId, FrameType cmd);
    void sendState(uint16_t lightId, bool on, bool locked);
    void requestState(uint16_t lightId);
}

#endif // PEER_H
