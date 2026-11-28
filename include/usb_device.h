#pragma once
#include <switch.h>

typedef struct {
    u16 vendor, product, release;
    const char *manufacturer_name, *product_name, *serial_name; // serial_name may be NULL
} UsbIdentity;

// Opens usb:ds and describes the device. Interfaces attach between begin and enable.
Result usb_device_begin(const UsbIdentity *identity);
Result usb_device_enable(void);
// Cancels every transfer before buffers can be reused; idempotent.
void usb_device_end(void);
