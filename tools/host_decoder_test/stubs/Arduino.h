#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <pgmspace.h>
#ifndef PROGMEM
#define PROGMEM
#endif
#define HIGH 1
#define LOW 0
#define OUTPUT 1

extern uint32_t g_ms;
static inline uint32_t millis() { return g_ms; }
static inline void delay(uint32_t) {}
static inline void digitalWrite(int, int) {}
static inline void pinMode(int, int) {}

#define constrain(amt, low, high) ((amt) < (low) ? (low) : ((amt) > (high) ? (high) : (amt)))
#define pgm_read_byte(a) (*(const uint8_t *)(a))
#define pgm_read_word(a) (*(const uint16_t *)(a))

typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) ((void)0)
#define portEXIT_CRITICAL(x) ((void)0)
typedef void *TaskHandle_t;
typedef void *adc_continuous_handle_t;
#define ESP_ARDUINO_VERSION_MAJOR 3

#ifdef __cplusplus
#include <algorithm>
using std::min;
using std::max;
#endif

// host-only stand-ins for the Arduino-ESP32 cycle counter (timing numbers on the host are meaningless)
#ifndef ARDUINO_ARCH_ESP32
#define ARDUINO_ARCH_ESP32 1
#endif
struct EspClass { uint32_t getCycleCount() { static uint32_t c = 0; c += 700; return c; } };
static EspClass ESP;
static inline uint32_t getCpuFrequencyMhz() { return 240; }
