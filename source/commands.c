#include "commands.h"
#include "protocol.h"
#include <stdio.h>
#include <string.h>

void commands_init(Commands *commands, const InputSink *sink) {
    memset(commands, 0, sizeof(*commands));
    commands->sink = sink;
    mixer_reset(&commands->mixer);
    for (int s = 0; s < SENDER_COUNT; s++) commands->hold_ms[s] = commands->gap_ms[s] = PACE_DEFAULT_MS;
}

static bool deliver_keyboard(Commands *commands) {
    uint8_t merged[8];
    mixer_keyboard(&commands->mixer, merged);
    return commands->sink->write_keyboard(merged);
}

static void deliver_pad(Commands *commands) {
    PadInput merged = mixer_pad(&commands->mixer);
    commands->sink->write_pad(&merged);
}

static bool keyboard_usable(const InputSink *sink) {
    return sink->keyboard && (!sink->keyboard_ready || sink->keyboard_ready());
}

bool commands_release(Commands *commands, Sender sender) {
    memset(commands->mixer.keyboard[sender], 0, 8);
    commands->mixer.pad[sender] = PAD_NEUTRAL;
    commands->queued[sender] = commands->head[sender] = 0;
    commands->due[sender] = 0;
    commands->failed[sender] = false;
    commands->hold_ms[sender] = commands->gap_ms[sender] = PACE_DEFAULT_MS;
    const InputSink *sink = commands->sink;
    if (sink->pad) deliver_pad(commands);
    if (!keyboard_usable(sink)) return true;
    return deliver_keyboard(commands);
}

bool commands_set_pad(Commands *commands, Sender sender, const PadInput *input) {
    if (!commands->sink->pad) return false;
    commands->mixer.pad[sender] = *input;
    deliver_pad(commands);
    return true;
}

static void enqueue(Commands *commands, Sender sender, const uint8_t report[8], uint16_t ms) {
    KeyStep *step = &commands->queue[sender][(commands->head[sender] + commands->queued[sender]) % TYPE_QUEUE_LENGTH];
    memcpy(step->report, report, 8);
    step->ms = ms;
    commands->queued[sender]++;
}

// Typing is still running for `sender`, so a new keyboard report must wait its turn.
static bool typing(const Commands *commands, Sender sender) {
    return commands->queued[sender] || commands->now < commands->due[sender];
}

void commands_tick(Commands *commands, uint64_t now) {
    commands->now = now;
    for (int s = 0; s < SENDER_COUNT; s++) {
        if (!commands->queued[s] || now < commands->due[s]) continue;
        const KeyStep *step = &commands->queue[s][commands->head[s]];
        commands->head[s] = (commands->head[s] + 1) % TYPE_QUEUE_LENGTH;
        commands->queued[s]--;
        memcpy(commands->mixer.keyboard[s], step->report, 8);
        commands->due[s] = now + step->ms;
        if (!deliver_keyboard(commands)) {
            // Stop typing; the sender learns of it on its next command.
            memset(commands->mixer.keyboard[s], 0, 8);
            commands->queued[s] = 0;
            commands->failed[s] = true;
        }
    }
}

// US layout: modifiers and usage for one byte of TYPE text; false if unsupported.
static bool key_for(uint8_t c, uint8_t *modifiers, uint8_t *usage, bool *letter) {
    static const char unshifted[] = "-=[]\\;'`,./", shifted[] = "_+{}|:\"~<>?";
    static const uint8_t punctuation[] = {0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38};
    static const char shifted_digits[] = ")!@#$%^&*(";
    const char *found;
    *modifiers = 0;
    *letter = false;
    if (c >= 'a' && c <= 'z') { *usage = (uint8_t)(0x04 + c - 'a'); *letter = true; }
    else if (c >= 'A' && c <= 'Z') { *usage = (uint8_t)(0x04 + c - 'A'); *modifiers = 0x02; *letter = true; }
    else if (c == '0') *usage = 0x27;
    else if (c >= '1' && c <= '9') *usage = (uint8_t)(0x1E + c - '1');
    else if (c == ' ') *usage = 0x2C;
    else if (c == '\n' || c == '\r') *usage = 0x28;
    else if (c == '\t') *usage = 0x2B;
    else if (c == '\b') *usage = 0x2A;
    else if (c && (found = strchr(unshifted, c))) *usage = punctuation[found - unshifted];
    else if (c && (found = strchr(shifted, c))) { *usage = punctuation[found - shifted]; *modifiers = 0x02; }
    else if (c && (found = strchr(shifted_digits, c))) {
        *usage = found == shifted_digits ? 0x27 : (uint8_t)(0x1E + (found - shifted_digits) - 1);
        *modifiers = 0x02;
    }
    else return false;
    return true;
}

static CommandResult type_text(Commands *commands, Sender sender, const Command *c, char *reply, size_t size) {
    const InputSink *sink = commands->sink;
    if (!keyboard_usable(sink)) return COMMAND_DROP;
    uint8_t modifiers[TYPE_TEXT_MAX], usages[TYPE_TEXT_MAX];
    bool letters[TYPE_TEXT_MAX];
    for (int i = 0; i < c->text_size; i++)
        if (!key_for(c->text[i], &modifiers[i], &usages[i], &letters[i])) return COMMAND_DROP;
    // Gap 0 is Pico-style rollover, as CivSwitch's PicoSwitch types: each key
    // replaces the last directly, released only before the same key again and
    // after the text. At worst that is a release per character plus one.
    uint16_t hold = commands->hold_ms[sender], gap = commands->gap_ms[sender];
    bool rollover = !gap;
    if (TYPE_QUEUE_LENGTH - commands->queued[sender] < 2u * c->text_size + rollover) {
        snprintf(reply, size, "FULL"); // Nothing queued; retry once QUEUE has gone down.
        return COMMAND_REPLY;
    }
    static const uint8_t release[8] = {0};
    bool caps = sink->read_leds() & 0x02; // Caps Lock reverses Shift for letters only.
    for (int i = 0; i < c->text_size; i++) {
        const uint8_t down[8] = {(uint8_t)(modifiers[i] ^ (letters[i] && caps ? 0x02 : 0)), 0, usages[i]};
        if (rollover && i && usages[i] == usages[i - 1]) enqueue(commands, sender, release, hold);
        enqueue(commands, sender, down, hold);
        if (!rollover) enqueue(commands, sender, release, gap);
    }
    if (rollover) enqueue(commands, sender, release, hold);
    snprintf(reply, size, "OK");
    return COMMAND_INPUT;
}

CommandResult commands_run(Commands *commands, Sender sender, const char *line, char *reply, size_t size) {
    const InputSink *sink = commands->sink;
    if (commands->failed[sender]) return COMMAND_DROP;
    Command c = protocol_parse(line);
    switch (c.type) {
    case CMD_PING:
        snprintf(reply, size, "OK");
        return COMMAND_REPLY;
    case CMD_LEDS:
        snprintf(reply, size, "LEDS %02x", sink->read_leds() & 0x1f);
        return COMMAND_REPLY;
    case CMD_MODE:
        snprintf(reply, size, "MODE %s", sink->mode);
        return COMMAND_REPLY;
    case CMD_SET_MODE:
        if (!sink->set_mode || !sink->set_mode(c.mode)) return COMMAND_DROP;
        snprintf(reply, size, "OK");
        return COMMAND_REPLY;
    case CMD_QUEUE:
        snprintf(reply, size, "QUEUE %u", commands->queued[sender]);
        return COMMAND_REPLY;
    case CMD_SONGS:
        snprintf(reply, size, "SONGS %u", sink->song_count ? sink->song_count() : 0u);
        return COMMAND_REPLY;
    case CMD_SONG:
        if (!sink->song_count || !sink->song_name || c.song > sink->song_count()) snprintf(reply, size, "NONE");
        else snprintf(reply, size, "SONG %u %s", c.song, sink->song_name(c.song - 1));
        return COMMAND_REPLY;
    case CMD_PLAY:
        if (!sink->song_count || !sink->song_play || c.song > sink->song_count()) snprintf(reply, size, "NONE");
        else snprintf(reply, size, sink->song_play(c.song - 1) ? "OK" : "FAIL");
        return COMMAND_REPLY;
    case CMD_STOP:
        if (sink->song_stop) sink->song_stop();
        snprintf(reply, size, "OK");
        return COMMAND_REPLY;
    case CMD_PLAYING: {
        unsigned index = 0;
        uint32_t elapsed = 0, total = 0;
        if (!sink->song_status || !sink->song_status(&index, &elapsed, &total)) index = elapsed = total = 0;
        else index++;
        snprintf(reply, size, "PLAYING %u %lu %lu", index, (unsigned long)elapsed, (unsigned long)total);
        return COMMAND_REPLY;
    }
    case CMD_PACE:
        commands->hold_ms[sender] = c.hold_ms;
        commands->gap_ms[sender] = c.gap_ms;
        snprintf(reply, size, "OK");
        return COMMAND_REPLY;
    case CMD_TYPE:
        return type_text(commands, sender, &c, reply, size);
    case CMD_RELEASE:
        if (!commands_release(commands, sender)) return COMMAND_DROP;
        break;
    case CMD_REPORT:
        if (!sink->keyboard) return COMMAND_DROP;
        if (typing(commands, sender)) {
            // After queued text, in order, held at least as long as a typed key.
            if (commands->queued[sender] == TYPE_QUEUE_LENGTH) {
                snprintf(reply, size, "FULL");
                return COMMAND_REPLY;
            }
            enqueue(commands, sender, c.report, commands->hold_ms[sender]);
            break;
        }
        memcpy(commands->mixer.keyboard[sender], c.report, 8);
        if (!deliver_keyboard(commands)) return COMMAND_DROP;
        break;
    case CMD_PAD:
        if (!sink->pad) return COMMAND_DROP;
        commands->mixer.pad[sender] = c.pad;
        deliver_pad(commands);
        break;
    default:
        return COMMAND_DROP;
    }
    snprintf(reply, size, "OK");
    return COMMAND_INPUT;
}
