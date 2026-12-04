#if defined(DEVICE_TYPE_LIGHT)

#include <Arduino.h>

#include "lights.h"
#include "settings.h"
#include "leds.h"
#include "mode.h"
#include "commands.h"
#include "hardware/board.h"

namespace Lights {

    static bool _on = false;

    static void _apply(bool on) {
        _on = on;
        Hardware::Relay::set(on);
        Settings::state.on = on ? 1 : 0;
    }

    void showState() {
        if (Mode::is(Mode::Value::NORMAL)) Leds::set(Pins::LED_STATE, _on ? Leds::ON : Leds::OFF);
    }

    void setup() {
        switch (Settings::prefs.powerOn) {
            case Settings::POWER_ON_ON:   _apply(true); break;
            case Settings::POWER_ON_LAST: _apply(Settings::state.on == 1); break;
            default:                      _apply(false); break;
        }
        showState();
    }

    void set(bool on) {

        /* Locked by an admin: the light stays as it was */
        if (Settings::locked) return;

        if (on != _on) {
            _apply(on);

            /* Only worth a flash write when the state comes back after a power cut */
            if (Settings::prefs.powerOn == Settings::POWER_ON_LAST) Settings::saveState();
            showState();
        }

        Commands::publishState(); // Also answers a command that changed nothing
    }

    void toggle() { set(!_on); }

    bool isOn() { return _on; }

    void update() {}
}

#endif // DEVICE_TYPE_LIGHT
