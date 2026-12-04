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
         * and state work the same from the API */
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
            OTA       = 0xA0, // 3 bytes payload with firmware version
            REBOOT    = 0xA1, // No payload
            RESET_MEM = 0xA2, // No payload
            GET_INFO  = 0xA3, // No payload
            SET_PREFS = 0xA5, // sizeof(Settings::Prefs) bytes
            SET_LOCK  = 0xA6, // 1 byte: 1 locks, 0 unlocks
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

    /* Report the device state: 2 bytes for every kind of switch, so they never
     * clash with the 1-byte ping answer. Blinds: position and motor state.
     * Lights: 100 or 0 (on or off, a dimmer could send its level) and 0 */
    void publishState() {

        /* Defining the State struct that is sent to mqtt client */
        struct __attribute__((packed)) State {
            uint8_t position;
            uint8_t state;
        } payload {
            #if defined(DEVICE_TYPE_BLIND)
                (uint8_t) (Settings::state.currentPosition / 100),
                (uint8_t) Blinds::state()
            #elif defined(DEVICE_TYPE_LIGHT)
                (uint8_t) (Lights::isOn() ? 100 : 0),
                0
            #endif
        };

        Mqtt::publish(Mqtt::topics.state,
                            reinterpret_cast<const uint8_t*>(&payload),
                            sizeof(State));
    }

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
    
        /* Info struct to provide current info stored on device*/
        struct __attribute__((packed)) Info {
            DeviceID id;                // 3 bytes
            uint8_t version[3];         // 3 byte
            uint8_t mac[2];             // 2 bytes
            Settings::Prefs prefs;      // 7 bytes on blinds, 1 on lights
            uint8_t locked;             // 1 byte, appended so older APIs still read the first 15
        } info;

        info.id = ID;

        info.version[0] = Settings::config.version[0];
        info.version[1] = Settings::config.version[1];
        info.version[2] = Settings::config.version[2];

        info.mac[0] = MAC[4];
        info.mac[1] = MAC[5];

        info.prefs = Settings::prefs;
        info.locked = Settings::locked ? 1 : 0;

        Mqtt::publish(
            Mqtt::topics.state,
            reinterpret_cast<const uint8_t*>(&info),
            sizeof(Info)
        );
    }

    static void handleCmd(uint8_t cmd) {

        #if defined(DEVICE_TYPE_BLIND)

            if (cmd <= 100) {Blinds::Position::set(cmd * 100); return;}

            switch (static_cast<Cmd>(cmd)) {
                case Cmd::UP: Blinds::Position::set(10000); break;
                case Cmd::DOWN:
                    if (Settings::state.currentPosition > Settings::prefs.downPosition) {
                        Blinds::Position::set(Settings::prefs.downPosition);
                    } else Blinds::Position::set(0);
                    break;
                case Cmd::STOP: Blinds::stop(); break;
                case Cmd::PING: ping(); break;
                case Cmd::STATE: publishState(); break;
                default: break;
            }

        #elif defined(DEVICE_TYPE_LIGHT)

            if (cmd <= 100) {Lights::set(cmd > 0); return;}

            switch (static_cast<Cmd>(cmd)) {
                case Cmd::ON: Lights::set(true); break;
                case Cmd::OFF: Lights::set(false); break;
                case Cmd::TOGGLE: Lights::toggle(); break;
                case Cmd::PING: ping(); break;
                case Cmd::STATE: publishState(); break;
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
            #endif

            case AdminCmd::SET_PREFS:
                if (dataLen == sizeof(Settings::Prefs)) {
                    memcpy(&Settings::prefs, data, sizeof(Settings::Prefs));
                    Settings::save();
                } break;

            case AdminCmd::SET_LOCK:
                if (dataLen == 1 && data[0] <= 1) {
                    const bool lock = data[0] == 1;
                    if (lock != Settings::locked) {
                        if (lock) stopDevice(); // Stop first, so the position it ends at is the one kept
                        Settings::saveState(); // Same flash as the lock, no write if it didn't change
                        Settings::locked = lock;
                        Settings::saveLock();
                        Mode::set(lock ? Mode::LOCKED : Mode::NORMAL);
                    }
                    publishInfo(); // Confirms the lock state to the API
                } break;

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

            /* The ID alone keeps the default preferences (the API sends lights just the ID) */
            const bool withPrefs = length == sizeof(ProvisionData);
            if (!withPrefs && length != sizeof(DeviceID)) return; // Check length

            /* Build new deviceID and apply preferences */
            const auto* prov = reinterpret_cast<const ProvisionData*>(payload);
            snprintf(Settings::config.deviceID, 6, "%c%02d%02d",
                     prov->id.type, prov->id.zone % 100, prov->id.device % 100);
            if (withPrefs) Settings::prefs = prov->prefs;

            /* Reboot with new deviceID to build new topics */
            stopDevice();
            Settings::save();
            Settings::reboot();
            return;
        }

        /* Common topic commands */
        if (strcmp(topic, Mqtt::topics.cmd) == 0) {
            handleCmd(payload[0]);
        }

        /* Admin topic commands */
        else if (strcmp(topic, Mqtt::topics.admin) == 0) {
            handleAdmin(payload, length);
        }
    }
}
