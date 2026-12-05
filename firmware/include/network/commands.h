#ifndef COMMANDS_H
#define COMMANDS_H

#include <stdint.h>

namespace Commands {

    void publishState(); // Report blind position and motor state
    #if defined(DEVICE_TYPE_LIGHT)
        void publishSceneEvent(uint8_t ch, uint8_t sceneId); // Publish [0x01, ch, sceneId] on tp/{ID}/e
    #endif

    /* Sends delayed answers, call it while MQTT is connected */
    void update();

    void callback(char* topic, uint8_t* payload, unsigned int length);
}

#endif // COMMANDS_H
