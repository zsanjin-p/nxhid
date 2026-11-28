#pragma once
#include <switch.h>

// Standalone keyboard device with the upstream NXHID identity.
Result usb_keyboard_init(void);
void usb_keyboard_exit(void);
// Adds the keyboard as interface `index` with IN endpoint `address` to a device
// opened by usb_device_begin(); detach after usb_device_end() to forget state.
Result usb_keyboard_attach(u8 index, u8 address);
void usb_keyboard_detach(void);
// Call continuously to service enumeration, LEDs and asynchronous idle reports.
// Any tick/write error is latched until exit/init; never reuse pending DMA buffers.
Result usb_keyboard_tick(void);
// Waits for delivery. A neutral report during suspend is deferred until resume.
Result usb_keyboard_write(const uint8_t report[8]);
// True after the initial/resume neutral report completes, while configured.
bool usb_keyboard_ready(void);
uint8_t usb_keyboard_leds(void);
