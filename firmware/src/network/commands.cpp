#include <Arduino.h>

#include "commands.h"
#include "settings.h"
#include "mqtt.h"
#include "ota_update.h"
#include "mode.h"

#if defined(DEVICE_TYPE_BLIND)
    #include "blinds.h"
#elif defined(DEVICE_TYPE_LIGHT)
    #include "lights.h"
#endif
#include "hardware/board.h"

namespace Commands {

    #if defined(DEVICE_TYPE_BLIND)

        enum class Cmd : uint8_t {
            UP    = 0xC0,
            DOWN  = 0xC1,
            STOP  = 0xC2,
            PING  = 0xC3,
            STATE = 0xC4
        };

    #elif defined(DEVICE_TYPE_LIGHT)

        /* Same bytes as the blinds, so 0x00-0x64 (0 off, anything else on), ping
         * and state work the same from the API. A 2-byte payload [cmd, ch] targets
         * channel ch (0..1) on multi-gang switches; 1-byte defaults to channel 0 */
        enum class Cmd : uint8_t {
            ON     = 0xC0,
            OFF    = 0xC1,
            TOGGLE = 0xC2,
            PING   = 0xC3,
            STATE  = 0xC4
        };

    #endif

    #if defined(DEVICE_TYPE_BLIND)

        enum class AdminCmd : uint8_t {
            OTA       = 0xA0, // 3 bytes payload with firmware version
            REBOOT    = 0xA1, // No payload
            RESET_MEM = 0xA2, // No payload
            GET_INFO  = 0xA3, // No payload
            SET_POS   = 0xA4, // uint16_t (0-10000)
            SET_PREFS = 0xA5, // sizeof(Settings::Prefs) bytes
            SET_LOCK  = 0xA6, // 1 byte: 1 locks, 0 unlocks
        };

    #elif defined(DEVICE_TYPE_LIGHT)

        enum class AdminCmd : uint8_t {
            OTA         = 0xA0, // 3 bytes payload with firmware version
            REBOOT      = 0xA1, // No payload
            RESET_MEM   = 0xA2, // No payload
            GET_INFO    = 0xA3, // No payload
            SET_PREFS   = 0xA5, // 1 byte (legacy ch0 powerOn) or sizeof(Settings::Prefs) (12 B)
            SET_LOCK    = 0xA6, // 1 byte (device lock) or 2 bytes [lock, ch] (per-channel lock)
            SET_CHANNEL = 0xA7, // 7 bytes: [ch, ChannelBinding(6)]
            SET_PINS    = 0xA8, // 10 bytes (BoardPins) or 1 byte preset (0 = 1G, 1 = 2G)
            SET_SCENES  = 0xA9, // 2 bytes: [scene0, scene1] (0 = none, 1..255 = scene ID)
        };

    #endif

    /* Assign a new deviceID to an unconfigured device */
    struct __attribute__((packed)) DeviceID {
        char    type;
        uint8_t zone;
        uint8_t device;
    };

    /* Combined deviceID + preferences for initial provisioning */
    struct __attribute__((packed)) ProvisionData {
        DeviceID id;
        Settings::Prefs prefs;
    };

    #if defined(DEVICE_TYPE_LIGHT)
        /* Atomic v2.1 provisioning: DeviceID(3) + Prefs(12) + BoardPins(10) = 25 B */
        struct __attribute__((packed)) ProvisionDataV2 {
            DeviceID id;
            Settings::Prefs prefs;
            Pins::BoardPins board;
        };
        static_assert(sizeof(ProvisionDataV2) == 25, "ProvisionDataV2 must be 25 bytes");
    #endif

    /* Global ping answers are spread over a random delay so every device doesn't
     * publish at once, the wait runs from update() instead of blocking the callback */
    struct PendingPing {
        bool active = false;
        uint32_t since = 0;
        uint32_t wait = 0;
    };

    static PendingPing _pendingPing;

    /* Get, if the device is connected, a 1 */
    static void ping() {
        uint8_t payload = 1;
        Mqtt::publish(Mqtt::topics.state,
                            reinterpret_cast<const uint8_t*>(&payload),
                            sizeof(payload));
    }

    /* Report the device state:
     * - Blinds & 1G lights: 2 bytes (compatible with TPCloud 0.7.11)
     * - 2G lights: 4 bytes [ch0_on, ch1_on, lockMask, channels] */
    void publishState() {

        #if defined(DEVICE_TYPE_BLIND)

            struct __attribute__((packed)) State {
                uint8_t position;
                uint8_t state;
            } payload {
                (uint8_t) (Settings::state.currentPosition / 100),
                (uint8_t) Blinds::state()
            };

            Mqtt::publish(Mqtt::topics.state,
                          reinterpret_cast<const uint8_t*>(&payload),
                          sizeof(State));

        #elif defined(DEVICE_TYPE_LIGHT)

            if (Settings::board.channels <= 1) {
                struct __attribute__((packed)) State1G {
                    uint8_t level;
                    uint8_t reserved;
                } payload {
                    (uint8_t)(Lights::isOn(0) ? 100 : 0),
                    0
                };
                Mqtt::publish(Mqtt::topics.state,
                              reinterpret_cast<const uint8_t*>(&payload),
                              sizeof(State1G));
            } else {
                const uint8_t lockMask =
                    (Lights::isLocked(0) ? 0x01 : 0x00) |
                    (Lights::isLocked(1) ? 0x02 : 0x00);
                struct __attribute__((packed)) State2G {
                    uint8_t level0;
                    uint8_t level1;
                    uint8_t lockMask;
                    uint8_t channels;
                } payload {
                    (uint8_t)(Lights::isOn(0) ? 100 : 0),
                    (uint8_t)(Lights::isOn(1) ? 100 : 0),
                    lockMask,
                    Settings::board.channels
                };
                Mqtt::publish(Mqtt::topics.state,
                              reinterpret_cast<const uint8_t*>(&payload),
                              sizeof(State2G));
            }

        #endif
    }

    #if defined(DEVICE_TYPE_LIGHT)
        void publishSceneEvent(uint8_t ch, uint8_t sceneId) {
            if (sceneId == 0) return;
            const uint8_t payload[3] = {0x01 /* EVT_SCENE */, ch, sceneId};
            Mqtt::publish(Mqtt::topics.event, payload, sizeof(payload));
        }
    #endif

    static void publishInfo() {

        uint8_t MAC[6];
        Hardware::Wifi::macAddress(MAC);

        DeviceID ID;

        /* Read by hand: LibreTiny's C library has no %hhu, sscanf wrote ints over the struct */
        const char* id = Settings::config.deviceID;
        if (strlen(id) >= 5) {
            ID.type   = id[0];
            ID.zone   = (uint8_t) ((id[1] - '0') * 10 + (id[2] - '0'));
            ID.device = (uint8_t) ((id[3] - '0') * 10 + (id[4] - '0'));
        } else {
            ID.type = 'A';
            ID.zone = MAC[4];
            ID.device = MAC[5];
        }

        #if defined(DEVICE_TYPE_BLIND)

            struct __attribute__((packed)) Info {
                DeviceID id;                // 3 bytes
                uint8_t version[3];         // 3 bytes
                uint8_t mac[2];             // 2 bytes
                Settings::Prefs prefs;      // 7 bytes
                uint8_t locked;             // 1 byte
            } info;

            info.id = ID;
            memcpy(info.version, Settings::config.version, 3);
            info.mac[0] = MAC[4];
            info.mac[1] = MAC[5];
            info.prefs  = Settings::prefs;
            info.locked = Settings::locked ? 1 : 0;

        #elif defined(DEVICE_TYPE_LIGHT)

            /* First 10 bytes keep exact v1.0.x layout, 11..22 v2.0 layout, 23..34 v2.1 layout */
            struct __attribute__((packed)) Info {
                DeviceID id;                           // 3 bytes  (0..2)
                uint8_t version[3];                    // 3 bytes  (3..5)
                uint8_t mac[2];                        // 2 bytes  (6..7)
                uint8_t powerOn0;                      // 1 byte   (8)
                uint8_t locked;                        // 1 byte   (9)
                uint8_t channels;                      // 1 byte   (10)
                Settings::Prefs prefs;                 // 12 bytes (11..22)
                Pins::BoardPins board;                 // 10 bytes (23..32)
                uint8_t scenes[Settings::MAX_CHANNELS];// 2 bytes  (33..34)
            } info;

            static_assert(sizeof(Info) == 35, "Light Info must be 35 bytes");

            info.id = ID;
            memcpy(info.version, Settings::config.version, 3);
            info.mac[0]    = MAC[4];
            info.mac[1]    = MAC[5];
            info.powerOn0  = Settings::prefs.ch[0].powerOn;
            info.locked    = Settings::locked ? 1 : 0;
            info.channels  = Settings::board.channels;
            info.prefs     = Settings::prefs;
            info.board     = Settings::board;
            memcpy(info.scenes, Settings::scenes, Settings::MAX_CHANNELS);

        #endif

        Mqtt::publish(
            Mqtt::topics.state,
            reinterpret_cast<const uint8_t*>(&info),
            sizeof(Info)
        );
    }

    static void handleCmd(const uint8_t* payload, unsigned int length) {
        const uint8_t cmd = payload[0];

        #if defined(DEVICE_TYPE_BLIND)

            (void) length;
            if (cmd <= 100) {Blinds::Position::set(cmd * 100, true); return;}

            switch (static_cast<Cmd>(cmd)) {
                case Cmd::UP: Blinds::Position::set(10000, true); break;
                case Cmd::DOWN:
                    if (Settings::state.currentPosition > Settings::prefs.downPosition) {
                        Blinds::Position::set(Settings::prefs.downPosition, true);
                    } else Blinds::Position::set(0, true);
                    break;
                case Cmd::STOP: Blinds::stop(); break;
                case Cmd::PING: ping(); break;
                case Cmd::STATE: publishState(); break;
                default: break;
            }

        #elif defined(DEVICE_TYPE_LIGHT)

            const uint8_t ch = (length >= 2) ? payload[1] : 0;

            if (cmd <= 100) {Lights::set(ch, cmd > 0, true); return;}

            switch (static_cast<Cmd>(cmd)) {
                case Cmd::ON:     Lights::set(ch, true, true); break;
                case Cmd::OFF:    Lights::set(ch, false, true); break;
                case Cmd::TOGGLE: Lights::toggle(ch, true); break;
                case Cmd::PING:   ping(); break;
                case Cmd::STATE:  publishState(); break;
                default: break;
            }

        #endif
    }

    #if defined(DEVICE_TYPE_BLIND)
        static void stopDevice() {Blinds::stop();}
        static bool isIdle() {return Blinds::isIdle();}
    #else
        static void stopDevice() {}
        static bool isIdle() {return true;}
    #endif

    static void handleAdmin(uint8_t* payload, unsigned int length) {
        if (length < 1) return;

        const AdminCmd cmd = static_cast<AdminCmd>(payload[0]);
        const uint8_t* data = payload + 1;
        const uint8_t dataLen = length - 1;

        switch (cmd) {
            case AdminCmd::OTA: // Never while the motor runs, the update blocks for a while
                if (dataLen == 3 && isIdle()) Ota::start(data);
                break;

            case AdminCmd::GET_INFO: if (dataLen == 0) publishInfo(); break;
            case AdminCmd::REBOOT: if (dataLen == 0) {stopDevice(); Settings::reboot();} break;
            case AdminCmd::RESET_MEM: // Clearing the storage would also clear the lock, unlock first
                if (dataLen == 0 && !Settings::locked) {stopDevice(); Settings::reset();} break;

            #if defined(DEVICE_TYPE_BLIND)
                case AdminCmd::SET_POS: // Moving overwrites the position on every loop
                    if (dataLen == sizeof(uint16_t) && Blinds::isIdle()) {
                        memcpy(&Settings::state.currentPosition, data, sizeof(uint16_t));
                        Settings::save();
                    } break;

                case AdminCmd::SET_PREFS:
                    if (dataLen == sizeof(Settings::Prefs)) {
                        Settings::Prefs next;
                        memcpy(&next, data, sizeof(Settings::Prefs));
                        /* Reject zero or excessive travel times that could overheat motor/PSU */
                        if (next.upTime >= 100 && next.upTime <= 12000 &&
                            next.downTime >= 100 && next.downTime <= 12000 &&
                            next.downPosition <= 10000) {
                            Settings::prefs = next;
                            Settings::save();
                        }
                    } break;

                case AdminCmd::SET_LOCK:
                    if (dataLen == 1 && data[0] <= 1) {
                        const bool lock = data[0] == 1;
                        if (lock != Settings::locked) {
                            if (lock) stopDevice();
                            Settings::saveState();
                            Settings::locked = lock;
                            Settings::saveLock();
                            Mode::set(lock ? Mode::LOCKED : Mode::NORMAL);
                        }
                        publishInfo();
                    } break;
            #elif defined(DEVICE_TYPE_LIGHT)
                case AdminCmd::SET_PREFS:
                    if (dataLen == 1 && data[0] <= Settings::POWER_ON_LAST) {
                        Settings::prefs.ch[0].powerOn = data[0];
                        Settings::savePrefs();
                        publishInfo();
                    } else if (dataLen == sizeof(Settings::Prefs)) {
                        memcpy(&Settings::prefs, data, sizeof(Settings::Prefs));
                        Settings::savePrefs();
                        Lights::onConfigChanged();
                        publishInfo();
                        publishState();
                    } break;

                case AdminCmd::SET_LOCK:
                    if (dataLen == 1 && data[0] <= 1) {
                        const bool lock = data[0] == 1;
                        if (lock != Settings::locked) {
                            Settings::saveState();
                            Settings::locked = lock;
                            Settings::saveLock();
                            Mode::set(lock ? Mode::LOCKED : Mode::NORMAL);
                        }
                        publishInfo();
                    } else if (dataLen == 2 && data[0] <= 1 && data[1] < Settings::board.channels) {
                        Lights::setChannelLock(data[1], data[0] == 1);
                        publishInfo();
                        publishState();
                    } break;

                case AdminCmd::SET_CHANNEL:
                    if (dataLen == 1 + sizeof(Settings::ChannelBinding) && data[0] < Settings::MAX_CHANNELS) {
                        const uint8_t ch = data[0];
                        memcpy(&Settings::prefs.ch[ch], data + 1, sizeof(Settings::ChannelBinding));
                        Settings::savePrefs();
                        Lights::onConfigChanged();
                        publishInfo();
                        publishState();
                    } break;

                case AdminCmd::SET_PINS:
                    if (dataLen == sizeof(Pins::BoardPins)) {
                        Pins::BoardPins next;
                        memcpy(&next, data, sizeof(Pins::BoardPins));
                        if (Pins::isValidBoard(next)) {
                            Settings::board = next;
                            Settings::saveBoard();
                            publishInfo();
                            Settings::reboot();
                        }
                    } else if (dataLen == 1 && (data[0] == Pins::PRESET_BSEED_1G || data[0] == Pins::PRESET_BSEED_2G)) {
                        Settings::board = (data[0] == Pins::PRESET_BSEED_2G) ? Pins::bseed2G() : Pins::bseed1G();
                        Settings::saveBoard();
                        publishInfo();
                        Settings::reboot();
                    } break;

                case AdminCmd::SET_SCENES:
                    if (dataLen == Settings::MAX_CHANNELS) {
                        Settings::scenes[0] = data[0];
                        Settings::scenes[1] = data[1];
                        Settings::saveScenes();
                        publishInfo();
                    } break;
            #endif

            default: break;
        }
    }

    void update() {
        if (_pendingPing.active && millis() - _pendingPing.since >= _pendingPing.wait) {
            _pendingPing.active = false;
            ping();
        }
    }

    void callback(char* topic, uint8_t* payload, unsigned int length) {

        if (length == 0) return;

        /* Command for global topic */
        if (strcmp(topic, Mqtt::topics.global) == 0) {
            if (payload[0] == 0x01) _pendingPing = {true, (uint32_t) millis(), (uint32_t) random(50, 1000)};
            return;
        }

        /* Command for non-configured deviceID */
        if (strlen(Settings::config.deviceID) == 4) {

            if (strcmp(topic, Mqtt::topics.def) != 0) return; // Check topic

            /* Accepts DeviceID (3 B), ProvisionData (15 B), or light ProvisionDataV2 (25 B) */
            #if defined(DEVICE_TYPE_LIGHT)
                const bool withBoard = length == sizeof(ProvisionDataV2);
            #else
                const bool withBoard = false;
            #endif
            const bool withPrefs = withBoard || length == sizeof(ProvisionData);
            if (!withPrefs && length != sizeof(DeviceID)) return; // Check length

            /* Build new deviceID and apply preferences */
            const auto* prov = reinterpret_cast<const ProvisionData*>(payload);
            snprintf(Settings::config.deviceID, 6, "%c%02d%02d",
                     prov->id.type, prov->id.zone % 100, prov->id.device % 100);
            if (withPrefs) {
                Settings::prefs = prov->prefs;
            }
            #if defined(DEVICE_TYPE_LIGHT)
                else if (prov->id.type == 'L' && Settings::prefs.ch[0].lightId == 0) {
                    /* Default ch0 logical light ID from Lzzdd when provisioned without explicit bindings */
                    Settings::prefs.ch[0].lightId = static_cast<uint16_t>((prov->id.zone << 8) | prov->id.device);
                }
                if (withBoard) {
                    const auto* prov2 = reinterpret_cast<const ProvisionDataV2*>(payload);
                    if (Pins::isValidBoard(prov2->board)) {
                        Settings::board = prov2->board;
                        Settings::saveBoard();
                    }
                }
            #endif

            /* Reboot with new deviceID to build new topics */
            stopDevice();
            Settings::save();
            Settings::reboot();
            return;
        }

        /* Common topic commands */
        if (strcmp(topic, Mqtt::topics.cmd) == 0) {
            handleCmd(payload, length);
        }

        /* Admin topic commands */
        else if (strcmp(topic, Mqtt::topics.admin) == 0) {
            handleAdmin(payload, length);
        }
    }
}
