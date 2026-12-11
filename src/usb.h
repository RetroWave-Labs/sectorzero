#pragma once
#include "core.h"
enum { UHCI = 0, OHCI = 0x10, EHCI = 0x20 };
#define PCI_ID_ZFMICRO_USB 0xa0f80e11u
enum { MAX_USB_HOSTS = 8, UHCI_KEY_REPORTS = 8, UHCI_WORK_TDS = 128 };
enum { USB_STALL = -2 };
enum { OUT, IN, SETUP };
enum { LOW, FULL, HIGH };
struct host {
    u32 base, root, pci_id;
    u16 pci;
    u16 watch_ports, last_connected; /* EHCI ports eligible for a late retry */
    u8 type, ports;
    bool ready, enum_blocked;
    /* EHCI/UHCI registers remain ours even if the host was stopped at handoff. */
    bool reset_on_reboot;
};
struct pipe {
    u8 ep, toggle;
    u16 packet;
};
struct device {
    struct host *h;
    struct device *parent;          /* upstream hub; port remains the zero-based root port */
    u8 addr, speed, port, hub_port; /* hub_port is one-based, as on the wire */
    struct pipe ctrl, in, out, key, cbi_status;
    u8 iface, key_iface;
    bool storage, keyboard, atapi, hub, needs_reset;
    u8 key_queue; /* one-based UHCI queue, zero for synchronous polling */
    u8 held[6], modifiers;
    char storage_name[ISO_VOLUME_ID_BYTES + 1]; /* SCSI vendor/product or ISO volume ID */
};
u16 hid_bios_key(u8 usage, u8 modifiers, u8 locks);
struct transfer {
    struct device *d;
    struct pipe *p;
    void *buf;
    unsigned len, token, timeout_ms;
    bool periodic;
    unsigned actual; /* Bytes received before a STALL. */
};
static inline u32 reg(struct host *h, unsigned off)
{
    return *(volatile u32 *)(h->base + off);
}
static inline void wr(struct host *h, unsigned off, u32 v)
{
    *(volatile u32 *)(h->base + off) = v;
}
bool reg_wait(struct host *, unsigned off, u32 mask, u32 value, unsigned ms);
extern u8 usb11_only;
bool ehci_init(struct host *);
void ehci_stop(struct host *);
void ehci_release_ports(struct host *);
int ehci_port(struct host *, unsigned);
u16 ehci_watch_sample(struct host *);
int ehci_transfer(struct transfer *);
void usb_clear_tt(struct device *hub, const struct transfer *);
bool ohci_init(struct host *);
void ohci_stop(struct host *);
void ohci_idle(struct host *);
u16 ohci_connected_ports(struct host *, bool rescan);
int ohci_port(struct host *, unsigned);
int ohci_transfer(struct transfer *);
bool uhci_init(struct host *);
void uhci_reset_for_reboot(struct host *);
bool uhci_start_keyboard(struct device *, unsigned interval);
int uhci_keyboard_report(struct device *, u8 report[8]);
void uhci_forget_keyboards(struct host *);
int uhci_port(struct host *, unsigned);
int uhci_transfer(struct transfer *);
void visit_pci(void (*)(u16, u32));
