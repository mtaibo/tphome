#include "mode.h"
#include "leds.h"
#include "settings.h"

#if defined(DEVICE_TYPE_LIGHT)
    #include "lights.h"
#endif

namespace Mode {

    static Value current = NORMAL;

    bool is(Value mode) { return current == mode; }

    void set(Value mode) {

        if (mode == current) return;

        #if defined(DEVICE_TYPE_BLIND)

            if (mode == NORMAL) {
                if (current == LOCKED) Hardware::enableLight();
                Leds::set(Pins::LED_TOP, Leds::OFF);
                Leds::set(Pins::LED_MID, Leds::OFF);
                Leds::set(Pins::LED_BTM, Leds::OFF);
                Leds::set(Pins::LED_GREEN, Leds::OFF);
            }

            else if (mode == CONNECTION) {
                Leds::set(Pins::LED_TOP, Leds::BLINK);
                Leds::set(Pins::LED_MID, Leds::ON);
                Leds::set(Pins::LED_BTM, Leds::ON);
                Leds::set(Pins::LED_GREEN, Leds::OFF);
            }

            else if (mode == LOCKED) Leds::off(); // Backlight too

            current = mode;

        #elif defined(DEVICE_TYPE_LIGHT)

            const Value previous = current;
            current = mode; // Before showState(), it only draws in NORMAL

            if (mode == NORMAL) {
                if (previous == LOCKED) Hardware::enableLight();
                Leds::set(Settings::board.ledNet, Leds::OFF); // Network::update sets it again
                Lights::showState();
            }

            else if (mode == CONNECTION) {
                for (uint8_t ch = 0; ch < Settings::board.channels && ch < Settings::MAX_CHANNELS; ++ch) {
                    Leds::set(Settings::board.led[ch], Leds::OFF);
                }
                Lights::showState(); // Turns off satellite LED-mirror relays while in CONNECTION mode
            }

            else if (mode == LOCKED) {
                Leds::off(); // Backlight too
                Lights::showState(); // Turns off satellite LED-mirror relays while locked
            }

        #endif
    }
}
