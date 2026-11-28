#pragma once
#include "commands.h"
#include "protocol.h"
#include "ws.h"
#include <stddef.h>

#define WEB_PORT 8080
#define WEB_HTTP_SLOTS 4
#define WEB_REQUEST_SIZE 2048
#define WEB_REQUEST_TIMEOUT_MS 5000

typedef struct {
    int fd;
    uint64_t started;
    char request[WEB_REQUEST_SIZE];
    size_t used;
    char header[320];
    size_t header_size, sent;
    const char *body;
    size_t body_size;
    bool upgrade; // Becomes the WebSocket sender once the 101 response is sent.
} HttpSlot;

// Serves the page over HTTP and accepts one WebSocket sender at /ws that
// speaks the line protocol, one command per text frame.
typedef struct {
    int listener;
    HttpSlot slots[WEB_HTTP_SLOTS];
    int client;
    uint64_t last_activity;
    uint8_t input[2 + 4 + WS_MAX_PAYLOAD];
    size_t used;
    uint8_t output[2 + WS_MAX_PAYLOAD];
    size_t output_size, output_sent;
    char peer[48];
    Commands *commands;
    const char *page;
    size_t page_size;
    unsigned long reports;
} WebServer;

bool web_init(WebServer *w, uint16_t port, Commands *commands, const char *page, size_t page_size);
// The page is served whenever the server is open; `enabled` gates the sender.
void web_tick(WebServer *w, uint64_t now_ms, bool enabled);
// Disconnects the WebSocket sender and releases its input.
void web_drop(WebServer *w);
void web_close(WebServer *w);
