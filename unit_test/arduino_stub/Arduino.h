/**
 * @file Arduino.h
 *
 * @brief Minimal stand-in for the Arduino core, so that the arduino UNO hardware model can be
 *        built and tested on the host. Registers are plain variables, defined by the test.
 */

#ifndef ARDUINO_STUB_H
#define ARDUINO_STUB_H

#include <stdint.h>

extern volatile uint8_t SREG;
extern volatile uint8_t TIMSK1;
extern volatile uint8_t TCCR1A;
extern volatile uint8_t TCCR1B;
extern volatile uint8_t TIFR1;
extern volatile uint16_t TCNT1;
extern volatile uint16_t OCR1A;

// Bit positions, same as on the ATmega328P
#define SREG_I (7)
#define OCIE1A (1)
#define OCF1A  (1)
#define CS10   (0)
#define CS12   (2)

#define interrupts()   (SREG |= (1 << SREG_I))
#define noInterrupts() (SREG &= (uint8_t) ~(1 << SREG_I))

#define ISR(vector) void vector(void)

#endif // ARDUINO_STUB_H
