#include "protocol.h"
#include <string.h>

static int unhex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Exactly `digits` hex digits; -1 on anything else.
static long hex_field(const char *text, int digits) {
    long value = 0;
    for (int i = 0; i < digits; i++) {
        int nibble = unhex(text[i]);
        if (nibble < 0) return -1;
        value = value << 4 | nibble;
    }
    return value;
}

// <buttons:6> <lx:3> <ly:3> <rx:3> <ry:3>, as in PAD and in song files.
bool protocol_pad_fields(const char *fields, PadInput *pad) {
    static const int digits[5] = {6, 3, 3, 3, 3};
    long values[5];
    const char *field = fields;
    for (int i = 0; i < 5; i++) {
        if (i && *field++ != ' ') return false;
        values[i] = hex_field(field, digits[i]);
        if (values[i] < 0) return false;
        field += digits[i];
    }
    if (*field) return false;
    if (values[0] & ~(long)PAD_BUTTON_MASK) return false;
    *pad = (PadInput){(uint32_t)values[0], (uint16_t)values[1], (uint16_t)values[2],
                      (uint16_t)values[3], (uint16_t)values[4]};
    return true;
}

// 1-4 decimal digits in min..PACE_MAX_MS, ending at `end`; -1 on anything else.
static int pace_field(const char *text, char end, int min, const char **next) {
    int value = 0, digits = 0;
    while (*text >= '0' && *text <= '9' && digits < 4) value = value * 10 + (*text++ - '0'), digits++;
    *next = text + 1;
    return digits && *text == end && value >= min && value <= PACE_MAX_MS ? value : -1;
}

// 1-3 decimal digits, 1..SONG_NUMBER_MAX, no sign or leading zero; 0 on anything else.
static unsigned song_number(const char *text) {
    unsigned value = 0, digits = 0;
    if (*text == '0') return 0;
    for (; *text >= '0' && *text <= '9' && digits < 4; text++, digits++) value = value * 10 + (unsigned)(*text - '0');
    return digits && !*text && value <= SONG_NUMBER_MAX ? value : 0;
}

Command protocol_parse(const char *line) {
    Command cmd = {0};
    size_t len = strlen(line);
    if (!strcmp(line, "PING")) {
        cmd.type = CMD_PING;
    } else if (!strcmp(line, "LEDS")) {
        cmd.type = CMD_LEDS;
    } else if (!strcmp(line, "MODE")) {
        cmd.type = CMD_MODE;
    } else if (len > 5 && len - 5 < sizeof(cmd.mode) && !memcmp(line, "MODE ", 5)) {
        for (size_t i = 5; i < len; i++)
            if (line[i] < 'a' || line[i] > 'z') return (Command){0};
        memcpy(cmd.mode, line + 5, len - 5);
        cmd.type = CMD_SET_MODE;
    } else if (!strcmp(line, "RELEASE")) {
        cmd.type = CMD_RELEASE;
    } else if (!strcmp(line, "QUEUE")) {
        cmd.type = CMD_QUEUE;
    } else if (!strcmp(line, "SONGS")) {
        cmd.type = CMD_SONGS;
    } else if (!strcmp(line, "STOP")) {
        cmd.type = CMD_STOP;
    } else if (!strcmp(line, "PLAYING")) {
        cmd.type = CMD_PLAYING;
    } else if (len > 5 && (!memcmp(line, "SONG ", 5) || !memcmp(line, "PLAY ", 5))) {
        cmd.song = song_number(line + 5);
        if (!cmd.song) return (Command){0};
        cmd.type = line[0] == 'S' ? CMD_SONG : CMD_PLAY;
    } else if (len > 5 && !memcmp(line, "TYPE ", 5) && (len - 5) % 2 == 0 && (len - 5) / 2 <= TYPE_TEXT_MAX) {
        cmd.text_size = (uint8_t)((len - 5) / 2);
        for (size_t i = 0; i < cmd.text_size; i++) {
            int hi = unhex(line[5 + 2*i]), lo = unhex(line[6 + 2*i]);
            if (hi < 0 || lo < 0) return (Command){0};
            cmd.text[i] = (uint8_t)((hi << 4) | lo);
        }
        cmd.type = CMD_TYPE;
    } else if (!memcmp(line, "PACE ", 5)) {
        const char *next;
        int hold = pace_field(line + 5, ' ', 1, &next);
        int gap = hold < 0 ? -1 : pace_field(next, '\0', 0, &next); // Gap 0: Pico-style rollover.
        if (gap < 0) return (Command){0};
        cmd.hold_ms = (uint16_t)hold;
        cmd.gap_ms = (uint16_t)gap;
        cmd.type = CMD_PACE;
    } else if (len == 26 && !memcmp(line, "PAD ", 4)) {
        if (!protocol_pad_fields(line + 4, &cmd.pad)) return (Command){0};
        cmd.type = CMD_PAD;
    } else if (len == 23 && !memcmp(line, "REPORT ", 7)) {
        for (int i = 0; i < 8; i++) {
            int hi = unhex(line[7 + 2*i]), lo = unhex(line[8 + 2*i]);
            if (hi < 0 || lo < 0) return (Command){0};
            cmd.report[i] = (uint8_t)((hi << 4) | lo);
        }
        if (cmd.report[1]) return (Command){0};
        for (int i = 2; i < 8; i++) {
            unsigned key = cmd.report[i];
            if (key && (key < 4 || key > 0x73)) return (Command){0};
            for (int j = 2; key && j < i; j++)
                if (cmd.report[j] == key) return (Command){0};
        }
        cmd.type = CMD_REPORT;
    }
    return cmd;
}
