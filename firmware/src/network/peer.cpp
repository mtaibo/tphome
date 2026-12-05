#include <Arduino.h>
#include <stddef.h>
#include <string.h>

#include "peer.h"

#if defined(DEVICE_HARDWARE_BK7231N) && defined(DEVICE_TYPE_LIGHT)

#include <WiFi.h>
#include <WiFiUdp.h>
#include "station.h"
#include "lights.h"
#include "settings.h"
#include "hardware/board.h"

extern "C" {
    #include "ble_api_5_x.h"
    #include <lwip/netif.h>
    #include <lwip/igmp.h>
}

namespace Peer {

    static constexpr uint16_t COMPANY_ID    = 0xFFFF;
    static constexpr uint8_t  MAGIC_VER     = 0xA1;
    static constexpr uint16_t UDP_PORT      = 47832;
    static constexpr uint32_t UDP_REPEAT_MS = 180; // Lands across a 300 ms DTIM wake boundary
    static const IPAddress    MCAST_IP(239, 255, 72, 1);

    /* ---------- Compact SipHash-2-4 (32-bit truncated MAC) ---------- */

    static uint8_t _key[16] = {};

    static inline uint64_t rotl64(uint64_t x, int b) {
        return (x << b) | (x >> (64 - b));
    }

    static inline void sipRound(uint64_t& v0, uint64_t& v1, uint64_t& v2, uint64_t& v3) {
        v0 += v1; v1 = rotl64(v1, 13); v1 ^= v0; v0 = rotl64(v0, 32);
        v2 += v3; v3 = rotl64(v3, 16); v3 ^= v2;
        v0 += v3; v3 = rotl64(v3, 21); v3 ^= v0;
        v2 += v1; v1 = rotl64(v1, 17); v1 ^= v2; v2 = rotl64(v2, 32);
    }

    static uint32_t sipHash32(const uint8_t* data, size_t len) {
        uint64_t k0 = 0, k1 = 0;
        memcpy(&k0, _key, 8);
        memcpy(&k1, _key + 8, 8);

        uint64_t v0 = 0x736f6d6570736575ULL ^ k0;
        uint64_t v1 = 0x646f72616e646f6dULL ^ k1;
        uint64_t v2 = 0x6c7967656e657261ULL ^ k0;
        uint64_t v3 = 0x7465646279746573ULL ^ k1;

        const size_t blocks = len / 8;
        for (size_t i = 0; i < blocks; ++i) {
            uint64_t m = 0;
            memcpy(&m, data + i * 8, 8);
            v3 ^= m;
            sipRound(v0, v1, v2, v3);
            sipRound(v0, v1, v2, v3);
            v0 ^= m;
        }

        uint64_t b = static_cast<uint64_t>(len) << 56;
        const uint8_t* tail = data + blocks * 8;
        switch (len & 7) {
            case 7: b |= static_cast<uint64_t>(tail[6]) << 48; [[fallthrough]];
            case 6: b |= static_cast<uint64_t>(tail[5]) << 40; [[fallthrough]];
            case 5: b |= static_cast<uint64_t>(tail[4]) << 32; [[fallthrough]];
            case 4: b |= static_cast<uint64_t>(tail[3]) << 24; [[fallthrough]];
            case 3: b |= static_cast<uint64_t>(tail[2]) << 16; [[fallthrough]];
            case 2: b |= static_cast<uint64_t>(tail[1]) << 8;  [[fallthrough]];
            case 1: b |= static_cast<uint64_t>(tail[0]); break;
            default: break;
        }

        v3 ^= b;
        sipRound(v0, v1, v2, v3);
        sipRound(v0, v1, v2, v3);
        v0 ^= b;
        v2 ^= 0xff;
        for (int i = 0; i < 4; ++i) sipRound(v0, v1, v2, v3);
        return static_cast<uint32_t>((v0 ^ v1 ^ v2 ^ v3) & 0xFFFFFFFFULL);
    }

    static int hexVal(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    /* Load 16-byte PEER_KEY from credentials.h (32 hex chars). If unset, derive a
     * deterministic per-home key from WIFI_SSID + WIFI_PASS so builds work out of the box */
    static void initKey() {
        #ifdef PEER_KEY
            const char* hex = PEER_KEY;
            if (strlen(hex) == 32) {
                bool ok = true;
                for (uint8_t i = 0; i < 16; ++i) {
                    int hi = hexVal(hex[i * 2]);
                    int lo = hexVal(hex[i * 2 + 1]);
                    if (hi < 0 || lo < 0) { ok = false; break; }
                    _key[i] = static_cast<uint8_t>((hi << 4) | lo);
                }
                if (ok) return;
            }
        #endif

        static constexpr uint8_t SALT[16] = {
            0x54, 0x50, 0x48, 0x6F, 0x6D, 0x65, 0x50, 0x65,
            0x65, 0x72, 0x4B, 0x65, 0x79, 0x56, 0x31, 0x21
        };
        memcpy(_key, SALT, 16);
        const char* seed = Settings::config.wifiPass;
        const size_t n = strlen(seed);
        for (size_t i = 0; i < n; ++i) {
            _key[i & 15] ^= static_cast<uint8_t>(seed[i] + i * 31);
        }
    }

    /* ---------- Static state (zero heap) ---------- */

    static uint16_t _myMac2 = 0;
    static uint16_t _txSeq  = 0;

    /* Anti-duplicate table (per sender MAC) */
    struct SeenEntry {
        uint16_t srcMac2;
        uint16_t lastSeq;
        uint32_t lastMs;
    };
    static constexpr uint8_t SEEN_CAP = 12;
    static SeenEntry _seen[SEEN_CAP] = {};

    /* Cached LAN IP of Masters learned from UDP STATE packets */
    struct MasterRoute {
        uint16_t  lightId;
        IPAddress ip;
        uint32_t  lastMs;
    };
    static constexpr uint8_t ROUTE_CAP = 4;
    static MasterRoute _routes[ROUTE_CAP] = {};

    /* Lock-free SPSC ring buffer for BLE RX callbacks -> loop() */
    static constexpr uint8_t RX_CAP = 8; // power of 2
    static PeerFrame _rxRing[RX_CAP];
    static volatile uint8_t _rxHead = 0;
    static volatile uint8_t _rxTail = 0;

    /* Non-blocking TX queue (4 slots) for UDP DTIM repeat and BLE bursts */
    struct TxSlot {
        PeerFrame frame;
        uint8_t   remaining; // UDP repeats left, or 1 for BLE burst
        uint32_t  nextAt;
    };
    static constexpr uint8_t TX_CAP = 4;
    static TxSlot _txQueue[TX_CAP] = {};

    /* UDP transport */
    static WiFiUDP _udp;
    static bool _udpActive = false;

    /* BLE 5.1 async state machine (Beken allows one command in flight at a time) */
    enum class BleState : uint8_t {
        OFF = 0,
        SCANNING,
        ADV_CREATING,
        ADV_DATA_SETTING,
        ADV_RUNNING,
    };

    static constexpr uint32_t BLE_CMD_TIMEOUT_MS = 1000;

    static volatile BleState _bleState    = BleState::OFF;
    static volatile bool     _bleCmdBusy  = false;
    static uint32_t          _bleCmdSince = 0;
    static uint8_t  _scanActv   = 0xFF;
    static uint8_t  _advActv    = 0xFF;
    static bool     _advCreated = false;
    static bool     _bleWanted  = false;
    static bool     _otaPaused  = false;
    static uint32_t _advStopAt  = 0;

    static inline void startBleCmd() {
        _bleCmdBusy  = true;
        _bleCmdSince = millis();
    }

    static bool hasBoundPeers() {
        if (strlen(Settings::config.deviceID) < 5) return false;
        const uint8_t n = Settings::board.channels <= Settings::MAX_CHANNELS
            ? Settings::board.channels : Settings::MAX_CHANNELS;
        for (uint8_t i = 0; i < n; ++i) {
            if (Settings::prefs.ch[i].role != Settings::ROLE_OFF && Settings::prefs.ch[i].lightId != 0) {
                return true;
            }
        }
        return false;
    }

    static PeerFrame _advFrame = {};
    static uint8_t   _advRaw[MAX_ADV_DATA_LEN] = {};

    static bool _wasReady = false;

    /* ---------- Frame signing, verification & routing ---------- */

    static constexpr size_t MIC_OFFSET = offsetof(PeerFrame, ttl); // Bytes 0..10 (excludes ttl & mic)

    static void signFrame(PeerFrame& f) {
        f.companyId = COMPANY_ID;
        f.magicVer  = MAGIC_VER;
        f.srcMac2   = _myMac2;
        if (++_txSeq == 0) _txSeq = 1;
        f.seq       = _txSeq;
        f.mic       = sipHash32(reinterpret_cast<const uint8_t*>(&f), MIC_OFFSET);
    }

    static bool verifyFrame(const PeerFrame& f) {
        if (f.companyId != COMPANY_ID || f.magicVer != MAGIC_VER) return false;
        if (f.srcMac2 == _myMac2 || f.lightId == 0) return false;
        return sipHash32(reinterpret_cast<const uint8_t*>(&f), MIC_OFFSET) == f.mic;
    }

    static bool isDuplicate(uint16_t srcMac2, uint16_t seq) {
        const uint32_t now = millis();
        int victim = 0;
        uint32_t oldest = 0;

        for (uint8_t i = 0; i < SEEN_CAP; ++i) {
            if (_seen[i].srcMac2 == srcMac2) {
                const int16_t diff = static_cast<int16_t>(seq - _seen[i].lastSeq);
                if (diff <= 0 && (now - _seen[i].lastMs) < 30000UL) return true;
                _seen[i].lastSeq = seq;
                _seen[i].lastMs  = now;
                return false;
            }
            const uint32_t age = now - _seen[i].lastMs;
            if (_seen[i].srcMac2 == 0 || age > oldest) {
                oldest = age;
                victim = i;
            }
        }

        _seen[victim] = {srcMac2, seq, now};
        return false;
    }

    static void cacheRoute(uint16_t lightId, const IPAddress& ip) {
        const uint32_t now = millis();
        int victim = 0;
        uint32_t oldest = 0;
        for (uint8_t i = 0; i < ROUTE_CAP; ++i) {
            if (_routes[i].lightId == lightId) {
                _routes[i].ip = ip;
                _routes[i].lastMs = now;
                return;
            }
            const uint32_t age = now - _routes[i].lastMs;
            if (_routes[i].lightId == 0 || age > oldest) {
                oldest = age;
                victim = i;
            }
        }
        _routes[victim] = {lightId, ip, now};
    }

    static IPAddress lookupRoute(uint16_t lightId) {
        for (uint8_t i = 0; i < ROUTE_CAP; ++i) {
            if (_routes[i].lightId == lightId) return _routes[i].ip;
        }
        return IPAddress(0, 0, 0, 0);
    }

    static void enqueueTx(const PeerFrame& f, uint8_t repeats) {
        /* Replace any older pending repeat for the same lightId so stale commands
         * never fire after a newer press */
        for (uint8_t i = 0; i < TX_CAP; ++i) {
            if (_txQueue[i].remaining > 0 && _txQueue[i].frame.lightId == f.lightId) {
                _txQueue[i] = {f, repeats, millis()};
                return;
            }
        }
        for (uint8_t i = 0; i < TX_CAP; ++i) {
            if (_txQueue[i].remaining == 0) {
                _txQueue[i] = {f, repeats, millis()};
                return;
            }
        }
        /* Queue full: overwrite oldest slot */
        _txQueue[0] = {f, repeats, millis()};
    }

    static void handleFrame(const PeerFrame& f, bool fromBle, const IPAddress* senderIp) {
        if (!verifyFrame(f)) return;
        if (isDuplicate(f.srcMac2, f.seq)) return;

        const FrameType type = static_cast<FrameType>(f.type);

        if (!fromBle && senderIp && type == FrameType::STATE) {
            cacheRoute(f.lightId, *senderIp);
        }

        switch (type) {
            case FrameType::CMD_TOGGLE:
            case FrameType::CMD_ON:
            case FrameType::CMD_OFF:
            case FrameType::STATE_REQ:
                Lights::onPeerCommand(f.lightId, type);
                break;

            case FrameType::STATE:
                Lights::onPeerState(f.lightId, (f.state & 0x01) != 0, (f.state & 0x02) != 0);
                break;

            default:
                break;
        }

        /* Optional 1-hop BLE relay so opposite ends of a long hallway still reach */
        if (fromBle && f.ttl > 0 && _bleWanted) {
            PeerFrame hop = f;
            hop.ttl = static_cast<uint8_t>(f.ttl - 1);
            enqueueTx(hop, 1);
        }
    }

    /* ---------- BLE 5.1 Beken callbacks (ISR / BLE thread context) ---------- */

    static void bleCmdCb(ble_cmd_t cmd, ble_cmd_param_t* param) {
        (void) cmd;
        (void) param;
        _bleCmdBusy = false;
    }

    static void bleNoticeCb(ble_notice_t notice, void* param) {
        if (notice == BLE_5_CONNECT_EVENT && param) {
            /* Reject any stray incoming BLE connection immediately */
            const auto* conn = static_cast<const conn_ind_t*>(param);
            bk_ble_disconnect(conn->conn_idx, nullptr);
            return;
        }

        if (notice != BLE_5_REPORT_ADV || !param) return;

        const auto* adv = static_cast<const recv_adv_t*>(param);
        if (!adv->data || adv->data_len < (2 + sizeof(PeerFrame))) return;

        uint8_t pos = 0;
        while (pos + 2 < adv->data_len) {
            const uint8_t adLen = adv->data[pos];
            if (adLen == 0 || pos + 1 + adLen > adv->data_len) break;
            const uint8_t adType = adv->data[pos + 1];
            if (adType == 0xFF && adLen == (1 + sizeof(PeerFrame))) {
                const uint8_t* body = &adv->data[pos + 2];
                if (body[0] == (COMPANY_ID & 0xFF) && body[1] == (COMPANY_ID >> 8) && body[2] == MAGIC_VER) {
                    const uint8_t next = static_cast<uint8_t>((_rxHead + 1) & (RX_CAP - 1));
                    if (next != _rxTail) {
                        memcpy(&_rxRing[_rxHead], body, sizeof(PeerFrame));
                        _rxHead = next;
                    }
                }
                return;
            }
            pos = static_cast<uint8_t>(pos + adLen + 1);
        }
    }

    /* ---------- Transport pumps (called from loop()) ---------- */

    /* Beken BDK ethernetif.c omits NETIF_FLAG_IGMP, making LwIPUDP::beginMulticast fail
     * with ERR_VAL unless IGMP is enabled on the active netif (same fix as LibreTiny mDNS) */
    static void enableIgmp() {
        for (struct netif* n = netif_list; n != nullptr; n = n->next) {
            if (netif_is_up(n) && (n->flags & NETIF_FLAG_IGMP) == 0) {
                n->flags |= NETIF_FLAG_IGMP;
                igmp_start(n);
            }
        }
    }

    static void sendUdpPacket(const PeerFrame& f) {
        /* Unicast to cached Master IP if known (most reliable with AP DTIM buffering) */
        const FrameType t = static_cast<FrameType>(f.type);
        if (t != FrameType::STATE) {
            const IPAddress masterIp = lookupRoute(f.lightId);
            if (masterIp[0] != 0) {
                _udp.beginPacket(masterIp, UDP_PORT);
                _udp.write(reinterpret_cast<const uint8_t*>(&f), sizeof(PeerFrame));
                _udp.endPacket();
            }
        }
        /* Subnet broadcast (works even on routers that drop WiFi-to-WiFi multicast) */
        const IPAddress bcast = WiFi.broadcastIP();
        if (bcast[0] != 0) {
            _udp.beginPacket(bcast, UDP_PORT);
            _udp.write(reinterpret_cast<const uint8_t*>(&f), sizeof(PeerFrame));
            _udp.endPacket();
        }
        /* Also send multicast */
        _udp.beginPacket(MCAST_IP, UDP_PORT);
        _udp.write(reinterpret_cast<const uint8_t*>(&f), sizeof(PeerFrame));
        _udp.endPacket();
    }

    static bool popTxForBle(PeerFrame& out) {
        for (uint8_t i = 0; i < TX_CAP; ++i) {
            if (_txQueue[i].remaining > 0) {
                out = _txQueue[i].frame;
                _txQueue[i].remaining = 0;
                return true;
            }
        }
        return false;
    }

    static void pumpUdp() {
        /* Drain incoming UDP packets */
        while (true) {
            const int len = _udp.parsePacket();
            if (len <= 0) break;
            if (len == static_cast<int>(sizeof(PeerFrame))) {
                PeerFrame f;
                if (_udp.read(reinterpret_cast<uint8_t*>(&f), sizeof(PeerFrame)) == static_cast<int>(sizeof(PeerFrame))) {
                    const IPAddress remote = _udp.remoteIP();
                    handleFrame(f, false, &remote);
                }
            }
            _udp.flush(); // Clear LwIPUDP rx_buffer even if a stray packet had another size
        }

        /* Flush queued UDP sends + DTIM repeats */
        const uint32_t now = millis();
        for (uint8_t i = 0; i < TX_CAP; ++i) {
            if (_txQueue[i].remaining > 0 && static_cast<int32_t>(now - _txQueue[i].nextAt) >= 0) {
                sendUdpPacket(_txQueue[i].frame);
                _txQueue[i].remaining--;
                _txQueue[i].nextAt = now + UDP_REPEAT_MS;
            }
        }
    }

    static void pumpBle() {
        const uint32_t now = millis();
        if (_bleCmdBusy) {
            /* Guard against a lost Beken async BLE callback wedging the state machine */
            if (now - _bleCmdSince < BLE_CMD_TIMEOUT_MS) return;
            _bleCmdBusy = false;
        }

        if (_bleState == BleState::ADV_RUNNING) {
            if (static_cast<int32_t>(now - _advStopAt) >= 0) {
                startBleCmd();
                if (bk_ble_stop_advertising(_advActv, bleCmdCb) == ERR_SUCCESS) {
                    _bleState = _bleWanted ? BleState::SCANNING : BleState::OFF;
                } else {
                    _bleCmdBusy = false;
                    _bleState = _bleWanted ? BleState::SCANNING : BleState::OFF;
                }
            }
            return;
        }

        if (!_bleWanted) {
            if (_bleState == BleState::SCANNING && _scanActv != 0xFF) {
                startBleCmd();
                if (bk_ble_scan_stop(_scanActv, bleCmdCb) == ERR_SUCCESS) {
                    _bleState = BleState::OFF;
                    _scanActv = 0xFF;
                } else {
                    _bleCmdBusy = false;
                    _bleState = BleState::OFF;
                    _scanActv = 0xFF;
                }
            } else if (_bleState == BleState::ADV_CREATING || _bleState == BleState::ADV_DATA_SETTING) {
                _bleState = (_scanActv != 0xFF) ? BleState::SCANNING : BleState::OFF;
            }
            return;
        }

        /* Start passive BLE scan while WiFi is asleep (WIFI_OFF) */
        if (_bleState == BleState::OFF) {
            _scanActv = app_ble_get_idle_actv_idx_handle();
            if (_scanActv != 0xFF) {
                struct scan_param scan = {};
                scan.filter_en   = 0;
                scan.channel_map = 0x07; // Channels 37, 38, 39
                scan.interval    = 96;   // 60 ms (0.625 ms units)
                scan.window      = 72;   // 45 ms (leaves 15 ms slots for adv bursts)
                startBleCmd();
                if (bk_ble_scan_start(_scanActv, &scan, bleCmdCb) == ERR_SUCCESS) {
                    _bleState = BleState::SCANNING;
                } else {
                    _bleCmdBusy = false;
                    _scanActv = 0xFF;
                }
            }
            return;
        }

        /* Pop next queued frame and emit a 180 ms advertising burst */
        if (_bleState == BleState::SCANNING) {
            if (!popTxForBle(_advFrame)) return;

            if (!_advCreated) {
                _advActv = app_ble_get_idle_actv_idx_handle();
                if (_advActv == 0xFF) return;
                startBleCmd();
                /* 20 ms adv interval (32 * 0.625 ms) across all 3 primary channels */
                if (bk_ble_create_advertising(_advActv, 0x07, 32, 32, bleCmdCb) == ERR_SUCCESS) {
                    _advCreated = true;
                    _bleState = BleState::ADV_CREATING;
                } else {
                    _bleCmdBusy = false;
                }
                return;
            }
            _bleState = BleState::ADV_CREATING;
        }

        if (_bleState == BleState::ADV_CREATING) {
            _advRaw[0] = 2; _advRaw[1] = 0x01; _advRaw[2] = 0x06;
            _advRaw[3] = 1 + sizeof(PeerFrame);
            _advRaw[4] = 0xFF;
            memcpy(&_advRaw[5], &_advFrame, sizeof(PeerFrame));

            startBleCmd();
            if (bk_ble_set_adv_data(_advActv, _advRaw, 5 + sizeof(PeerFrame), bleCmdCb) == ERR_SUCCESS) {
                _bleState = BleState::ADV_DATA_SETTING;
            } else {
                _bleCmdBusy = false;
                _bleState = BleState::SCANNING;
            }
            return;
        }

        if (_bleState == BleState::ADV_DATA_SETTING) {
            startBleCmd();
            /* duration=18 -> 180 ms hardware burst */
            if (bk_ble_start_advertising(_advActv, 18, bleCmdCb) == ERR_SUCCESS) {
                _advStopAt = now + 200;
                _bleState = BleState::ADV_RUNNING;
            } else {
                _bleCmdBusy = false;
                _bleState = BleState::SCANNING;
            }
        }
    }

    /* ---------- Public API ---------- */

    void setup() {
        uint8_t mac[6] = {};
        Hardware::Wifi::macAddress(mac);
        _myMac2 = static_cast<uint16_t>((mac[4] << 8) | mac[5]);
        _txSeq  = static_cast<uint16_t>((micros() ^ _myMac2) | 1);
        initKey();
        ble_set_notice_cb(bleNoticeCb);
    }

    void stopBleForWifi() {
        _bleWanted = false;
        /* Stop any running adv/scan synchronously before WiFi.begin() touches the 2.4 GHz radio */
        for (uint8_t i = 0; i < 25 && (_bleState != BleState::OFF || _bleCmdBusy); ++i) {
            if (_bleState == BleState::ADV_RUNNING) _advStopAt = millis();
            pumpBle();
            Hardware::feedWatchdog();
            delay(10);
        }
    }

    void pauseForOta() {
        _otaPaused = true;
        if (_udpActive) {
            _udp.stop();
            _udpActive = false;
        }
        stopBleForWifi();
    }

    void resumeAfterOta() {
        _otaPaused = false;
    }

    bool isReady() {
        return _udpActive || _bleState == BleState::SCANNING || _bleState == BleState::ADV_RUNNING;
    }

    void update() {
        if (_otaPaused) return;

        /* 1. Drain any BLE frames received in callback */
        while (_rxTail != _rxHead) {
            PeerFrame f;
            memcpy(&f, &_rxRing[_rxTail], sizeof(PeerFrame));
            _rxTail = static_cast<uint8_t>((_rxTail + 1) & (RX_CAP - 1));
            handleFrame(f, true, nullptr);
        }

        /* 2. Switch cleanly between UDP (WiFi online) and BLE (WiFi asleep / WIFI_OFF) */
        if (Wifi::isConnected()) {
            _bleWanted = false;
            if (!_udpActive) {
                enableIgmp();
                _udpActive = _udp.beginMulticast(MCAST_IP, UDP_PORT) || _udp.begin(UDP_PORT);
            }
            if (_udpActive) pumpUdp();
        } else {
            if (_udpActive) {
                _udp.stop();
                _udpActive = false;
            }
            /* Only run BLE while WiFi radio is asleep (WIFI_OFF) and switch has bound lights */
            _bleWanted = Wifi::isAsleep() && hasBoundPeers();
        }

        pumpBle();

        /* Sync satellite LEDs whenever a peer transport becomes available */
        const bool ready = isReady();
        if (ready && !_wasReady) {
            Lights::syncSatellites();
        }
        _wasReady = ready;
    }

    static void send(PeerFrame& f) {
        if (f.lightId == 0 || _otaPaused) return;
        signFrame(f);
        if (_udpActive) {
            enqueueTx(f, 2); // Immediate send + 1 DTIM repeat 120 ms later
        } else if (_bleWanted) {
            enqueueTx(f, 1); // Single 180 ms BLE advertising burst (~9 packets)
        }
    }

    void sendCommand(uint16_t lightId, FrameType cmd) {
        PeerFrame f = {};
        f.type    = static_cast<uint8_t>(cmd);
        f.lightId = lightId;
        f.ttl     = 1;
        send(f);
    }

    void sendState(uint16_t lightId, bool on, bool locked) {
        PeerFrame f = {};
        f.type    = static_cast<uint8_t>(FrameType::STATE);
        f.lightId = lightId;
        f.state   = static_cast<uint8_t>((on ? 0x01 : 0x00) | (locked ? 0x02 : 0x00));
        f.ttl     = 1;
        send(f);
    }

    void requestState(uint16_t lightId) {
        PeerFrame f = {};
        f.type    = static_cast<uint8_t>(FrameType::STATE_REQ);
        f.lightId = lightId;
        f.ttl     = 1;
        send(f);
    }
}

#else

namespace Peer {
    void setup() {}
    void update() {}
    void stopBleForWifi() {}
    void pauseForOta() {}
    void resumeAfterOta() {}
    bool isReady() { return false; }
    void sendCommand(uint16_t, FrameType) {}
    void sendState(uint16_t, bool, bool) {}
    void requestState(uint16_t) {}
}

#endif
