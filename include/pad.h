#pragma once
#include <stdint.h>

// Button bits mirror the Pro Controller input report: bits 0-7 are the right
// byte, 8-15 the shared byte and 16-23 the left byte, in report order.
enum {
    PAD_Y = 1u << 0, PAD_X = 1u << 1, PAD_B = 1u << 2, PAD_A = 1u << 3,
    PAD_R = 1u << 6, PAD_ZR = 1u << 7,
    PAD_MINUS = 1u << 8, PAD_PLUS = 1u << 9, PAD_RSTICK = 1u << 10, PAD_LSTICK = 1u << 11,
    PAD_HOME = 1u << 12, PAD_CAPTURE = 1u << 13,
    PAD_DOWN = 1u << 16, PAD_UP = 1u << 17, PAD_RIGHT = 1u << 18, PAD_LEFT = 1u << 19,
    PAD_L = 1u << 22, PAD_ZL = 1u << 23,
};
// Pro Controller buttons only: no Joy-Con SR/SL and no charging-grip bit.
#define PAD_BUTTON_MASK 0xCF3FCFu

// 12-bit sticks; the emulated factory calibration spans centre +/- range and
// larger Y is up.
#define PAD_STICK_CENTER 0x800
#define PAD_STICK_RANGE 0x700
#define PAD_STICK_MAX 0xFFF

typedef struct {
    uint32_t buttons;
    uint16_t lx, ly, rx, ry;
} PadInput;

#define PAD_NEUTRAL ((PadInput){0, PAD_STICK_CENTER, PAD_STICK_CENTER, PAD_STICK_CENTER, PAD_STICK_CENTER})
