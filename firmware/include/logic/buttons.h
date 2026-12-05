#ifndef BUTTONS_H
#define BUTTONS_H

#include <stdint.h>

namespace Buttons {

    /* Enums to simplify code */
    enum Action { NONE, SHORT, MEDIUM, LONG, SCENE };

    void update();

    /* Returns the pending action of the button and clears it */
    Action getAction(uint8_t pin);

    #if defined(DEVICE_TYPE_LIGHT)
        /* Channel-indexed action for unified 1G/2G light switches */
        Action getChannelAction(uint8_t ch);
        bool isAnyPressed();
        bool isSceneArmed();
    #endif
}

#endif // BUTTONS_H
