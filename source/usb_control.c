#include "usb_control.h"
#include <string.h>

enum { CONTROL_TIMEOUT_NS = 500000000 };

Result usb_io_error(void) { return MAKERESULT(Module_Libnx, LibnxError_IoError); }

Result usb_clear_event(Event *event) {
    Result rc = eventClear(event);
    return rc == KERNELRESULT(InvalidState) ? 0 : rc;
}

Result usb_control_stage(UsbDsInterface *interface, u8 *buffer, bool in, size_t size) {
    Event *event = in ? &interface->CtrlInCompletionEvent : &interface->CtrlOutCompletionEvent;
    Result rc = usb_clear_event(event);
    if (R_FAILED(rc)) return rc;
    u32 id, transferred;
    rc = in ? usbDsInterface_CtrlInPostBufferAsync(interface, buffer, size, &id)
            : usbDsInterface_CtrlOutPostBufferAsync(interface, buffer, size, &id);
    if (R_FAILED(rc)) return rc;
    rc = eventWait(event, CONTROL_TIMEOUT_NS);
    if (R_FAILED(rc)) return rc;
    rc = usb_clear_event(event);
    if (R_FAILED(rc)) return rc;
    UsbDsReportData reports;
    rc = in ? usbDsInterface_GetCtrlInReportData(interface, &reports)
            : usbDsInterface_GetCtrlOutReportData(interface, &reports);
    if (R_FAILED(rc)) return rc;
    rc = usbDsParseReportData(&reports, id, NULL, &transferred);
    if (R_FAILED(rc)) return rc;
    if (!in && size) armDCacheFlush(buffer, size);
    return transferred == size ? 0 : usb_io_error();
}

bool usb_setup_for_other_interface(const struct usb_control_setup *setup, const UsbDsInterface *interface) {
    return (setup->bmRequestType & 0x1F) == 0x01 && setup->wIndex != interface->interface_index;
}

Result usb_control_reply(UsbDsInterface *interface, u8 *buffer, const void *data, size_t size, u16 requested) {
    if (!requested) return usbDsInterface_StallCtrl(interface);
    if (size > requested) size = requested;
    memcpy(buffer, data, size);
    Result rc = usb_control_stage(interface, buffer, true, size);
    return R_FAILED(rc) ? rc : usb_control_stage(interface, buffer, false, 0);
}
