#include "core.h"

void __real_menu(void);
void __real_usb_scan(bool watch_late);

void __wrap_menu(void)
{
    /* Simulate POST adding a second unit to its BIOS Data Area inventory.
       The real QEMU floppy devices still determine the AT CMOS drive types. */
    volatile u8 *equipment = (void *)0x410;
    *equipment = (*equipment & ~0xc0) | 0x41;
    __real_menu();
}

void __wrap_usb_scan(bool watch_late)
{
    __real_usb_scan(watch_late);
    /* QEMU supplies BOT disks. Model the menu result of enumerating one UFI
       reader while retaining the real controller, media and sector reads. */
    for (unsigned i = 0; i < drive_count; i++)
        if (drives[i].kind == USB_DISK && drives[i].blocks == 2880)
            drives[i].kind = USB_FLOPPY;
}
