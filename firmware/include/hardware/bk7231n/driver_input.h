#ifndef BK7231N_DRIVER_INPUT_H
#define BK7231N_DRIVER_INPUT_H

/* Plain Arduino calls, the compile-time pin reader works on both chips */
#include "hardware/esp8266/driver_input.h"
#include "hardware/bk7231n/pinout.h"

#if defined(LIBRETINY)
extern "C" {
    #include <FreeRTOS.h>
    #include <task.h>
}
#endif

/* Runtime-pin touch input with GPIO CHANGE ISR capture, used by unified 1G/2G
 * light switches whose channel GPIOs come from FlashDB (BoardPins).
 * Zero IRQ/s at idle (preserves DTIM sleep), captures brief 20-40 ms taps even
 * while the CPU is busy in zero-cross or FlashDB, and exposes live hold duration. */
class RuntimeInputPin {

  public:
    static constexpr uint32_t DEBOUNCE_MS = 18; // Rejects EMI glitches < 18 ms, catches light taps

    struct Sample {
        bool     pressed;           // Currently held down (>= DEBOUNCE_MS)
        uint32_t holdMs;            // Continuous hold duration while pressed
        bool     released;          // True when a valid touch finished
        uint32_t releaseDurationMs; // Duration of the finished touch
    };

  private:
    uint8_t  _pin = Pins::NO_PIN;
    bool     _active = false;
    uint32_t _activeSince = 0;

    volatile bool     _isrDown       = false;
    volatile uint32_t _isrDownAt     = 0;
    volatile bool     _isrTapPending = false;
    volatile uint32_t _isrTapDurMs   = 0;

  public:
    void setup(uint8_t pin, uint16_t /*unused*/ = 0) {
        _pin = pin;
        _active = false;
        _activeSince = 0;
        _isrDown = false;
        _isrDownAt = 0;
        _isrTapPending = false;
        _isrTapDurMs = 0;
        if (_pin != Pins::NO_PIN) {
            pinMode(_pin, INPUT_PULLUP);
            _isrDown = (digitalRead(_pin) == LOW);
            if (_isrDown) _isrDownAt = millis();
        }
    }

    inline uint8_t pin() const { return _pin; }
    inline bool isPressed() const { return _pin != Pins::NO_PIN && (digitalRead(_pin) == LOW || _active); }

    /* Invoked from GPIO CHANGE interrupt handler — must stay minimal and ISR-safe */
    void onEdge() {
        if (_pin == Pins::NO_PIN) return;
        const bool down = (digitalRead(_pin) == LOW);
        const uint32_t now = millis();
        if (down) {
            if (!_isrDown) {
                _isrDown = true;
                _isrDownAt = now;
            }
        } else if (_isrDown) {
            _isrDown = false;
            const uint32_t dur = now - _isrDownAt;
            if (dur >= DEBOUNCE_MS) {
                _isrTapPending = true;
                _isrTapDurMs = dur;
            }
        }
    }

    Sample poll() {
        Sample out {false, 0, false, 0};
        if (_pin == Pins::NO_PIN) return out;

        const uint32_t now = millis();
        const bool liveDown = (digitalRead(_pin) == LOW);

        bool down = false;
        uint32_t downAt = 0;
        bool tapPending = false;
        uint32_t tapDur = 0;

        #if defined(LIBRETINY)
            taskENTER_CRITICAL();
        #else
            noInterrupts();
        #endif
        /* Reconcile live level in case an edge happened during setup or was missed */
        if (liveDown && !_isrDown) {
            _isrDown = true;
            _isrDownAt = now;
        } else if (!liveDown && _isrDown) {
            _isrDown = false;
            const uint32_t dur = now - _isrDownAt;
            if (dur >= DEBOUNCE_MS && !_isrTapPending) {
                _isrTapPending = true;
                _isrTapDurMs = dur;
            }
        }
        down = _isrDown;
        downAt = _isrDownAt;
        tapPending = _isrTapPending;
        tapDur = _isrTapDurMs;
        if (tapPending) {
            _isrTapPending = false;
            _isrTapDurMs = 0;
        }
        #if defined(LIBRETINY)
            taskEXIT_CRITICAL();
        #else
            interrupts();
        #endif

        if (_active) {
            if (!down) {
                _active = false;
                out.released = true;
                out.releaseDurationMs = tapPending ? tapDur : (now - _activeSince);
                return out;
            }
            if (tapPending) {
                /* Previous press released and a new press already started between loops */
                _activeSince = downAt;
                out.released = true;
                out.releaseDurationMs = tapDur;
                return out;
            }
            out.pressed = true;
            out.holdMs = now - _activeSince;
            return out;
        }

        if (tapPending) {
            out.released = true;
            out.releaseDurationMs = tapDur;
            return out;
        }

        if (down) {
            const uint32_t held = now - downAt;
            if (held >= DEBOUNCE_MS) {
                _active = true;
                _activeSince = downAt;
                out.pressed = true;
                out.holdMs = held;
            }
        }

        return out;
    }
};

#endif // BK7231N_DRIVER_INPUT_H
