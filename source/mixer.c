#include "mixer.h"
#include <string.h>

void mixer_reset(Mixer *mixer) {
    memset(mixer->keyboard, 0, sizeof(mixer->keyboard));
    for (int s = 0; s < SENDER_COUNT; s++) mixer->pad[s] = PAD_NEUTRAL;
}

void mixer_keyboard(const Mixer *mixer, uint8_t out[8]) {
    memset(out, 0, 8);
    size_t used = 2;
    for (int s = 0; s < SENDER_COUNT; s++) {
        out[0] |= mixer->keyboard[s][0];
        for (int i = 2; i < 8; i++) {
            uint8_t key = mixer->keyboard[s][i];
            if (!key || used == 8 || memchr(out + 2, key, used - 2)) continue;
            out[used++] = key;
        }
    }
}

static uint16_t clamp_axis(int value) {
    return (uint16_t)(value < 0 ? 0 : value > PAD_STICK_MAX ? PAD_STICK_MAX : value);
}

PadInput mixer_pad(const Mixer *mixer) {
    uint32_t buttons = 0;
    int lx = PAD_STICK_CENTER, ly = PAD_STICK_CENTER, rx = PAD_STICK_CENTER, ry = PAD_STICK_CENTER;
    for (int s = 0; s < SENDER_COUNT; s++) {
        const PadInput *pad = &mixer->pad[s];
        buttons |= pad->buttons;
        lx += pad->lx - PAD_STICK_CENTER;
        ly += pad->ly - PAD_STICK_CENTER;
        rx += pad->rx - PAD_STICK_CENTER;
        ry += pad->ry - PAD_STICK_CENTER;
    }
    return (PadInput){buttons, clamp_axis(lx), clamp_axis(ly), clamp_axis(rx), clamp_axis(ry)};
}
