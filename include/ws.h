#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Minimal RFC 6455 server side: small text frames from one client.
#define WS_MAX_PAYLOAD 125

void ws_sha1(const void *data, size_t size, uint8_t digest[20]);
// Writes the NUL-terminated encoding; `out` needs 4 * ((size + 2) / 3) + 1 bytes.
void ws_base64(const uint8_t *data, size_t size, char *out);
// Sec-WebSocket-Accept for a Sec-WebSocket-Key.
void ws_accept_key(const char *key, char out[29]);

typedef enum { WS_INCOMPLETE, WS_TEXT, WS_CLOSE, WS_PING, WS_PONG, WS_INVALID } WsFrameType;
typedef struct {
    WsFrameType type;
    size_t consumed;           // Bytes of `buffer` this frame used.
    uint8_t *payload;          // Unmasked in place.
    size_t length;
} WsFrame;

// One client frame. Clients must mask; fragmented, binary, extended-length and
// reserved-bit frames are WS_INVALID.
WsFrame ws_parse(uint8_t *buffer, size_t size);
// Unmasked server frame; returns its size (payload at most WS_MAX_PAYLOAD).
size_t ws_frame(uint8_t opcode, const void *payload, size_t size, uint8_t *out);
