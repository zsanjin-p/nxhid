#pragma once
#include <switch.h>

// usb:ds helpers shared by the HID interfaces. Buffers must be page aligned.
Result usb_io_error(void);
// Resetting an event that is not signaled fails with InvalidState; that is not a fault.
Result usb_clear_event(Event *event);
// One bounded control data or status stage on `interface` through `buffer`.
Result usb_control_stage(UsbDsInterface *interface, u8 *buffer, bool in, size_t size);
// An interface request carrying another interface's number. Should usb:ds signal
// every interface of a composite device, the others must leave it unanswered
// rather than stall what its owner answers.
bool usb_setup_for_other_interface(const struct usb_control_setup *setup, const UsbDsInterface *interface);
// IN data stage of at most `requested` bytes, then the status stage; stalls when nothing was requested.
Result usb_control_reply(UsbDsInterface *interface, u8 *buffer, const void *data, size_t size, u16 requested);
