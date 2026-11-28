#pragma once
#include "mixer.h"
#include <stdbool.h>
#include <stddef.h>

// Where merged input goes; the flags follow the current USB mode.
typedef struct {
    bool keyboard, pad;
    const char *mode;
    bool (*write_keyboard)(const uint8_t report[8]); // false: not delivered
    void (*write_pad)(const PadInput *input);
    uint8_t (*read_leds)(void);
    // Optional. While the host has not bound the keyboard nothing can be held
    // there, so releases skip it instead of failing.
    bool (*keyboard_ready)(void);
    // Optional. Asks for a USB mode change by name; false rejects the name. The
    // switch disconnects every sender, the requester included, after its OK.
    bool (*set_mode)(const char *name);
} InputSink;

typedef enum { COMMAND_DROP, COMMAND_REPLY, COMMAND_INPUT } CommandResult;

// TYPE text is typed here, on the device, so key timing does not depend on the
// network: each sender has a queue of keyboard reports, each held for its time.
#define TYPE_QUEUE_LENGTH 1024
#define PACE_DEFAULT_MS 20

typedef struct {
    uint8_t report[8];
    uint16_t ms;
} KeyStep;

typedef struct {
    const InputSink *sink;
    Mixer mixer;
    uint64_t now; // Milliseconds, as last given to commands_tick.
    KeyStep queue[SENDER_COUNT][TYPE_QUEUE_LENGTH];
    unsigned head[SENDER_COUNT], queued[SENDER_COUNT];
    uint64_t due[SENDER_COUNT]; // When the sender's next queued step may apply.
    uint16_t hold_ms[SENDER_COUNT], gap_ms[SENDER_COUNT];
    bool failed[SENDER_COUNT]; // A queued step was not delivered; the next command drops the sender.
} Commands;

void commands_init(Commands *commands, const InputSink *sink);
// Runs one line from `sender`. COMMAND_DROP means invalid input or failed
// delivery, which ends that sender's session. `reply` gets the response
// without a newline.
CommandResult commands_run(Commands *commands, Sender sender, const char *line, char *reply, size_t size);
// Forgets everything `sender` holds, queued typing and pace included, and
// delivers the new merge.
bool commands_release(Commands *commands, Sender sender);
// Call continuously: applies every queued step that is due.
void commands_tick(Commands *commands, uint64_t now_ms);
