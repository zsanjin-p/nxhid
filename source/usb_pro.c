#include "usb_pro.h"
#include "usb_control.h"
#include <string.h>

static const u8 hid_descriptor[] = {
    9, USB_DT_HID, 0x11, 0x01, 0, 1, USB_DT_REPORT,
    sizeof(pro_report_descriptor) & 0xFF, sizeof(pro_report_descriptor) >> 8
};
static UsbDsInterface *interface;
static UsbDsEndpoint *in_endpoint, *out_endpoint;
static bool initialized, was_configured, in_pending, out_pending;
static u32 in_id, out_id;
static u8 idle_rate;
static u64 last_input;
// USB DMA buffers must remain page aligned and alive until session teardown.
static u8 control_buffer[0x1000] __attribute__((aligned(0x1000)));
static u8 in_buffer[0x1000] __attribute__((aligned(0x1000)));
static u8 out_buffer[0x1000] __attribute__((aligned(0x1000)));
// Guards the protocol state and the fault, which other threads read.
static Mutex lock;
static ProState pro;
static Result fault;

static u64 milliseconds(void) { return armTicksToNs(armGetSystemTick()) / 1000000; }

static Result remember_error(Result rc) {
    if (R_FAILED(rc)) {
        mutexLock(&lock);
        fault = rc;
        mutexUnlock(&lock);
    }
    return rc;
}

void usb_pro_detach(void) {
    initialized = was_configured = in_pending = out_pending = false;
    idle_rate = 0;
    interface = NULL;
    in_endpoint = out_endpoint = NULL;
    mutexLock(&lock);
    pro_reset(&pro);
    fault = 0;
    mutexUnlock(&lock);
}

Result usb_pro_attach(u8 index, u8 in_address, u8 out_address) {
    if (initialized) return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
    Result rc;
#define TRY(expr) do { rc = (expr); if (R_FAILED(rc)) goto fail; } while (0)
    TRY(usbDsRegisterInterfaceEx(&interface, index));
    struct usb_interface_descriptor intf = {
        .bLength = USB_DT_INTERFACE_SIZE, .bDescriptorType = USB_DT_INTERFACE,
        .bInterfaceNumber = index, .bNumEndpoints = 2, .bInterfaceClass = USB_CLASS_HID
    };
    // A real pad lists IN before OUT.
    struct usb_endpoint_descriptor in = {
        .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
        .bEndpointAddress = in_address, .bmAttributes = USB_TRANSFER_TYPE_INTERRUPT,
        .wMaxPacketSize = PRO_REPORT_SIZE
    };
    struct usb_endpoint_descriptor out = in;
    out.bEndpointAddress = out_address;
    struct usb_ss_endpoint_companion_descriptor companion = {
        .bLength = 6, .bDescriptorType = USB_DT_SS_ENDPOINT_COMPANION, .wBytesPerInterval = PRO_REPORT_SIZE
    };
    for (UsbDeviceSpeed speed = UsbDeviceSpeed_Full; speed <= UsbDeviceSpeed_Super; speed++) {
        // Full speed: 8 ms; high/super: 2^(7-1) microframes = 8 ms.
        in.bInterval = out.bInterval = speed == UsbDeviceSpeed_Full ? 8 : 7;
        TRY(usbDsInterface_AppendConfigurationData(interface, speed, &intf, sizeof(intf)));
        TRY(usbDsInterface_AppendConfigurationData(interface, speed, hid_descriptor, sizeof(hid_descriptor)));
        TRY(usbDsInterface_AppendConfigurationData(interface, speed, &in, sizeof(in)));
        if (speed == UsbDeviceSpeed_Super)
            TRY(usbDsInterface_AppendConfigurationData(interface, speed, &companion, sizeof(companion)));
        TRY(usbDsInterface_AppendConfigurationData(interface, speed, &out, sizeof(out)));
        if (speed == UsbDeviceSpeed_Super)
            TRY(usbDsInterface_AppendConfigurationData(interface, speed, &companion, sizeof(companion)));
    }
    TRY(usbDsInterface_RegisterEndpoint(interface, &in_endpoint, in_address));
    TRY(usbDsInterface_RegisterEndpoint(interface, &out_endpoint, out_address));
    TRY(usbDsInterface_EnableInterface(interface));
#undef TRY
    last_input = milliseconds();
    initialized = true;
    return 0;
fail:
    usb_pro_detach();
    return rc;
}

Result usb_pro_fault(void) {
    if (!initialized) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    mutexLock(&lock);
    Result rc = fault;
    mutexUnlock(&lock);
    return rc;
}

void usb_pro_set_input(const PadInput *input) {
    mutexLock(&lock);
    pro.input = *input;
    mutexUnlock(&lock);
}

ProStage usb_pro_stage(void) {
    mutexLock(&lock);
    ProStage stage = pro_stage(&pro);
    mutexUnlock(&lock);
    return stage;
}

u8 usb_pro_player_lights(void) {
    mutexLock(&lock);
    u8 lights = pro.player_lights;
    mutexUnlock(&lock);
    return lights;
}

static void host_report(const u8 *data, size_t size) {
    mutexLock(&lock);
    pro_host_report(&pro, data, size);
    mutexUnlock(&lock);
}

static Result control_reply(const void *data, size_t size, u16 requested) {
    return usb_control_reply(interface, control_buffer, data, size, requested);
}

// The console normally writes over interrupt OUT; SET_REPORT is accepted too.
static Result set_report(u8 id, u16 size) {
    Result rc = usb_control_stage(interface, control_buffer, false, size);
    if (R_FAILED(rc)) return rc;
    u8 report[PRO_REPORT_SIZE + 1];
    size_t used = 0;
    if (id && control_buffer[0] != id) report[used++] = id; // Data normally repeats the id.
    memcpy(report + used, control_buffer, size);
    host_report(report, used + size);
    return usb_control_stage(interface, control_buffer, true, 0);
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
        return usb_control_stage(interface, control_buffer, true, 0);
    if (s.bmRequestType == 0x81 && s.bRequest == USB_REQUEST_GET_DESCRIPTOR && !(s.wValue & 0xff)) {
        if ((s.wValue >> 8) == USB_DT_REPORT)
            return control_reply(pro_report_descriptor, sizeof(pro_report_descriptor), s.wLength);
        if ((s.wValue >> 8) == USB_DT_HID)
            return control_reply(hid_descriptor, sizeof(hid_descriptor), s.wLength);
    }
    if (s.bmRequestType == 0xA1 && s.bRequest == 2 && s.wValue == 0 && s.wLength == 1) // GET_IDLE
        return control_reply(&idle_rate, 1, s.wLength);
    if (s.bmRequestType == 0x21) {
        if (s.bRequest == 9 && s.wLength && s.wLength <= PRO_REPORT_SIZE) // SET_REPORT
            return set_report(s.wValue & 0xff, s.wLength);
        if (s.bRequest == 10 && !(s.wValue & 0xff) && s.wLength == 0) { // SET_IDLE
            idle_rate = s.wValue >> 8;
            return usb_control_stage(interface, control_buffer, true, 0);
        }
    }
    return usbDsInterface_StallCtrl(interface);
}

// Completion of the transfer `id` on `endpoint`; *done stays false for stale events.
static Result poll_endpoint(UsbDsEndpoint *endpoint, u32 id, bool *done, u32 *transferred) {
    *done = false;
    Result rc = eventWait(&endpoint->CompletionEvent, 0);
    if (rc == KERNELRESULT(TimedOut)) return 0;
    if (R_FAILED(rc)) return rc;
    rc = usb_clear_event(&endpoint->CompletionEvent);
    if (R_FAILED(rc)) return rc;
    UsbDsReportData reports;
    rc = usbDsEndpoint_GetReportData(endpoint, &reports);
    if (R_FAILED(rc)) return rc;
    rc = usbDsParseReportData(&reports, id, NULL, transferred);
    if (rc == MAKERESULT(Module_Libnx, LibnxError_NotFound)) return 0;
    if (R_FAILED(rc)) return rc;
    *done = true;
    return 0;
}

// Keeps one interrupt OUT read posted; each completed read is one host report.
static Result service_out(void) {
    if (out_pending) {
        bool done;
        u32 transferred;
        Result rc = poll_endpoint(out_endpoint, out_id, &done, &transferred);
        if (R_FAILED(rc) || !done) return rc;
        out_pending = false;
        if (transferred > PRO_REPORT_SIZE) return usb_io_error();
        armDCacheFlush(out_buffer, PRO_REPORT_SIZE);
        if (transferred) host_report(out_buffer, transferred);
    }
    Result rc = usb_clear_event(&out_endpoint->CompletionEvent);
    if (R_FAILED(rc)) return rc;
    rc = usbDsEndpoint_PostBufferAsync(out_endpoint, out_buffer, PRO_REPORT_SIZE, &out_id);
    if (R_FAILED(rc)) return rc;
    out_pending = true;
    return 0;
}

// Queued replies go first; otherwise an input report every 8 ms once streaming.
static Result service_in(void) {
    if (in_pending) {
        bool done;
        u32 transferred;
        Result rc = poll_endpoint(in_endpoint, in_id, &done, &transferred);
        if (R_FAILED(rc) || !done) return rc;
        if (transferred != PRO_REPORT_SIZE) return usb_io_error();
        in_pending = false;
    }
    u8 report[PRO_REPORT_SIZE];
    u64 now = milliseconds();
    mutexLock(&lock);
    bool send = pro_next_reply(&pro, report);
    if (!send && pro.streaming && now - last_input >= PRO_INPUT_INTERVAL_MS) {
        pro_input_report(&pro, report);
        last_input = now;
        send = true;
    }
    mutexUnlock(&lock);
    if (!send) return 0;
    // No writes to this DMA buffer until its matching completion has been consumed.
    Result rc = usb_clear_event(&in_endpoint->CompletionEvent);
    if (R_FAILED(rc)) return rc;
    memcpy(in_buffer, report, PRO_REPORT_SIZE);
    rc = usbDsEndpoint_PostBufferAsync(in_endpoint, in_buffer, PRO_REPORT_SIZE, &in_id);
    if (R_FAILED(rc)) return rc;
    in_pending = true;
    return 0;
}

static Result service(void) {
    UsbState state;
    Result rc = usbDsGetState(&state);
    if (R_FAILED(rc)) return rc;
    if (state == UsbState_Configured) was_configured = true;
    else if (state != UsbState_Suspended && was_configured)
        return usb_io_error(); // A reset or unplug needs a fresh session, unlike suspend.
    if (state == UsbState_Suspended) return 0;
    rc = service_setup();
    if (R_FAILED(rc) || state != UsbState_Configured) return rc;
    rc = service_out();
    return R_FAILED(rc) ? rc : service_in();
}

Result usb_pro_service(void) {
    Result rc = usb_pro_fault();
    return R_FAILED(rc) ? rc : remember_error(service());
}
