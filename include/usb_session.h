#pragma once
#include <switch.h>
#include "pad.h"
#include "pro_protocol.h"

typedef enum { USB_MODE_KVM, USB_MODE_KEYBOARD, USB_MODE_CONTROLLER, USB_MODE_COUNT } UsbMode;

const char *usb_mode_name(UsbMode mode);
// Opens the device for `mode`; the Pro interface is serviced on its own thread.
Result usb_session_init(UsbMode mode);
void usb_session_exit(void);
// Call continuously; returns the first latched fault of any interface.
Result usb_session_tick(void);
// Configured by the host with at least one usable interface.
bool usb_session_ready(void);
bool usb_session_has_keyboard(void);
bool usb_session_has_pad(void);
// Keyboard driver bound and idle: writes would be delivered. A host that never
// binds the keyboard must not cost the controller its session.
bool usb_session_keyboard_ready(void);
Result usb_session_keyboard_write(const u8 report[8]);
u8 usb_session_leds(void);
void usb_session_pad_write(const PadInput *input);
ProStage usb_session_pad_stage(void);
u8 usb_session_player_lights(void);
