#pragma once
#include "pad.h"
#include <stdint.h>

// Each connected sender owns its own keyboard report and pad state; the USB
// output is their merge.
typedef enum { SENDER_TCP, SENDER_WEB, SENDER_COUNT } Sender;

typedef struct {
    uint8_t keyboard[SENDER_COUNT][8];
    PadInput pad[SENDER_COUNT];
} Mixer;

void mixer_reset(Mixer *mixer);
// Modifiers OR together; keys are the union in sender order, first six unique.
void mixer_keyboard(const Mixer *mixer, uint8_t out[8]);
// Buttons OR together; each stick axis sums the senders' offsets from centre, clamped.
PadInput mixer_pad(const Mixer *mixer);
