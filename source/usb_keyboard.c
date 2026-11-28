#include "usb_keyboard.h"
#include "usb_control.h"
#include "usb_device.h"
#include <string.h>

#ifndef NXHID_USB_VID
// pid.codes test identity: private testing only, not a unique production allocation.
#define NXHID_USB_VID 0x1209
#endif
#ifndef NXHID_USB_PID
#define NXHID_USB_PID 0x0001
#endif

// Boot-compatible keyboard: modifiers, reserved byte, six key usages; LED output.
static const u8 report_descriptor[] = {
    0x05,0x01, 0x09,0x06, 0xA1,0x01, 0x05,0x07,
    0x19,0xE0, 0x29,0xE7, 0x15,0x00, 0x25,0x01,
    0x75,0x01, 0x95,0x08, 0x81,0x02,
    0x95,0x01, 0x75,0x08, 0x81,0x01,
    0x95,0x05, 0x75,0x01, 0x05,0x08,
    0x19,0x01, 0x29,0x05, 0x91,0x02,
    0x95,0x01, 0x75,0x03, 0x91,0x01,
    0x95,0x06, 0x75,0x08, 0x15,0x00, 0x25,0x73,
    0x05,0x07, 0x19,0x00, 0x29,0x73, 0x81,0x00, 0xC0
};
static const u8 hid_descriptor[] = {
    9, USB_DT_HID, 0x11, 0x01, 0, 1, USB_DT_REPORT,
    sizeof(report_descriptor), 0
};
static UsbDsInterface *interface;
static UsbDsEndpoint *endpoint;
static bool initialized, owns_device, was_ready;
static Result fault;
static bool input_pending, release_pending, input_is_release;
static u32 input_id;
// USB DMA buffers must remain page aligned and alive until session teardown.
static u8 control_buffer[0x1000] __attribute__((aligned(0x1000)));
static u8 input_buffer[0x1000] __attribute__((aligned(0x1000)));
static u8 last_report[8], idle_rate, protocol, leds;
static u64 last_sent;

enum {
    REPORT_TIMEOUT_MS = 250,
    EVENT_POLL_NS = 1000000,
};

static const UsbIdentity identity = {
    NXHID_USB_VID, NXHID_USB_PID, 0x0100, "NXHID", "NXHID Wi-Fi Keyboard", NULL
};

static u64 milliseconds(void) { return armTicksToNs(armGetSystemTick()) / 1000000; }
static Result remember_error(Result rc) {
    if (R_FAILED(rc)) fault = rc;
    return rc;
}

void usb_keyboard_detach(void) {
    initialized = was_ready = false;
    input_pending = release_pending = input_is_release = false;
    fault = 0;
    memset(last_report, 0, sizeof(last_report));
    leds = 0;
    interface = NULL;
    endpoint = NULL;
}

void usb_keyboard_exit(void) {
    if (owns_device) usb_device_end();
    owns_device = false;
    usb_keyboard_detach();
}

Result usb_keyboard_init(void) {
    if (initialized) return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
    Result rc = usb_device_begin(&identity);
    if (R_FAILED(rc)) return rc;
    owns_device = true;
    rc = usb_keyboard_attach(0, 0x81);
    if (R_SUCCEEDED(rc)) rc = usb_device_enable();
    if (R_FAILED(rc)) usb_keyboard_exit();
    return rc;
}

Result usb_keyboard_attach(u8 index, u8 address) {
    if (initialized) return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
    Result rc;
#define TRY(expr) do { rc = (expr); if (R_FAILED(rc)) goto fail; } while (0)
    TRY(usbDsRegisterInterfaceEx(&interface, index));
    struct usb_interface_descriptor intf = {
        .bLength = USB_DT_INTERFACE_SIZE, .bDescriptorType = USB_DT_INTERFACE,
        .bInterfaceNumber = index, .bNumEndpoints = 1,
        .bInterfaceClass = USB_CLASS_HID, .bInterfaceSubClass = 1, .bInterfaceProtocol = 1
    };
    struct usb_endpoint_descriptor ep = {
        .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
        .bEndpointAddress = address, .bmAttributes = USB_TRANSFER_TYPE_INTERRUPT,
        .wMaxPacketSize = 8, .bInterval = 10
    };
    struct usb_ss_endpoint_companion_descriptor companion = {
        .bLength = 6, .bDescriptorType = USB_DT_SS_ENDPOINT_COMPANION, .wBytesPerInterval = 8
    };
    for (UsbDeviceSpeed speed = UsbDeviceSpeed_Full; speed <= UsbDeviceSpeed_Super; speed++) {
        // Full speed: 10 ms; high/super: 2^(7-1) microframes = 8 ms.
        ep.bInterval = speed == UsbDeviceSpeed_Full ? 10 : 7;
        TRY(usbDsInterface_AppendConfigurationData(interface, speed, &intf, sizeof(intf)));
        TRY(usbDsInterface_AppendConfigurationData(interface, speed, hid_descriptor, sizeof(hid_descriptor)));
        TRY(usbDsInterface_AppendConfigurationData(interface, speed, &ep, sizeof(ep)));
        if (speed == UsbDeviceSpeed_Super)
            TRY(usbDsInterface_AppendConfigurationData(interface, speed, &companion, sizeof(companion)));
    }
    TRY(usbDsInterface_RegisterEndpoint(interface, &endpoint, address));
    TRY(usbDsInterface_EnableInterface(interface));
#undef TRY
    memset(last_report, 0, sizeof(last_report));
    idle_rate = leds = 0;
    protocol = 1;
    last_sent = milliseconds();
    was_ready = false;
    release_pending = true;
    initialized = true;
    return 0;
fail:
    usb_keyboard_detach();
    return rc;
}

bool usb_keyboard_ready(void) {
    UsbState state;
    return initialized && R_SUCCEEDED(fault) && was_ready && !release_pending &&
        R_SUCCEEDED(usbDsGetState(&state)) && state == UsbState_Configured;
}

uint8_t usb_keyboard_leds(void) { return leds; }

// Each control stage is bounded; the public entry points latch failures until exit.
static Result control_stage(bool in, size_t size) {
    return usb_control_stage(interface, control_buffer, in, size);
}

static Result control_reply(const void *data, size_t size, u16 requested) {
    return usb_control_reply(interface, control_buffer, data, size, requested);
}

static Result service_setup(void) {
    Result rc = eventWait(&interface->SetupEvent, 0);
    if (rc == KERNELRESULT(TimedOut)) return 0;
    if (R_FAILED(rc)) return rc;
    rc = usb_clear_event(&interface->SetupEvent);
    if (R_FAILED(rc)) return rc;
    struct usb_control_setup s;
    rc = usbDsInterface_GetSetupPacket(interface, &s, sizeof(s));
    if (R_FAILED(rc)) return rc;
    if (usb_setup_for_other_interface(&s, interface)) return 0;
    if (s.wIndex != interface->interface_index) return usbDsInterface_StallCtrl(interface);
    const u8 zero[2] = {0};
    if (s.bmRequestType == 0x81 && s.bRequest == USB_REQUEST_GET_STATUS && s.wValue == 0 && s.wLength == 2)
        return control_reply(zero, 2, s.wLength);
    if (s.bmRequestType == 0x81 && s.bRequest == USB_REQUEST_GET_INTERFACE && s.wValue == 0 && s.wLength == 1)
        return control_reply(zero, 1, s.wLength);
    if (s.bmRequestType == 0x01 && s.bRequest == USB_REQUEST_SET_INTERFACE && s.wValue == 0 && s.wLength == 0)
        return control_stage(true, 0);
    if (s.bmRequestType == 0x81 && s.bRequest == USB_REQUEST_GET_DESCRIPTOR && !(s.wValue & 0xff)) {
        if ((s.wValue >> 8) == USB_DT_REPORT)
            return control_reply(report_descriptor, sizeof(report_descriptor), s.wLength);
        if ((s.wValue >> 8) == USB_DT_HID)
            return control_reply(hid_descriptor, sizeof(hid_descriptor), s.wLength);
    }
    if (s.bmRequestType == 0xA1) {
        if (s.bRequest == 1 && s.wValue == 0x0100) // GET_REPORT input
            return control_reply(last_report, sizeof(last_report), s.wLength);
        if (s.bRequest == 1 && s.wValue == 0x0200) // GET_REPORT LEDs
            return control_reply(&leds, 1, s.wLength);
        if (s.bRequest == 2 && s.wValue == 0 && s.wLength == 1) // GET_IDLE
            return control_reply(&idle_rate, 1, s.wLength);
        if (s.bRequest == 3 && s.wValue == 0 && s.wLength == 1) // GET_PROTOCOL
            return control_reply(&protocol, 1, s.wLength);
    }
    if (s.bmRequestType == 0x21) {
        if (s.bRequest == 9 && s.wValue == 0x0200 && s.wLength == 1) { // SET_REPORT LEDs
            rc = control_stage(false, 1);
            if (R_FAILED(rc)) return rc;
            leds = control_buffer[0] & 0x1f;
            return control_stage(true, 0);
        }
        if (s.bRequest == 10 && !(s.wValue & 0xff) && s.wLength == 0) { // SET_IDLE
            idle_rate = s.wValue >> 8;
            return control_stage(true, 0);
        }
        if (s.bRequest == 11 && s.wValue <= 1 && s.wLength == 0) { // SET_PROTOCOL
            protocol = s.wValue;
            return control_stage(true, 0);
        }
    }
    return usbDsInterface_StallCtrl(interface);
}

static Result read_state(UsbState *state) {
    Result rc = usbDsGetState(state);
    if (R_FAILED(rc)) return rc;
    if (*state == UsbState_Suspended) {
        // Keep the USB session and host LED/protocol state across selective suspend.
        // Drop held keys and deliver a neutral report before accepting a new sender.
        memset(last_report, 0, sizeof(last_report));
        release_pending = true;
    } else if (*state == UsbState_Configured) {
        was_ready = true;
    } else if (was_ready) {
        return usb_io_error(); // A reset or unplug needs a fresh session, unlike suspend.
    }
    return 0;
}

static Result start_input(const u8 report[8], bool release) {
    // No writes to this DMA buffer until its matching completion has been consumed.
    if (input_pending) return usb_io_error();
    Result rc = usb_clear_event(&endpoint->CompletionEvent);
    if (R_FAILED(rc)) return rc;
    memcpy(input_buffer, report, 8);
    rc = usbDsEndpoint_PostBufferAsync(endpoint, input_buffer, 8, &input_id);
    if (R_FAILED(rc)) return rc;
    input_pending = true;
    input_is_release = release;
    return 0;
}

static Result poll_input(u64 timeout) {
    if (!input_pending) return 0;
    Result rc = eventWait(&endpoint->CompletionEvent, timeout);
    if (rc == KERNELRESULT(TimedOut)) return 0;
    if (R_FAILED(rc)) return rc;
    rc = usb_clear_event(&endpoint->CompletionEvent);
    if (R_FAILED(rc)) return rc;
    UsbDsReportData reports;
    rc = usbDsEndpoint_GetReportData(endpoint, &reports);
    if (R_FAILED(rc)) return rc;
    u32 transferred;
    rc = usbDsParseReportData(&reports, input_id, NULL, &transferred);
    if (rc == MAKERESULT(Module_Libnx, LibnxError_NotFound)) return 0;
    if (R_FAILED(rc)) return rc;
    if (transferred != 8) return usb_io_error();
    input_pending = false;
    if (input_is_release) release_pending = false;
    last_sent = milliseconds();
    return 0;
}

static Result wait_input(void) {
    u64 deadline = milliseconds() + REPORT_TIMEOUT_MS;
    while (input_pending) {
        Result rc = poll_input(EVENT_POLL_NS);
        if (R_FAILED(rc)) return rc;
        UsbState state;
        rc = read_state(&state);
        if (R_FAILED(rc)) return rc;
        if (state != UsbState_Configured) return usb_io_error();
        if (!input_pending) return 0;
        if (milliseconds() >= deadline) return KERNELRESULT(TimedOut);
        rc = service_setup();
        if (R_FAILED(rc)) return rc;
    }
    return 0;
}

static Result write_report(const uint8_t report[8]) {
    UsbState state;
    Result rc = read_state(&state);
    if (R_FAILED(rc)) return rc;
    bool release = !memcmp(report, (const u8[8]){0}, 8);
    // server_drop releases keys while suspended; send that release after resume.
    if (state == UsbState_Suspended && release) return 0;
    if (state != UsbState_Configured) return usb_io_error();
    rc = wait_input();
    if (R_FAILED(rc)) return rc;
    if (release_pending && !release) {
        rc = start_input((const u8[8]){0}, true);
        if (R_FAILED(rc)) return rc;
        rc = wait_input();
        if (R_FAILED(rc)) return rc;
    }
    rc = start_input(report, release);
    if (R_FAILED(rc)) return rc;
    rc = wait_input();
    if (R_FAILED(rc)) return rc;
    memmove(last_report, report, 8);
    return 0;
}

Result usb_keyboard_write(const uint8_t report[8]) {
    if (!initialized) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    if (R_FAILED(fault)) return fault;
    return remember_error(write_report(report));
}

static Result tick(void) {
    UsbState state;
    Result rc = read_state(&state);
    if (R_FAILED(rc) || state == UsbState_Suspended) return rc;
    rc = service_setup();
    if (R_FAILED(rc)) return rc;
    rc = read_state(&state);
    if (R_FAILED(rc) || state != UsbState_Configured) return rc;
    rc = poll_input(0);
    if (R_FAILED(rc) || input_pending) return rc;
    if (release_pending) return start_input((const u8[8]){0}, true);
    // A configured host may stop polling while loading its HID driver or idling.
    // Keep one transfer pending without blocking control requests or resetting USB.
    if (idle_rate && milliseconds() - last_sent >= (u64)idle_rate * 4)
        return start_input(last_report, false);
    return 0;
}

Result usb_keyboard_tick(void) {
    if (!initialized) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    if (R_FAILED(fault)) return fault;
    return remember_error(tick());
}
