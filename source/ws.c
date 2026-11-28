#include "ws.h"
#include <string.h>

static uint32_t rotl(uint32_t value, int bits) { return value << bits | value >> (32 - bits); }

static void sha1_block(uint32_t h[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)block[4*i] << 24 | (uint32_t)block[4*i + 1] << 16 | (uint32_t)block[4*i + 2] << 8 | block[4*i + 3];
    for (int i = 16; i < 80; i++) w[i] = rotl(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = rotl(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rotl(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

void ws_sha1(const void *data, size_t size, uint8_t digest[20]) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    const uint8_t *bytes = data;
    size_t whole = size & ~(size_t)63;
    for (size_t i = 0; i < whole; i += 64) sha1_block(h, bytes + i);
    uint8_t tail[128] = {0};
    size_t rest = size - whole;
    memcpy(tail, bytes + whole, rest);
    tail[rest] = 0x80;
    size_t blocks = rest < 56 ? 1 : 2;
    uint64_t bits = (uint64_t)size * 8;
    for (int i = 0; i < 8; i++) tail[blocks * 64 - 1 - i] = (uint8_t)(bits >> (8 * i));
    for (size_t i = 0; i < blocks; i++) sha1_block(h, tail + 64 * i);
    for (int i = 0; i < 20; i++) digest[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}

void ws_base64(const uint8_t *data, size_t size, char *out) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < size; i += 3) {
        uint32_t chunk = (uint32_t)data[i] << 16;
        if (i + 1 < size) chunk |= (uint32_t)data[i + 1] << 8;
        if (i + 2 < size) chunk |= data[i + 2];
        out[o++] = alphabet[chunk >> 18 & 63];
        out[o++] = alphabet[chunk >> 12 & 63];
        out[o++] = i + 1 < size ? alphabet[chunk >> 6 & 63] : '=';
        out[o++] = i + 2 < size ? alphabet[chunk & 63] : '=';
    }
    out[o] = 0;
}

void ws_accept_key(const char *key, char out[29]) {
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    char joined[128];
    size_t length = strlen(key);
    if (length > sizeof(joined) - sizeof(guid)) length = sizeof(joined) - sizeof(guid);
    memcpy(joined, key, length);
    memcpy(joined + length, guid, sizeof(guid) - 1);
    uint8_t digest[20];
    ws_sha1(joined, length + sizeof(guid) - 1, digest);
    ws_base64(digest, sizeof(digest), out);
}

WsFrame ws_parse(uint8_t *buffer, size_t size) {
    WsFrame frame = {WS_INCOMPLETE, 0, NULL, 0};
    if (size < 2) return frame;
    bool fin = buffer[0] & 0x80, masked = buffer[1] & 0x80;
    uint8_t opcode = buffer[0] & 0x0F;
    size_t length = buffer[1] & 0x7F;
    if (!fin || (buffer[0] & 0x70) || !masked || length > WS_MAX_PAYLOAD) {
        frame.type = WS_INVALID;
        return frame;
    }
    if (size < 6 + length) return frame;
    const uint8_t *mask = buffer + 2;
    for (size_t i = 0; i < length; i++) buffer[6 + i] ^= mask[i % 4];
    frame.consumed = 6 + length;
    frame.payload = buffer + 6;
    frame.length = length;
    switch (opcode) {
    case 0x1: frame.type = WS_TEXT; break;
    case 0x8: frame.type = WS_CLOSE; break;
    case 0x9: frame.type = WS_PING; break;
    case 0xA: frame.type = WS_PONG; break;
    default: frame.type = WS_INVALID; break;
    }
    return frame;
}

size_t ws_frame(uint8_t opcode, const void *payload, size_t size, uint8_t *out) {
    if (size > WS_MAX_PAYLOAD) size = WS_MAX_PAYLOAD;
    out[0] = 0x80 | (opcode & 0x0F);
    out[1] = (uint8_t)size;
    memcpy(out + 2, payload, size);
    return size + 2;
}
