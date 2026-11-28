#include "usb_session.h"
#include "usb_device.h"
#include "usb_keyboard.h"
#include "usb_pro.h"

enum {
    PRO_THREAD_STACK = 0x4000,
    PRO_THREAD_PRIORITY = 0x2B, // Above the main thread, so the 8 ms stream keeps time.
    PRO_POLL_NS = 1000000,
};

static const UsbIdentity pro_identity = {
    0x057E, 0x2009, 0x0210, "Nintendo Co., Ltd.", "Pro Controller", "000000000001"
};
static UsbMode mode;
static bool active, has_keyboard, has_pad, thread_running, stop_thread;
static Thread pro_thread;

const char *usb_mode_name(UsbMode m) {
    static const char *const names[USB_MODE_COUNT] = {"kvm", "keyboard", "controller"};
    return m < USB_MODE_COUNT ? names[m] : "unknown";
}

static void pro_loop(void *arg) {
    (void)arg;
    while (!__atomic_load_n(&stop_thread, __ATOMIC_ACQUIRE)) {
        if (R_FAILED(usb_pro_service())) return; // Latched; the main loop restarts USB.
        svcSleepThread(PRO_POLL_NS);
    }
}

static void stop_pro_thread(void) {
    if (!thread_running) return;
    __atomic_store_n(&stop_thread, true, __ATOMIC_RELEASE);
    threadWaitForExit(&pro_thread);
    threadClose(&pro_thread);
    thread_running = false;
}

static Result start_pro_thread(void) {
    __atomic_store_n(&stop_thread, false, __ATOMIC_RELEASE);
    Result rc = threadCreate(&pro_thread, pro_loop, NULL, NULL, PRO_THREAD_STACK, PRO_THREAD_PRIORITY, -2);
    if (R_FAILED(rc)) return rc;
    rc = threadStart(&pro_thread);
    if (R_FAILED(rc)) {
        threadClose(&pro_thread);
        return rc;
    }
    thread_running = true;
    return 0;
}

void usb_session_exit(void) {
    stop_pro_thread(); // Before usb:ds goes away underneath it.
    if (mode == USB_MODE_KEYBOARD) {
        usb_keyboard_exit();
    } else {
        usb_device_end();
        usb_keyboard_detach();
        usb_pro_detach();
    }
    active = has_keyboard = has_pad = false;
}

Result usb_session_init(UsbMode m) {
    if (active) return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
    if (m >= USB_MODE_COUNT) return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    mode = m;
    Result rc;
    if (m == USB_MODE_KEYBOARD) {
        rc = usb_keyboard_init();
    } else {
        rc = usb_device_begin(&pro_identity);
        if (R_FAILED(rc)) return rc;
        rc = usb_pro_attach(0, 0x81, 0x01);
        if (R_SUCCEEDED(rc) && m == USB_MODE_KVM) rc = usb_keyboard_attach(1, 0x82);
        if (R_SUCCEEDED(rc)) rc = usb_device_enable();
        if (R_SUCCEEDED(rc)) rc = start_pro_thread();
        if (R_FAILED(rc)) {
            usb_session_exit();
            return rc;
        }
    }
    if (R_FAILED(rc)) return rc;
    active = true;
    has_keyboard = m != USB_MODE_CONTROLLER;
    has_pad = m != USB_MODE_KEYBOARD;
    return 0;
}

Result usb_session_tick(void) {
    if (!active) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    if (has_pad) {
        Result rc = usb_pro_fault();
        if (R_FAILED(rc)) return rc;
    }
    return has_keyboard ? usb_keyboard_tick() : 0;
}

bool usb_session_ready(void) {
    if (!active) return false;
    if (has_keyboard && usb_keyboard_ready()) return true;
    UsbState state;
    return has_pad && R_SUCCEEDED(usb_pro_fault()) &&
        R_SUCCEEDED(usbDsGetState(&state)) && state == UsbState_Configured;
}

bool usb_session_has_keyboard(void) { return active && has_keyboard; }
bool usb_session_has_pad(void) { return active && has_pad; }
bool usb_session_keyboard_ready(void) { return usb_session_has_keyboard() && usb_keyboard_ready(); }

Result usb_session_keyboard_write(const u8 report[8]) {
    if (!has_keyboard) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    return usb_keyboard_write(report);
}

u8 usb_session_leds(void) { return has_keyboard ? usb_keyboard_leds() : 0; }
void usb_session_pad_write(const PadInput *input) { if (has_pad) usb_pro_set_input(input); }
ProStage usb_session_pad_stage(void) { return has_pad ? usb_pro_stage() : PRO_STAGE_WAITING; }
u8 usb_session_player_lights(void) { return has_pad ? usb_pro_player_lights() : 0; }
