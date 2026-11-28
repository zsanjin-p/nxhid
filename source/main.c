#include <switch.h>
#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include "commands.h"
#include "server.h"
#include "settings.h"
#include "usb_session.h"
#include "web.h"

#define PAGE_PATH "romfs:/index.html"

static Result usb_fault;

static bool write_keyboard(const uint8_t report[8]) {
    // Never reuse a DMA buffer following a failed transfer before teardown.
    if (R_FAILED(usb_fault)) return false;
    // A host that has not bound the keyboard must not cost the controller its session.
    if (!usb_session_keyboard_ready()) return false;
    usb_fault = usb_session_keyboard_write(report);
    return R_SUCCEEDED(usb_fault);
}

static void write_pad(const PadInput *input) {
    if (R_SUCCEEDED(usb_fault)) usb_session_pad_write(input);
}

static uint8_t read_leds(void) { return usb_session_leds(); }

static int requested_mode = -1;

static bool request_mode(const char *name) {
    for (int m = 0; m < USB_MODE_COUNT; m++) {
        if (!strcmp(name, usb_mode_name((UsbMode)m))) {
            requested_mode = m;
            return true;
        }
    }
    return false;
}

static InputSink sink = {.write_keyboard = write_keyboard, .write_pad = write_pad, .read_leds = read_leds,
                         .keyboard_ready = usb_session_keyboard_ready, .set_mode = request_mode};

static Result start_usb(UsbMode mode) {
    sink.keyboard = mode != USB_MODE_CONTROLLER;
    sink.pad = mode != USB_MODE_KEYBOARD;
    sink.mode = usb_mode_name(mode);
    usb_fault = 0;
    return usb_session_init(mode);
}

static u64 milliseconds(void) { return armTicksToNs(armGetSystemTick()) / 1000000; }

static char *load_page(size_t *size) {
    FILE *file = fopen(PAGE_PATH, "rb");
    if (!file) return NULL;
    char *page = NULL;
    long length = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (length > 0 && fseek(file, 0, SEEK_SET) == 0 && (page = malloc((size_t)length))) {
        if (fread(page, 1, (size_t)length, file) == (size_t)length) *size = (size_t)length;
        else { free(page); page = NULL; }
    }
    fclose(file);
    return page;
}

static const char *mode_title(UsbMode mode) {
    switch (mode) {
    case USB_MODE_KVM: return "KVM: keyboard + Pro Controller";
    case USB_MODE_KEYBOARD: return "Keyboard only";
    default: return "Pro Controller only";
    }
}

static void describe_pad(char *out, size_t size) {
    if (!usb_session_has_pad()) { snprintf(out, size, "not in this mode"); return; }
    u8 lights = usb_session_player_lights();
    switch (usb_session_pad_stage()) {
    case PRO_STAGE_WAITING: snprintf(out, size, "waiting for the host"); break;
    case PRO_STAGE_HANDSHAKE: snprintf(out, size, "handshaking"); break;
    default:
        if (lights) snprintf(out, size, "connected, player lights %c%c%c%c",
                             lights & 1 ? '*' : '.', lights & 2 ? '*' : '.',
                             lights & 4 ? '*' : '.', lights & 8 ? '*' : '.');
        else snprintf(out, size, "connected");
        break;
    }
}

int main(void) {
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    bool sockets = false, network = false, usb = false, romfs = false, web_open = false;
    static Commands commands; // Holds the typing queues: too big for the stack.
    commands_init(&commands, &sink);
    Server server = {.listener = -1, .client = -1};
    WebServer web;
    Settings settings = settings_load(SETTINGS_PATH);
    UsbMode mode = USB_MODE_KVM;
    char message[160] = "", note[96] = "";
    char *page = NULL;
    size_t page_size = 0;
    Result rc = 0;

    if (appletGetAppletType() != AppletType_Application) {
        snprintf(message, sizeof(message), "Full application mode required.\nHold R while launching a game, then open NXHID KVM.");
        goto error;
    }
    rc = appletSetFocusHandlingMode(AppletFocusHandlingMode_NoSuspend);
    if (R_FAILED(rc)) {
        snprintf(message, sizeof(message), "Could not configure application focus.");
        goto error;
    }
    rc = socketInitializeDefault();
    if (R_FAILED(rc)) {
        snprintf(message, sizeof(message), "Could not initialize networking.");
        goto error;
    }
    sockets = true;
    rc = nifmInitialize(NifmServiceType_User);
    if (R_FAILED(rc)) {
        snprintf(message, sizeof(message), "Could not initialize Wi-Fi.");
        goto error;
    }
    network = true;
    romfs = R_SUCCEEDED(romfsInit());
    if (romfs) page = load_page(&page_size);
    rc = start_usb(mode);
    if (R_FAILED(rc)) {
        snprintf(message, sizeof(message), "Could not initialize USB.");
        goto error;
    }
    usb = true;
    rc = 0;
    if (!server_init(&server, NXHID_PORT, &commands, SENDER_TCP)) {
        snprintf(message, sizeof(message), "Cannot listen on TCP %d: %s", NXHID_PORT, strerror(errno));
        goto error;
    }
    if (settings.web) {
        web_open = web_init(&web, WEB_PORT, &commands, page, page_size);
        if (!web_open) snprintf(note, sizeof(note), "Web UI unavailable: TCP %d: %s", WEB_PORT, strerror(errno));
    }
    appletSetAutoSleepDisabled(true);
    u64 next_draw = 0;
    int pending_mode = -1;
    while (appletMainLoop()) {
        padUpdate(&pad);
        bool focused = appletGetFocusState() == AppletFocusState_InFocus;
        u64 down = focused ? padGetButtonsDown(&pad) : 0;
        if (down & HidNpadButton_Plus) break;
        if (down & HidNpadButton_B) {
            server_drop(&server);
            if (web_open) web_drop(&web);
            snprintf(message, sizeof(message), "Senders disconnected. Waiting for new connections.");
        }
        if (down & HidNpadButton_Y) {
            settings.web = !web_open;
            if (web_open) {
                web_close(&web);
                web_open = false;
            } else {
                web_open = web_init(&web, WEB_PORT, &commands, page, page_size);
            }
            int listen_error = errno;
            bool saved = settings_save(SETTINGS_PATH, &settings);
            if (settings.web && !web_open)
                snprintf(note, sizeof(note), "Web UI unavailable: TCP %d: %s", WEB_PORT, strerror(listen_error));
            else
                snprintf(note, sizeof(note), saved ? "Web UI %s. Saved for next launch."
                                                   : "Web UI %s for now; could not save the setting.",
                         web_open ? "on" : "off");
        }
        if (R_SUCCEEDED(usb_fault)) usb_fault = usb_session_tick();
        bool ready = R_SUCCEEDED(usb_fault) && usb_session_ready();
        u64 now = milliseconds();
        server_tick(&server, now, ready && focused);
        if (web_open) web_tick(&web, now, ready && focused);
        commands_tick(&commands, now);
        // A sender's MODE request applies one tick later, once its OK has gone out.
        int next_mode = down & HidNpadButton_X ? (int)((mode + 1) % USB_MODE_COUNT) : pending_mode;
        pending_mode = requested_mode;
        requested_mode = -1;
        if (next_mode >= 0 && next_mode != (int)mode) {
            server_drop(&server);
            if (web_open) web_drop(&web);
            usb_session_exit();
            usb = false;
            mode = (UsbMode)next_mode;
            rc = start_usb(mode);
            if (R_FAILED(rc)) {
                snprintf(message, sizeof(message), "Could not switch USB to %s mode.", usb_mode_name(mode));
                goto error;
            }
            usb = true;
            ready = false;
            snprintf(message, sizeof(message), "USB mode changed. Reconnect senders once USB is ready.");
        }
        if (R_FAILED(usb_fault)) {
            ready = false;
            server_drop(&server);
            if (web_open) web_drop(&web);
            snprintf(message, sizeof(message), "USB reset (%08x). Reconnect senders once USB is ready.", usb_fault);
            usb_session_exit();
            usb = false;
            rc = start_usb(mode);
            if (R_FAILED(rc)) {
                snprintf(message, sizeof(message), "Could not restart USB.");
                goto error;
            }
            usb = true;
        }
        bool web_sender = web_open && web.client >= 0;
        if (server.client >= 0 || web_sender) message[0] = 0;
        if (focused && now >= next_draw) {
            next_draw = now + 250;
            u32 ip = 0;
            char address[32] = "Wi-Fi not connected";
            bool has_ip = R_SUCCEEDED(nifmGetCurrentIpAddress(&ip)) && ip;
            if (has_ip)
                inet_ntop(AF_INET, &ip, address, sizeof(address));
            const char *status = message;
            if (!*status) {
                if (!ready)
                    status = "Connect the Switch USB-C port directly to the target device.";
                else if (server.client >= 0 || web_sender)
                    status = "Forwarding input.";
                else if (!has_ip)
                    status = "Connect the Switch to Wi-Fi.";
                else
                    status = "Ready. Connect a sender or open the web UI.";
            }
            char controller[48];
            describe_pad(controller, sizeof(controller));
            printf("\x1b[2J\x1b[HNXHID KVM - Wi-Fi to USB keyboard and Pro Controller\n\n");
            printf("Switch IP:   %s\n", address);
            printf("TCP sender:  port %d, %s\n", NXHID_PORT, server.client >= 0 ? server.peer : "waiting");
            if (web_open)
                printf("Web UI:      http://%s:%d/  browser: %s\n", has_ip ? address : "<switch-ip>", WEB_PORT,
                       web_sender ? web.peer : "waiting");
            else
                printf("Web UI:      off\n");
            printf("\nUSB mode:    %s\n", mode_title(mode));
            printf("USB:         %s\n", ready ? "Connected" : "Waiting for USB host");
            if (usb_session_has_keyboard()) {
                u8 leds = usb_session_leds();
                printf("Keyboard:    %s  LEDs: Num %s  Caps %s  Scroll %s\n",
                       ready && usb_session_keyboard_ready() ? "ready" : "waiting for driver",
                       leds & 1 ? "on" : "off", leds & 2 ? "on" : "off", leds & 4 ? "on" : "off");
            } else {
                printf("Keyboard:    not in this mode\n");
            }
            printf("Controller:  %s\n", controller);
            printf("Inputs:      %lu\n\n", server.reports + (web_open ? web.reports : 0));
            printf("X: USB mode   Y: web UI on/off   B: disconnect senders   +: exit\n\n%s\n", status);
            if (*note) printf("%s\n", note);
            printf("\nComputer or browser -> Wi-Fi -> Switch -> USB -> target device\n");
            consoleUpdate(NULL);
        }
        svcSleepThread(1000000);
    }
    goto cleanup;
error:
    server_close(&server);
    if (web_open) { web_close(&web); web_open = false; }
    if (usb) { usb_session_exit(); usb = false; }
    bool error_drawn = false;
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (appletGetFocusState() == AppletFocusState_InFocus) {
            if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
            if (!error_drawn) {
                printf("\x1b[2J\x1b[HNXHID KVM could not continue.\n");
                if (R_FAILED(rc)) printf("Result: %08x\n", rc);
                printf("%s\n\nPress + to exit.\n", message);
                consoleUpdate(NULL);
                error_drawn = true;
            }
        } else {
            error_drawn = false;
        }
        svcSleepThread(10000000);
    }
cleanup:
    server_close(&server);
    if (web_open) web_close(&web);
    if (usb) usb_session_exit();
    free(page);
    if (romfs) romfsExit();
    if (network) nifmExit();
    if (sockets) socketExit();
    appletSetAutoSleepDisabled(false);
    consoleExit(NULL);
    return 0;
}
