#include "buttons.h"
#include "defaults.h"
#include "settings.h"
#include "hardware/board.h"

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
    #elif defined(DEVICE_TYPE_LIGHT)
        static Action _channelActions[Settings::MAX_CHANNELS] = {NONE, NONE};
    #endif

    /* Private function to translate duration to Action */
    static Action _translate(uint16_t duration) {
        if (duration >= Defaults::LONG_PULSE) return LONG;
        else if (duration >= Defaults::SHORT_PULSE) return MEDIUM;
        else if (duration >= 5) return SHORT;
        else return NONE;
    }

    /* Function that introduces next action to the button state array */
    void update() {
        #if defined(DEVICE_TYPE_BLIND)
            _states[0].action = _translate(Hardware::BtnTop::getDuration());
            _states[1].action = _translate(Hardware::BtnMid::getDuration());
            _states[2].action = _translate(Hardware::BtnBtm::getDuration());
        #elif defined(DEVICE_TYPE_LIGHT)
            for (uint8_t ch = 0; ch < Settings::board.channels && ch < Settings::MAX_CHANNELS; ++ch) {
                Action act = _translate(Hardware::btn(ch).getDuration());
                if (act != NONE) _channelActions[ch] = act;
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
    #endif
}
