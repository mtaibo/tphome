#include "actions.h"
#include "buttons.h"
#include "settings.h"
#include "mode.h"
#include "ap.h"
#include "leds.h"

#if defined(DEVICE_TYPE_BLIND)
    #include "blinds.h"
#elif defined(DEVICE_TYPE_LIGHT)
    #include "lights.h"
    #include "commands.h"
    #include "network.h"
#endif

namespace Actions {
    void check() {

        #if defined(DEVICE_TYPE_BLIND)

            /* Locked by an admin, presses are dropped (connection mode included) */
            if (Mode::is(Mode::Value::LOCKED)) return;

            if (Mode::is(Mode::Value::CONNECTION)) {

                if (auto action = Buttons::getAction(Pins::BTN_TOP)) {
                    if (action == Buttons::SHORT) Mode::set(Mode::Value::NORMAL);
                    else if (action == Buttons::MEDIUM) {}
                    else if (action == Buttons::LONG) {}
                }

                else if (auto action = Buttons::getAction(Pins::BTN_MID)) {
                    if (action == Buttons::SHORT) {Blinds::stop(); AP::start();}
                    else if (action == Buttons::MEDIUM) {}
                    else if (action == Buttons::LONG) {}
                }

                else if (auto action = Buttons::getAction(Pins::BTN_BTM)) {
                    if (action == Buttons::SHORT) {Blinds::stop(); Settings::reboot();}
                    else if (action == Buttons::MEDIUM) {}
                    else if (action == Buttons::LONG) {}
                }

            } else {

                if (auto action = Buttons::getAction(Pins::BTN_TOP)) {
                    if (action == Buttons::SHORT) Blinds::Position::set(10000);
                    else if (action == Buttons::MEDIUM) {
                        if (Settings::state.currentPosition < Settings::prefs.downPosition) 
                            Blinds::Position::set(Settings::prefs.downPosition);
                    }
                    else if (action == Buttons::LONG) {Blinds::stop(); Mode::set(Mode::Value::CONNECTION);}
                }

                else if (auto action = Buttons::getAction(Pins::BTN_MID)) {
                    if (action == Buttons::SHORT) Blinds::stop();
                    else if (action == Buttons::MEDIUM) {}
                    else if (action == Buttons::LONG) {}
                }

                else if (auto action = Buttons::getAction(Pins::BTN_BTM)) {

                    if (action == Buttons::SHORT) {
                        if (Settings::state.currentPosition > Settings::prefs.downPosition) {
                            Blinds::Position::set(Settings::prefs.downPosition);
                        } else Blinds::Position::set(0);
                    }

                    else if (action == Buttons::MEDIUM) Blinds::Position::set(0);
                    else if (action == Buttons::LONG) {}
                }
            }

        #elif defined(DEVICE_TYPE_LIGHT)

            /* Locked by an admin, touches are dropped (connection mode included) */
            if (Mode::is(Mode::Value::LOCKED)) return;

            for (uint8_t ch = 0; ch < Settings::board.channels && ch < Settings::MAX_CHANNELS; ++ch) {
                auto action = Buttons::getChannelAction(ch);
                if (!action) continue;

                /* Connection mode: button 0 short starts AP, medium reboots, any long exits */
                if (Mode::is(Mode::Value::CONNECTION)) {
                    if (action == Buttons::LONG) Mode::set(Mode::Value::NORMAL);
                    else if (ch == 0 && action == Buttons::SHORT) AP::start();
                    else if (ch == 0 && action == Buttons::MEDIUM) Settings::reboot();
                }

                /* Normal mode: touch toggles channel (MASTER or SATELLITE),
                 * 2 s hold with scene & MQTT publishes scene event without toggling,
                 * 5 s enters connection mode */
                else {
                    if (action == Buttons::LONG) {
                        Mode::set(Mode::Value::CONNECTION);
                    } else if (action == Buttons::SCENE) {
                        const uint8_t sceneId = Settings::scenes[ch];
                        if (sceneId > 0 && Network::isConnected() && !Lights::isLocked(ch)) {
                            Commands::publishSceneEvent(ch, sceneId);
                        }
                    } else {
                        Lights::press(ch);
                    }
                }
            }

        #endif
    }
}
