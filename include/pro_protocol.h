#pragma once
#include "pad.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Wired Pro Controller (057E:2009) protocol, independent of the USB stack.
// Every report is a report id followed by a 63-byte payload.
#define PRO_REPORT_SIZE 64
#define PRO_QUEUE_LENGTH 8
#define PRO_INPUT_INTERVAL_MS 8

typedef enum { PRO_STAGE_WAITING, PRO_STAGE_HANDSHAKE, PRO_STAGE_STREAMING } ProStage;

typedef struct {
    uint8_t queue[PRO_QUEUE_LENGTH][PRO_REPORT_SIZE];
    unsigned head, tail, dropped;
    bool seen_host, streaming;
    uint8_t timer, player_lights;
    PadInput input;
} ProState;

extern const uint8_t pro_report_descriptor[203];

void pro_reset(ProState *pro);
// One host report: data[0] is its report id (0x80 init, 0x01 subcommand, 0x10 rumble).
void pro_host_report(ProState *pro, const uint8_t *data, size_t size);
// Pops the oldest queued reply (0x81 or 0x21); false when none is queued.
bool pro_next_reply(ProState *pro, uint8_t out[PRO_REPORT_SIZE]);
// Builds the next 0x30 input report from pro->input and advances the timer.
void pro_input_report(ProState *pro, uint8_t out[PRO_REPORT_SIZE]);
ProStage pro_stage(const ProState *pro);
// Byte of the emulated SPI flash; 0xFF outside the populated regions.
uint8_t pro_spi_byte(uint16_t address);
