#pragma once
#include <switch.h>
#include "pro_protocol.h"

// Pro Controller HID interface on a device opened by usb_device_begin().
Result usb_pro_attach(u8 index, u8 in_address, u8 out_address);
// Forgets state after usb_device_end().
void usb_pro_detach(void);
// One non-blocking iteration: control requests, host reports, replies and the
// 8 ms input stream. Errors latch until detach; run it from one thread only.
Result usb_pro_service(void);
// The functions below are safe to call from another thread than usb_pro_service().
Result usb_pro_fault(void);
void usb_pro_set_input(const PadInput *input);
ProStage usb_pro_stage(void);
u8 usb_pro_player_lights(void);
