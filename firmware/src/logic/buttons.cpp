#include "buttons.h"
#include "defaults.h"
#include "settings.h"
#include "mode.h"
#include "hardware/board.h"

#if defined(DEVICE_TYPE_LIGHT)
    #include "lights.h"
    #include "network.h"
#endif

namespace Buttons {

    /* Struct to store the result of each button check */
    struct ButtonState {
        uint8_t pin;
        Action action;
    };

    /* Array that stores every button with its corresponding next action */
    #if defined(DEVICE_TYPE_BLIND)
        static ButtonState _states[] = {
            {Pins::BTN_TOP, NONE}, {Pins::BTN_MID, NONE}, {Pins::BTN_BTM, NONE}
        };

        /* Private function to translate duration to Action */
        static Action _translate(uint16_t duration) {
            if (duration >= Defaults::LONG_PULSE) return LONG;
            else if (duration >= Defaults::SHORT_PULSE) return MEDIUM;
            else if (duration >= 5) return SHORT;
            else return NONE;
        }
    #elif defined(DEVICE_TYPE_LIGHT)
        static constexpr uint32_t SCENE_HOLD_MS = 2000; // 2.0 s hold arms scene
        static constexpr uint32_t LONG_HOLD_MS  = 5000; // 5.0 s hold enters connection mode

        struct ChannelTracker {
            bool instantFired = false;
            bool deferredMode = false;
            bool sceneArmed   = false;
            bool longFired    = false;
        };

        static Action         _channelActions[Settings::MAX_CHANNELS] = {NONE, NONE};
        static ChannelTracker _trackers[Settings::MAX_CHANNELS]       = {};

        static bool _canTriggerScene(uint8_t ch) {
            return Mode::is(Mode::Value::NORMAL)
                && !Lights::isLocked(ch)
                && Settings::scenes[ch] > 0
                && Network::isConnected();
        }
    #endif

    /* Function that introduces next action to the button state array */
    void update() {
        #if defined(DEVICE_TYPE_BLIND)
            _states[0].action = _translate(Hardware::BtnTop::getDuration());
            _states[1].action = _translate(Hardware::BtnMid::getDuration());
            _states[2].action = _translate(Hardware::BtnBtm::getDuration());
        #elif defined(DEVICE_TYPE_LIGHT)
            const uint8_t count = Settings::board.channels <= Settings::MAX_CHANNELS
                ? Settings::board.channels
                : Settings::MAX_CHANNELS;

            for (uint8_t ch = 0; ch < count; ++ch) {
                const auto s = Hardware::btn(ch).poll();
                auto& t = _trackers[ch];

                if (Mode::is(Mode::Value::LOCKED)) {
                    t = {};
                    _channelActions[ch] = NONE;
                    continue;
                }

                if (s.released) {
                    if (!t.longFired) {
                        if (Mode::is(Mode::Value::CONNECTION)) {
                            if (s.releaseDurationMs >= LONG_HOLD_MS)       _channelActions[ch] = LONG;
                            else if (s.releaseDurationMs >= SCENE_HOLD_MS) _channelActions[ch] = MEDIUM;
                            else                                           _channelActions[ch] = SHORT;
                        } else {
                            if (t.sceneArmed) {
                                if (_canTriggerScene(ch)) _channelActions[ch] = SCENE;
                            } else if (!t.instantFired) {
                                _channelActions[ch] = SHORT;
                            }
                        }
                    }
                    t = {};
                } else if (s.pressed) {
                    if (!t.instantFired && !t.deferredMode && !t.longFired) {
                        if (Mode::is(Mode::Value::NORMAL) && !_canTriggerScene(ch)) {
                            /* No scene (or offline): instant toggle on press (< 20 ms) */
                            _channelActions[ch] = SHORT;
                            t.instantFired = true;
                        } else {
                            t.deferredMode = true;
                        }
                    }

                    if (!t.longFired && s.holdMs >= LONG_HOLD_MS) {
                        /* 5 s hold cancels any armed scene and enters/exits connection mode */
                        t.longFired = true;
                        t.sceneArmed = false;
                        _channelActions[ch] = LONG;
                    } else if (t.deferredMode && !t.longFired && Mode::is(Mode::Value::NORMAL)) {
                        if (s.holdMs >= SCENE_HOLD_MS && _canTriggerScene(ch)) {
                            t.sceneArmed = true;
                        } else if (t.sceneArmed && !_canTriggerScene(ch)) {
                            t.sceneArmed = false;
                        }
                    }
                }
            }
        #endif
    }

    /* Function that handles each button action based on buttons state array */
    Action getAction(uint8_t pin) {
        #if defined(DEVICE_TYPE_BLIND)
            for (auto &state : _states) {
                if (state.pin == pin) {
                    Action action = state.action;
                    state.action = NONE;
                    return action;
                }
            }
        #elif defined(DEVICE_TYPE_LIGHT)
            for (uint8_t ch = 0; ch < Settings::board.channels && ch < Settings::MAX_CHANNELS; ++ch) {
                if (Settings::board.btn[ch] == pin) return getChannelAction(ch);
            }
        #endif
        return NONE;
    }

    #if defined(DEVICE_TYPE_LIGHT)
        Action getChannelAction(uint8_t ch) {
            if (ch >= Settings::MAX_CHANNELS) return NONE;
            Action action = _channelActions[ch];
            _channelActions[ch] = NONE;
            return action;
        }

        bool isAnyPressed() {
            for (uint8_t ch = 0; ch < Settings::board.channels && ch < Settings::MAX_CHANNELS; ++ch) {
                if (Hardware::btn(ch).isPressed()) return true;
            }
            return false;
        }

        bool isSceneArmed() {
            for (uint8_t ch = 0; ch < Settings::board.channels && ch < Settings::MAX_CHANNELS; ++ch) {
                if (_trackers[ch].sceneArmed) return true;
            }
            return false;
        }
    #endif
}
