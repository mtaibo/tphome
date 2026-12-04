#ifndef OTA_UPDATE_H
#define OTA_UPDATE_H

#include <stdint.h>

namespace Ota {
    /* version: the 3 bytes of the firmware being installed, only stored if the update succeeds */
    void start(const uint8_t* version);
}

#endif // OTA_UPDATE_H
