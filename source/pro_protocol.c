// Handshake and subcommand replies ported from ns2-console's esp32_pro sketch
// (MIT, https://github.com/dougchansan/ns2-console), which follows espp,
// dekuNukem's notes and NXBT. The SPI flash image is rebuilt address-accurate
// with NXBT's sensor/stick parameters and a symmetric stick calibration.
#include "pro_protocol.h"
#include <string.h>

enum {
    HOST_INIT = 0x80, HOST_SUBCOMMAND = 0x01, HOST_RUMBLE = 0x10,
    DEVICE_INIT = 0x81, DEVICE_REPLY = 0x21, DEVICE_INPUT = 0x30,
    PRO_ID = 0x03, PAYLOAD = PRO_REPORT_SIZE - 1,
};

// The report descriptor a real 057E:2009 returns.
const uint8_t pro_report_descriptor[203] = {
    0x05,0x01,0x15,0x00,0x09,0x04,0xA1,0x01,0x85,0x30,0x05,0x01,0x05,0x09,0x19,0x01,
    0x29,0x0A,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x0A,0x55,0x00,0x65,0x00,0x81,0x02,
    0x05,0x09,0x19,0x0B,0x29,0x0E,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x04,0x81,0x02,
    0x75,0x01,0x95,0x02,0x81,0x03,0x0B,0x01,0x00,0x01,0x00,0xA1,0x00,0x0B,0x30,0x00,
    0x01,0x00,0x0B,0x31,0x00,0x01,0x00,0x0B,0x32,0x00,0x01,0x00,0x0B,0x35,0x00,0x01,
    0x00,0x15,0x00,0x27,0xFF,0xFF,0x00,0x00,0x75,0x10,0x95,0x04,0x81,0x02,0xC0,0x0B,
    0x39,0x00,0x01,0x00,0x15,0x00,0x25,0x07,0x35,0x00,0x46,0x3B,0x01,0x65,0x14,0x75,
    0x04,0x95,0x01,0x81,0x02,0x05,0x09,0x19,0x0F,0x29,0x12,0x15,0x00,0x25,0x01,0x75,
    0x01,0x95,0x04,0x81,0x02,0x75,0x08,0x95,0x34,0x81,0x03,0x06,0x00,0xFF,0x85,0x21,
    0x09,0x01,0x75,0x08,0x95,0x3F,0x81,0x03,0x85,0x81,0x09,0x02,0x75,0x08,0x95,0x3F,
    0x81,0x03,0x85,0x01,0x09,0x03,0x75,0x08,0x95,0x3F,0x91,0x83,0x85,0x10,0x09,0x04,
    0x75,0x08,0x95,0x3F,0x91,0x83,0x85,0x80,0x09,0x05,0x75,0x08,0x95,0x3F,0x91,0x83,
    0x85,0x82,0x09,0x06,0x75,0x08,0x95,0x3F,0x91,0x83,0xC0,
};

static const uint8_t mac[6] = {0x98, 0xB6, 0xE9, 0xEC, 0x5E, 0xFD};

// SPI flash. 12-bit stick pairs pack as x[7:0], y[3:0]x[11:8], y[11:4].
static const uint8_t six_axis_factory[24] = {
    0xD3,0xFF,0xD5,0xFF,0x55,0x01, 0x00,0x40,0x00,0x40,0x00,0x40,
    0x19,0x00,0xDD,0xFF,0xDC,0xFF, 0x3B,0x34,0x3B,0x34,0x3B,0x34,
};
// Left: max above centre, centre, min below centre. Right: centre, min, max.
static const uint8_t left_stick_factory[9] = {0x00,0x07,0x70, 0x00,0x08,0x80, 0x00,0x07,0x70};
static const uint8_t right_stick_factory[9] = {0x00,0x08,0x80, 0x00,0x07,0x70, 0x00,0x07,0x70};
static const uint8_t colours[6] = {0x82,0x82,0x82, 0x0F,0x0F,0x0F};
static const uint8_t six_axis_offsets[6] = {0x50,0xFD,0x00,0x00,0xC6,0x0F};
static const uint8_t stick_parameters[18] = {
    0x0F,0x30,0x61, 0x96,0x30,0xF3, 0xD4,0x14,0x54,
    0x41,0x15,0x54, 0xC7,0x79,0x9C, 0x33,0x36,0x63,
};
static const struct { uint16_t address; uint8_t size; const uint8_t *bytes; } spi_regions[] = {
    {0x6020, sizeof(six_axis_factory), six_axis_factory},
    {0x603D, sizeof(left_stick_factory), left_stick_factory},
    {0x6046, sizeof(right_stick_factory), right_stick_factory},
    {0x6050, sizeof(colours), colours},
    {0x6080, sizeof(six_axis_offsets), six_axis_offsets},
    {0x6086, sizeof(stick_parameters), stick_parameters},
    {0x6098, sizeof(stick_parameters), stick_parameters},
};

uint8_t pro_spi_byte(uint16_t address) {
    for (size_t i = 0; i < sizeof(spi_regions) / sizeof(spi_regions[0]); i++) {
        unsigned offset = (unsigned)address - spi_regions[i].address;
        if (address >= spi_regions[i].address && offset < spi_regions[i].size)
            return spi_regions[i].bytes[offset];
    }
    return 0xFF; // Includes the serial (none) and user calibration (absent).
}

void pro_reset(ProState *pro) {
    *pro = (ProState){0};
    pro->input = PAD_NEUTRAL;
}

ProStage pro_stage(const ProState *pro) {
    if (pro->streaming) return PRO_STAGE_STREAMING;
    return pro->seen_host ? PRO_STAGE_HANDSHAKE : PRO_STAGE_WAITING;
}

static void queue(ProState *pro, uint8_t id, const uint8_t payload[PAYLOAD]) {
    unsigned next = (pro->head + 1) % PRO_QUEUE_LENGTH;
    if (next == pro->tail) { pro->dropped++; return; }
    pro->queue[pro->head][0] = id;
    memcpy(pro->queue[pro->head] + 1, payload, PAYLOAD);
    pro->head = next;
}

bool pro_next_reply(ProState *pro, uint8_t out[PRO_REPORT_SIZE]) {
    if (pro->tail == pro->head) return false;
    memcpy(out, pro->queue[pro->tail], PRO_REPORT_SIZE);
    pro->tail = (pro->tail + 1) % PRO_QUEUE_LENGTH;
    return true;
}

static void pack_stick(uint8_t *out, uint16_t x, uint16_t y) {
    out[0] = x & 0xFF;
    out[1] = (uint8_t)(((x >> 8) & 0x0F) | ((y & 0x0F) << 4));
    out[2] = (uint8_t)(y >> 4);
}

// Payload bytes 0-11: timer, battery/connection, right/shared/left buttons,
// left stick, right stick, vibrator.
static void input_state(const ProState *pro, uint8_t payload[PAYLOAD]) {
    memset(payload, 0, PAYLOAD);
    payload[0] = pro->timer;
    payload[1] = 0x8E; // Battery full, USB powered.
    uint32_t buttons = pro->input.buttons & PAD_BUTTON_MASK;
    payload[2] = buttons & 0xFF;
    payload[3] = (buttons >> 8) & 0xFF;
    payload[4] = (buttons >> 16) & 0xFF;
    pack_stick(payload + 5, pro->input.lx & PAD_STICK_MAX, pro->input.ly & PAD_STICK_MAX);
    pack_stick(payload + 8, pro->input.rx & PAD_STICK_MAX, pro->input.ry & PAD_STICK_MAX);
}

void pro_input_report(ProState *pro, uint8_t out[PRO_REPORT_SIZE]) {
    out[0] = DEVICE_INPUT;
    input_state(pro, out + 1);
    pro->timer++;
}

static void device_info(ProState *pro) {
    uint8_t reply[PAYLOAD] = {0x01, 0x00, PRO_ID};
    for (int i = 0; i < 6; i++) reply[3 + i] = mac[5 - i]; // Reversed.
    queue(pro, DEVICE_INIT, reply);
}

static void init_command(ProState *pro, const uint8_t *data, size_t size) {
    uint8_t reply[PAYLOAD] = {0};
    switch (size > 1 ? data[1] : 0) {
    case 0x01: device_info(pro); break;
    case 0x02: // Handshake: echo.
        memcpy(reply, data + 1, size - 1 > PAYLOAD ? PAYLOAD : size - 1);
        queue(pro, DEVICE_INIT, reply);
        break;
    case 0x03: reply[0] = 0x03; queue(pro, DEVICE_INIT, reply); break;
    case 0x04: // USB HID only, no timeout: start streaming.
        pro->streaming = true;
        reply[0] = 0x04;
        queue(pro, DEVICE_INIT, reply);
        break;
    default: break;
    }
}

static void spi_read(uint8_t reply[PAYLOAD], const uint8_t *args, size_t size) {
    if (size < 5) { reply[12] = 0x83; reply[13] = 0x00; return; }
    uint16_t address = (uint16_t)(args[0] | (args[1] << 8));
    size_t count = args[4];
    if (count > PAYLOAD - 19) count = PAYLOAD - 19;
    reply[12] = 0x90; reply[13] = 0x10;
    memcpy(reply + 14, args, 4);
    reply[18] = (uint8_t)count;
    for (size_t i = 0; i < count; i++) reply[19 + i] = pro_spi_byte((uint16_t)(address + i));
}

// data: [0]=0x01 [1]=counter [2..9]=rumble [10]=subcommand [11..]=arguments.
static void subcommand(ProState *pro, const uint8_t *data, size_t size) {
    if (size < 11) return;
    uint8_t id = data[10];
    const uint8_t *args = data + 11;
    size_t args_size = size - 11;
    uint8_t reply[PAYLOAD];
    input_state(pro, reply);
    reply[12] = 0x80; // ACK without data.
    reply[13] = id;
    switch (id) {
    case 0x01: { // Bluetooth pairing, sent over USB on first attach.
        uint8_t step = args_size ? args[0] : 0;
        reply[12] = 0x81;
        reply[14] = step;
        if (step == 0x01) {
            for (int i = 0; i < 6; i++) reply[15 + i] = mac[5 - i];
            memcpy(reply + 21, "Pro Controller", 14);
            reply[41] = 0x68; reply[42] = 0x00; reply[43] = 0x20;
        } else if (step == 0x02) {
            for (int i = 0; i < 16; i++) reply[15 + i] = (uint8_t)(0x11 * (i + 1)) ^ 0xAA;
        }
        break;
    }
    case 0x02: { // Device info; the console may skip 0x80 0x04 and start here.
        static const uint8_t info[] = {0x03, 0x48, PRO_ID, 0x02,
                                       0x98, 0xB6, 0xE9, 0xEC, 0x5E, 0xFD,
                                       0x03, 0x02, 0x00, 0x00};
        pro->streaming = true;
        reply[12] = 0x82;
        memcpy(reply + 14, info, sizeof(info));
        break;
    }
    case 0x10: spi_read(reply, args, args_size); break;
    case 0x21: { // NFC/IR MCU config.
        static const uint8_t params[] = {0x01, 0x00, 0xFF, 0x00, 0x08, 0x00, 0x1B, 0x01};
        reply[12] = 0xA0;
        memcpy(reply + 14, params, sizeof(params));
        reply[47] = 0xC8;
        break;
    }
    case 0x30: // Player lights.
        pro->player_lights = args_size ? args[0] : 0;
        break;
    case 0x48: reply[12] = 0x82; break; // Vibration.
    case 0x03: case 0x08: case 0x22: case 0x40: break; // Report mode, shipment, MCU state, IMU.
    default: reply[14] = 0x03; break; // Unsupported.
    }
    queue(pro, DEVICE_REPLY, reply);
}

void pro_host_report(ProState *pro, const uint8_t *data, size_t size) {
    if (!size) return;
    if (data[0] == HOST_INIT || data[0] == HOST_SUBCOMMAND) pro->seen_host = true;
    if (data[0] == HOST_INIT) init_command(pro, data, size);
    else if (data[0] == HOST_SUBCOMMAND) subcommand(pro, data, size);
    // HOST_RUMBLE (0x10) carries no reply.
}
