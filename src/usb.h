#pragma once
#include "core.h"
enum { UHCI = 0, OHCI = 0x10, EHCI = 0x20 };
#define PCI_ID_ZFMICRO_USB 0xa0f80e11u
enum { OUT, IN, SETUP };
enum { LOW, FULL, HIGH };
struct host {
    u32 base, root, pci_id;
    u16 pci;
    u8 type, ports;
    bool ready, trace_scan;
};
struct pipe {
    u8 ep, toggle;
    u16 packet;
};
struct device {
    struct host *h;
    u8 addr, speed, port;
    struct pipe ctrl, in, out, key;
    u8 iface, key_iface;
    bool storage, keyboard, atapi;
    u8 held[6], modifiers;
};
u16 hid_bios_key(u8 usage, u8 modifiers, u8 locks);
struct transfer {
    struct device *d;
    struct pipe *p;
    void *buf;
    unsigned len, token;
    bool periodic;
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
bool hc_init(struct host *);
int hc_port(struct host *, unsigned);
int hc_transfer(struct transfer *);
extern u8 usb11_only;
bool ehci_init(struct host *);
void ehci_stop(struct host *);
int ehci_port(struct host *, unsigned);
int ehci_transfer(struct transfer *);
bool ohci_init(struct host *);
void ohci_stop(struct host *);
u16 ohci_connected_ports(struct host *, bool rescan);
int ohci_port(struct host *, unsigned);
int ohci_transfer(struct transfer *);
bool uhci_init(struct host *);
int uhci_port(struct host *, unsigned);
int uhci_transfer(struct transfer *);
void visit_pci(void (*)(u16, u32));
