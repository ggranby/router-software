#pragma once

#include <stdint.h>

constexpr uint8_t INPUT = 0;
constexpr uint8_t OUTPUT = 1;
constexpr uint8_t INPUT_PULLUP = 2;
constexpr uint8_t LOW = 0;
constexpr uint8_t HIGH = 1;
constexpr uint8_t MSBFIRST = 1;

inline void pinMode(uint8_t, uint8_t) {}
inline int digitalRead(uint8_t) { return HIGH; }
inline void digitalWrite(uint8_t, uint8_t) {}
inline int analogRead(uint8_t) { return 0; }
inline void analogWrite(uint8_t, uint8_t) {}
inline void delayMicroseconds(unsigned int) {}
inline void shiftOut(uint8_t, uint8_t, uint8_t, uint8_t) {}

// The real Arduino cores define these as function-like macros. Keep them here
// so a library member named bit(), bitRead() etc. fails in the unit tests
// instead of only in the arduino-cli job.
#define bit(b) (1UL << (b))
#define bitRead(value, b) (((value) >> (b)) & 0x01)
#define bitSet(value, b) ((value) |= (1UL << (b)))
#define bitClear(value, b) ((value) &= ~(1UL << (b)))
