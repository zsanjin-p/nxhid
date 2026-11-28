#include "usb_device.h"

static bool begun;

void usb_device_end(void) {
    if (begun) usbDsExit();
    begun = false;
}

Result usb_device_begin(const UsbIdentity *identity) {
    if (begun) return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
    if (hosversionBefore(5, 0, 0)) return MAKERESULT(Module_Libnx, LibnxError_IncompatSysVer);
    Result rc = usbDsInitialize();
    if (R_FAILED(rc)) return rc;
    begun = true;
#define TRY(expr) do { rc = (expr); if (R_FAILED(rc)) goto fail; } while (0)
    TRY(usbDsClearDeviceData());
    u8 language, manufacturer, product, serial = 0;
    const u16 langs[] = {0x0409};
    TRY(usbDsAddUsbLanguageStringDescriptor(&language, langs, 1));
    TRY(usbDsAddUsbStringDescriptor(&manufacturer, identity->manufacturer_name));
    TRY(usbDsAddUsbStringDescriptor(&product, identity->product_name));
    if (identity->serial_name) TRY(usbDsAddUsbStringDescriptor(&serial, identity->serial_name));
    struct usb_device_descriptor device = {
        .bLength = USB_DT_DEVICE_SIZE, .bDescriptorType = USB_DT_DEVICE,
        .bcdUSB = 0x0200, .bMaxPacketSize0 = 64,
        .idVendor = identity->vendor, .idProduct = identity->product,
        .bcdDevice = identity->release, .iManufacturer = manufacturer, .iProduct = product,
        .iSerialNumber = serial, .bNumConfigurations = 1
    };
    TRY(usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Full, &device));
    TRY(usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_High, &device));
    device.bcdUSB = 0x0300;
    device.bMaxPacketSize0 = 9;
    TRY(usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Super, &device));
    const u8 bos[] = {
        5,USB_DT_BOS,22,0,2,
        7,USB_DT_DEVICE_CAPABILITY,2,2,0,0,0,
        10,USB_DT_DEVICE_CAPABILITY,3,0,0x0e,0,1,0,0,0
    };
    TRY(usbDsSetBinaryObjectStore(bos, sizeof(bos)));
#undef TRY
    return 0;
fail:
    usb_device_end();
    return rc;
}

Result usb_device_enable(void) {
    return begun ? usbDsEnable() : MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
}
