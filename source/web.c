#include "web.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif

static bool nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static bool would_block(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }

static void close_slot(HttpSlot *slot) {
    if (slot->fd >= 0) close(slot->fd);
    *slot = (HttpSlot){.fd = -1};
}

void web_drop(WebServer *w) {
    bool release = w->client >= 0;
    if (w->client >= 0) close(w->client);
    w->client = -1;
    w->used = w->output_size = w->output_sent = 0;
    w->peer[0] = 0;
    if (release) commands_release(w->commands, SENDER_WEB);
}

void web_close(WebServer *w) {
    web_drop(w);
    for (int i = 0; i < WEB_HTTP_SLOTS; i++) close_slot(&w->slots[i]);
    if (w->listener >= 0) close(w->listener);
    w->listener = -1;
}

bool web_init(WebServer *w, uint16_t port, Commands *commands, const char *page, size_t page_size) {
    *w = (WebServer){.listener = -1, .client = -1, .commands = commands, .page = page, .page_size = page_size};
    for (int i = 0; i < WEB_HTTP_SLOTS; i++) w->slots[i].fd = -1;
    w->listener = socket(AF_INET, SOCK_STREAM, 0);
    if (w->listener < 0) return false;
    int yes = 1;
    setsockopt(w->listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = INADDR_ANY};
    if (!nonblock(w->listener) || bind(w->listener, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
            listen(w->listener, WEB_HTTP_SLOTS) < 0) {
        int saved = errno;
        web_close(w);
        errno = saved;
        return false;
    }
    return true;
}

typedef enum { HEADER_MISSING, HEADER_FOUND, HEADER_TOO_LONG } HeaderResult;

// Value of header `name` (lower case, with colon) copied into `out`.
static HeaderResult header_value(const char *request, const char *name, char *out, size_t size) {
    size_t name_length = strlen(name);
    for (const char *line = strstr(request, "\r\n"); line; line = strstr(line + 2, "\r\n")) {
        if (strncasecmp(line + 2, name, name_length)) continue;
        const char *value = line + 2 + name_length;
        while (*value == ' ' || *value == '\t') value++;
        size_t length = strcspn(value, "\r");
        while (length && (value[length - 1] == ' ' || value[length - 1] == '\t')) length--;
        if (length >= size) return HEADER_TOO_LONG;
        memcpy(out, value, length);
        out[length] = 0;
        return HEADER_FOUND;
    }
    return HEADER_MISSING;
}

static bool contains_token(const char *value, const char *token) {
    size_t length = strlen(token);
    for (const char *p = value; *p; p++)
        if (!strncasecmp(p, token, length)) return true;
    return false;
}

// Only an IPv4 literal (optionally with a port) is accepted as Host for the
// sender, so a DNS-rebinding page cannot pose as this server.
static bool host_is_address(const char *host) {
    char address[16];
    size_t length = strcspn(host, ":");
    if (!length || length >= sizeof(address)) return false;
    memcpy(address, host, length);
    address[length] = 0;
    struct in_addr parsed;
    if (inet_pton(AF_INET, address, &parsed) != 1) return false;
    if (!host[length]) return true;
    const char *port = host + length + 1;
    if (!*port || strlen(port) > 5) return false;
    for (const char *p = port; *p; p++) if (!isdigit((unsigned char)*p)) return false;
    return true;
}

static void respond(HttpSlot *slot, const char *status, const char *type, const char *body, size_t body_size) {
    slot->header_size = (size_t)snprintf(slot->header, sizeof(slot->header),
        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
        "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n",
        status, type, body_size);
    slot->body = body;
    slot->body_size = body_size;
    slot->sent = 0;
}

static void respond_text(HttpSlot *slot, const char *status, const char *text) {
    respond(slot, status, "text/plain; charset=utf-8", text, strlen(text));
}

static void route(WebServer *w, HttpSlot *slot, bool enabled) {
    char method[8], path[64];
    if (sscanf(slot->request, "%7s %63s HTTP/1.", method, path) != 2) {
        respond_text(slot, "400 Bad Request", "Bad request\n");
        return;
    }
    if (strcmp(method, "GET")) {
        respond_text(slot, "405 Method Not Allowed", "Only GET is supported\n");
        return;
    }
    if (!strcmp(path, "/") || !strcmp(path, "/index.html")) {
        if (w->page) respond(slot, "200 OK", "text/html; charset=utf-8", w->page, w->page_size);
        else respond_text(slot, "500 Internal Server Error", "The web UI is missing from romfs.\n");
        return;
    }
    if (strcmp(path, "/ws")) {
        respond_text(slot, "404 Not Found", "Not found\n");
        return;
    }
    char upgrade[32], key[64], host[64], origin[96], expected[80];
    if (header_value(slot->request, "upgrade:", upgrade, sizeof(upgrade)) != HEADER_FOUND ||
            !contains_token(upgrade, "websocket") ||
            header_value(slot->request, "sec-websocket-key:", key, sizeof(key)) != HEADER_FOUND ||
            header_value(slot->request, "host:", host, sizeof(host)) != HEADER_FOUND) {
        respond_text(slot, "400 Bad Request", "WebSocket upgrade required\n");
        return;
    }
    // Browsers always send Origin; only non-browser clients, which another site
    // cannot drive, may omit it. An oversized Origin is never this page.
    snprintf(expected, sizeof(expected), "http://%s", host);
    HeaderResult origin_header = header_value(slot->request, "origin:", origin, sizeof(origin));
    if (!host_is_address(host) || origin_header == HEADER_TOO_LONG ||
            (origin_header == HEADER_FOUND && strcasecmp(origin, expected))) {
        respond_text(slot, "403 Forbidden", "Open the page from the Switch IP address\n");
        return;
    }
    bool upgrading = false; // Another request may be mid-upgrade in this same tick.
    for (int i = 0; i < WEB_HTTP_SLOTS; i++) upgrading |= &w->slots[i] != slot && w->slots[i].upgrade;
    if (!enabled || w->client >= 0 || upgrading) {
        respond_text(slot, "409 Conflict", "Another browser is connected or USB is not ready\n");
        return;
    }
    char accept[29];
    ws_accept_key(key, accept);
    slot->header_size = (size_t)snprintf(slot->header, sizeof(slot->header),
        "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Accept: %s\r\n\r\n", accept);
    slot->body = NULL;
    slot->body_size = slot->sent = 0;
    slot->upgrade = true;
}

static void promote(WebServer *w, HttpSlot *slot, uint64_t now) {
    struct sockaddr_in addr;
    socklen_t size = sizeof(addr);
    w->client = slot->fd;
    w->last_activity = now;
    w->used = w->output_size = w->output_sent = 0;
    if (getpeername(slot->fd, (struct sockaddr *)&addr, &size) == 0)
        inet_ntop(AF_INET, &addr.sin_addr, w->peer, sizeof(w->peer));
    slot->fd = -1;
    close_slot(slot);
}

static void tick_slot(WebServer *w, HttpSlot *slot, uint64_t now, bool enabled) {
    if (slot->fd < 0) return;
    if (now - slot->started >= WEB_REQUEST_TIMEOUT_MS) { close_slot(slot); return; }
    if (slot->header_size) { // Sending a response.
        size_t total = slot->header_size + slot->body_size;
        while (slot->sent < total) {
            const char *data = slot->sent < slot->header_size ? slot->header + slot->sent
                                                              : slot->body + (slot->sent - slot->header_size);
            size_t length = slot->sent < slot->header_size ? slot->header_size - slot->sent : total - slot->sent;
            ssize_t n = send(slot->fd, data, length, SEND_FLAGS);
            if (n < 0 && would_block()) return;
            if (n <= 0) { close_slot(slot); return; }
            slot->sent += (size_t)n;
        }
        if (slot->upgrade && enabled && w->client < 0) promote(w, slot, now);
        else close_slot(slot);
        return;
    }
    ssize_t n = recv(slot->fd, slot->request + slot->used, sizeof(slot->request) - 1 - slot->used, 0);
    if (n < 0 && would_block()) return;
    if (n <= 0) { close_slot(slot); return; }
    slot->used += (size_t)n;
    slot->request[slot->used] = 0;
    if (strstr(slot->request, "\r\n\r\n")) route(w, slot, enabled);
    else if (slot->used == sizeof(slot->request) - 1)
        respond_text(slot, "431 Request Header Fields Too Large", "Request too large\n");
}

static void queue_frame(WebServer *w, uint8_t opcode, const void *payload, size_t size) {
    w->output_size = ws_frame(opcode, payload, size, w->output);
    w->output_sent = 0;
}

static void frame(WebServer *w, WsFrame f, uint64_t now) {
    if (f.type == WS_PING) {
        queue_frame(w, 0xA, f.payload, f.length);
    } else if (f.type == WS_TEXT && f.length < NXHID_LINE_SIZE) {
        char line[NXHID_LINE_SIZE], reply[64];
        memcpy(line, f.payload, f.length);
        line[f.length] = 0;
        if (strlen(line) != f.length) { web_drop(w); return; }
        CommandResult result = commands_run(w->commands, SENDER_WEB, line, reply, sizeof(reply));
        if (result == COMMAND_DROP) { web_drop(w); return; }
        if (result == COMMAND_INPUT) w->reports++;
        queue_frame(w, 0x1, reply, strlen(reply));
    } else if (f.type != WS_PONG) { // Close, oversized or invalid.
        web_drop(w);
        return;
    }
    w->last_activity = now;
}

static void tick_client(WebServer *w, uint64_t now, bool enabled) {
    if (w->client < 0) return;
    if (!enabled || now - w->last_activity >= NXHID_TIMEOUT_MS) { web_drop(w); return; }
    if (w->output_sent < w->output_size) {
        ssize_t n = send(w->client, w->output + w->output_sent, w->output_size - w->output_sent, SEND_FLAGS);
        if (n > 0) w->output_sent += (size_t)n;
        else if (n == 0 || !would_block()) web_drop(w);
        return;
    }
    // Like the TCP sender: one command per tick, only after the previous reply went out.
    WsFrame f = ws_parse(w->input, w->used);
    if (f.type == WS_INCOMPLETE) {
        ssize_t n = recv(w->client, w->input + w->used, sizeof(w->input) - w->used, 0);
        if (n < 0 && would_block()) return;
        if (n <= 0) { web_drop(w); return; }
        w->used += (size_t)n;
        f = ws_parse(w->input, w->used);
        if (f.type == WS_INCOMPLETE) return;
    }
    if (f.type == WS_INVALID) { web_drop(w); return; }
    uint8_t payload[WS_MAX_PAYLOAD];
    memcpy(payload, f.payload, f.length);
    memmove(w->input, w->input + f.consumed, w->used - f.consumed);
    w->used -= f.consumed;
    f.payload = payload;
    frame(w, f, now);
}

void web_tick(WebServer *w, uint64_t now, bool enabled) {
    if (w->listener < 0) return;
    tick_client(w, now, enabled);
    for (int i = 0; i < WEB_HTTP_SLOTS; i++) tick_slot(w, &w->slots[i], now, enabled);
    struct sockaddr_in addr;
    socklen_t size = sizeof(addr);
    int incoming = accept(w->listener, (struct sockaddr *)&addr, &size);
    if (incoming < 0) return;
    HttpSlot *free_slot = NULL, *oldest_reading = NULL;
    for (int i = 0; i < WEB_HTTP_SLOTS && !free_slot; i++) {
        HttpSlot *slot = &w->slots[i];
        if (slot->fd < 0) free_slot = slot;
        else if (!slot->header_size && (!oldest_reading || slot->started < oldest_reading->started))
            oldest_reading = slot;
    }
    // Connections that never finish a request must not lock the page out.
    if (!free_slot && oldest_reading) {
        close_slot(oldest_reading);
        free_slot = oldest_reading;
    }
    if (!free_slot || !nonblock(incoming)) { close(incoming); return; }
    int yes = 1;
    setsockopt(incoming, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
#ifdef SO_NOSIGPIPE
    setsockopt(incoming, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
    *free_slot = (HttpSlot){.fd = incoming, .started = now};
}
