#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "pad.h"

#define NXHID_PORT 24872
#define NXHID_LINE_SIZE 96
#define NXHID_TIMEOUT_MS 3000

// TYPE carries hex text; a full line leaves room for this many characters.
#define TYPE_TEXT_MAX ((NXHID_LINE_SIZE - 1 - 5) / 2)
#define PACE_MAX_MS 1000

typedef enum { CMD_INVALID, CMD_PING, CMD_REPORT, CMD_RELEASE, CMD_LEDS, CMD_PAD, CMD_MODE, CMD_SET_MODE,
               CMD_TYPE, CMD_PACE, CMD_QUEUE } CommandType;
typedef struct {
    CommandType type;
    uint8_t report[8];
    PadInput pad;
    char mode[16]; // CMD_SET_MODE: lower-case name, not yet checked against the modes.
    uint8_t text[TYPE_TEXT_MAX]; // CMD_TYPE: raw bytes, not yet checked against the key map.
    uint8_t text_size;
    uint16_t hold_ms, gap_ms; // CMD_PACE: hold 1..PACE_MAX_MS, gap 0..PACE_MAX_MS.
} Command;

Command protocol_parse(const char *line);
