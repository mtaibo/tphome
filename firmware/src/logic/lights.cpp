#if defined(DEVICE_TYPE_LIGHT)

#include <Arduino.h>

#include "lights.h"
#include "settings.h"
#include "leds.h"
#include "mode.h"
#include "commands.h"
#include "peer.h"
#include "hardware/board.h"

namespace Lights {

    /* Satellite press guard & authoritative state reconciliation:
     * - Cooldown prevents rapid satellite spam from racing across WiFi DTIM windows.
     * - Once synced with the Master, satellite sends idempotent CMD_ON / CMD_OFF
     *   (never a second non-idempotent CMD_TOGGLE with a new seq!).
     * - If no STATE reply arrives within SYNC_TIMEOUT_MS, request authoritative STATE_REQ. */
    static constexpr uint32_t SATELLITE_COOLDOWN_MS     = 350;
    static constexpr uint32_t SATELLITE_SYNC_TIMEOUT_MS = 700;

    static bool     _on[Settings::MAX_CHANNELS]           = {};
    static bool     _peerLocked[Settings::MAX_CHANNELS]   = {};
    static bool     _peerSynced[Settings::MAX_CHANNELS]   = {};
    static uint32_t _lastSatPressMs[Settings::MAX_CHANNELS] = {};

    struct SatelliteSync {
        bool     pending = false;
        uint32_t at      = 0;
    };
    static SatelliteSync _syncWait[Settings::MAX_CHANNELS] = {};

    static inline uint8_t channelCount() {
        return Settings::board.channels <= Settings::MAX_CHANNELS
            ? Settings::board.channels
            : Settings::MAX_CHANNELS;
    }

    static bool _relayOwnedByMaster(uint8_t relayIdx) {
        const uint8_t count = channelCount();
        for (uint8_t i = 0; i < count; ++i) {
            const auto& b = Settings::prefs.ch[i];
            if (b.role == Settings::ROLE_MASTER && b.relayIdx == relayIdx) return true;
        }
        return false;
    }

    /* On Bseed 2G, Button 1's blue LED is hardwired to Relay 1 (P24) with board.led[0] == NO_PIN.
     * When a SATELLITE channel has no dedicated LED pin and explicitly sets relayIdx < MAX_CHANNELS
     * (and no MASTER owns that relay), drive that unwired relay to mirror the light's status LED. */
    static bool _isSatelliteLedRelay(uint8_t ch) {
        if (ch >= channelCount()) return false;
        const auto& b = Settings::prefs.ch[ch];
        return b.role == Settings::ROLE_SATELLITE
            && Settings::board.led[ch] == Pins::NO_PIN
            && b.relayIdx < Settings::MAX_CHANNELS
            && !_relayOwnedByMaster(b.relayIdx);
    }

    static void _applyLocal(uint8_t ch, bool on) {
        _on[ch] = on;
        const auto& b = Settings::prefs.ch[ch];
        if (b.role == Settings::ROLE_MASTER && b.relayIdx < Settings::MAX_CHANNELS) {
            Hardware::setRelay(b.relayIdx, on);
        }
        Settings::state.on[ch] = on ? 1 : 0;
    }

    static void _showChannelLed(uint8_t ch) {
        const bool show = Mode::is(Mode::Value::NORMAL)
            && !isLocked(ch)
            && Settings::prefs.ch[ch].role != Settings::ROLE_OFF
            && _on[ch];

        const uint8_t ledPin = Settings::board.led[ch];
        if (ledPin != Pins::NO_PIN) {
            if (Mode::is(Mode::Value::NORMAL)) {
                Leds::set(ledPin, show ? Leds::ON : Leds::OFF);
            }
            return;
        }

        if (_isSatelliteLedRelay(ch)) {
            Hardware::setRelay(Settings::prefs.ch[ch].relayIdx, show);
        }
    }

    void showState() {
        for (uint8_t ch = 0; ch < channelCount(); ++ch) {
            _showChannelLed(ch);
        }
    }

    bool isLocked(uint8_t ch) {
        if (Settings::locked) return true;
        if (ch >= channelCount()) return true;
        if (Settings::prefs.ch[ch].role == Settings::ROLE_SATELLITE && _peerLocked[ch]) return true;
        return (Settings::prefs.ch[ch].flags & Settings::CH_FLAG_LOCKED) != 0;
    }

    void setChannelLock(uint8_t ch, bool lock) {
        if (ch >= channelCount()) return;
        auto& flags = Settings::prefs.ch[ch].flags;
        const bool wasLocked = (flags & Settings::CH_FLAG_LOCKED) != 0;
        if (lock != wasLocked) {
            if (lock) flags |= Settings::CH_FLAG_LOCKED;
            else      flags &= static_cast<uint8_t>(~Settings::CH_FLAG_LOCKED);
            Settings::savePrefs();
            _showChannelLed(ch);
        }

        const auto& b = Settings::prefs.ch[ch];
        if (b.role == Settings::ROLE_MASTER && b.lightId != 0) {
            Peer::sendState(b.lightId, _on[ch], isLocked(ch));
        }
    }

    void setup() {
        for (uint8_t ch = 0; ch < channelCount(); ++ch) {
            const auto& b = Settings::prefs.ch[ch];
            if (b.role == Settings::ROLE_MASTER) {
                switch (b.powerOn) {
                    case Settings::POWER_ON_ON:   _applyLocal(ch, true); break;
                    case Settings::POWER_ON_LAST: _applyLocal(ch, Settings::state.on[ch] == 1); break;
                    default:                      _applyLocal(ch, false); break;
                }
            } else {
                /* SATELLITE / OFF never energizes a local relay */
                _on[ch] = false;
                if (b.relayIdx < Settings::MAX_CHANNELS) Hardware::setRelay(b.relayIdx, false);
            }
        }
        showState();
    }

    void set(uint8_t ch, bool on) {
        if (ch >= channelCount()) return;

        const auto& b = Settings::prefs.ch[ch];
        if (b.role == Settings::ROLE_OFF) return;

        /* Locked by an admin: light stays as it was, still answer MQTT/peers */
        if (isLocked(ch)) {
            if (b.role == Settings::ROLE_MASTER && b.lightId != 0) {
                Peer::sendState(b.lightId, _on[ch], true);
            }
            Commands::publishState();
            return;
        }

        if (b.role == Settings::ROLE_SATELLITE) {
            if (b.lightId != 0) {
                Peer::sendCommand(b.lightId, on ? Peer::FrameType::CMD_ON : Peer::FrameType::CMD_OFF);
            }
            return;
        }

        /* MASTER channel */
        if (on != _on[ch]) {
            _applyLocal(ch, on);
            if (b.powerOn == Settings::POWER_ON_LAST) Settings::markStateDirty();
            _showChannelLed(ch);
        }

        if (b.lightId != 0) {
            Peer::sendState(b.lightId, _on[ch], false);
        }

        Commands::publishState(); // Also answers a command that changed nothing
    }

    void toggle(uint8_t ch) {
        if (ch >= channelCount()) return;
        const auto& b = Settings::prefs.ch[ch];
        if (b.role == Settings::ROLE_SATELLITE) {
            press(ch);
            return;
        }
        set(ch, !_on[ch]);
    }

    void press(uint8_t ch) {
        if (ch >= channelCount()) return;
        if (isLocked(ch)) return;

        const auto& b = Settings::prefs.ch[ch];
        if (b.role == Settings::ROLE_MASTER) {
            set(ch, !_on[ch]);
        } else if (b.role == Settings::ROLE_SATELLITE && b.lightId != 0) {
            const uint32_t now = millis();
            if (_lastSatPressMs[ch] != 0 && (now - _lastSatPressMs[ch]) < SATELLITE_COOLDOWN_MS) {
                return; // Ignore rapid satellite spam while previous command is in flight
            }
            _lastSatPressMs[ch] = now;

            if (_peerSynced[ch]) {
                /* Idempotent target command: safe across UDP DTIM repeats & zero double-toggles */
                const bool target = !_on[ch];
                _on[ch] = target;
                _showChannelLed(ch);
                Peer::sendCommand(b.lightId, target ? Peer::FrameType::CMD_ON : Peer::FrameType::CMD_OFF);
            } else {
                Peer::sendCommand(b.lightId, Peer::FrameType::CMD_TOGGLE);
            }
            _syncWait[ch] = {true, now + SATELLITE_SYNC_TIMEOUT_MS};
        }
    }

    bool isOn(uint8_t ch) {
        return ch < Settings::MAX_CHANNELS ? _on[ch] : false;
    }

    void syncSatellites() {
        for (uint8_t ch = 0; ch < channelCount(); ++ch) {
            const auto& b = Settings::prefs.ch[ch];
            if (b.role == Settings::ROLE_SATELLITE && b.lightId != 0) {
                Peer::requestState(b.lightId);
            }
        }
    }

    void onConfigChanged() {
        bool relayOwned[Settings::MAX_CHANNELS] = {};
        const uint8_t count = channelCount();

        for (uint8_t ch = 0; ch < count; ++ch) {
            const auto& b = Settings::prefs.ch[ch];
            if (b.role == Settings::ROLE_MASTER && b.relayIdx < Settings::MAX_CHANNELS) {
                relayOwned[b.relayIdx] = true;
                Hardware::setRelay(b.relayIdx, _on[ch]);
            } else if (b.role == Settings::ROLE_OFF) {
                _on[ch] = false;
                Settings::state.on[ch] = 0;
            } else if (b.role == Settings::ROLE_SATELLITE) {
                _peerSynced[ch] = false;
                if (_isSatelliteLedRelay(ch)) {
                    relayOwned[b.relayIdx] = true;
                }
            }
        }

        /* Immediately turn off any physical relay no longer owned by an active MASTER or satellite LED mirror */
        for (uint8_t r = 0; r < Settings::MAX_CHANNELS; ++r) {
            if (!relayOwned[r]) {
                Hardware::setRelay(r, false);
            }
        }

        showState();
        syncSatellites();
    }

    void onPeerCommand(uint16_t lightId, Peer::FrameType cmd) {
        for (uint8_t ch = 0; ch < channelCount(); ++ch) {
            const auto& b = Settings::prefs.ch[ch];
            if (b.role != Settings::ROLE_MASTER || b.lightId != lightId) continue;

            switch (cmd) {
                case Peer::FrameType::CMD_TOGGLE: set(ch, !_on[ch]); break;
                case Peer::FrameType::CMD_ON:     set(ch, true);     break;
                case Peer::FrameType::CMD_OFF:    set(ch, false);    break;
                case Peer::FrameType::STATE_REQ:
                    Peer::sendState(b.lightId, _on[ch], isLocked(ch));
                    break;
                default: break;
            }
        }
    }

    void onPeerState(uint16_t lightId, bool on, bool locked) {
        for (uint8_t ch = 0; ch < channelCount(); ++ch) {
            auto& b = Settings::prefs.ch[ch];
            if (b.role != Settings::ROLE_SATELLITE || b.lightId != lightId) continue;

            _syncWait[ch].pending = false;
            _peerSynced[ch] = true;
            _on[ch] = on;
            _peerLocked[ch] = locked;
            _showChannelLed(ch);
        }
    }

    void update() {
        Settings::flushStateIfDue();
        const uint32_t now = millis();
        for (uint8_t ch = 0; ch < channelCount(); ++ch) {
            if (_syncWait[ch].pending && static_cast<int32_t>(now - _syncWait[ch].at) >= 0) {
                _syncWait[ch].pending = false;
                const auto& b = Settings::prefs.ch[ch];
                if (b.role == Settings::ROLE_SATELLITE && b.lightId != 0 && !isLocked(ch)) {
                    /* Reconcile with Master's authoritative state instead of re-toggling */
                    Peer::requestState(b.lightId);
                }
            }
        }
    }
}

#endif // DEVICE_TYPE_LIGHT
