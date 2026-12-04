#ifndef LIGHTS_H
#define LIGHTS_H

namespace Lights {

    void setup();          // Apply the power-on preference, call it after the hardware
    void set(bool on);     // Every change goes through here, buttons and MQTT alike
    void toggle();
    bool isOn();
    void showState();      // Put the state led back after another mode used it
    void update();
}

#endif // LIGHTS_H
