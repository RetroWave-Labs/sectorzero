#include "usb.h"

enum {
    CONTROL = 0x04,
    COMMAND = 0x08,
    INTERRUPT_STATUS = 0x0c,
    INTERRUPT_ENABLE = 0x10,
    INTERRUPT_DISABLE = 0x14,
    FRAME_NUMBER = 0x3c,
    HUB_DESC_A = 0x48,
    PORT_BASE = 0x54,
    BIOS_OWNS = 1u << 8,
    REMOTE_WAKE_CONNECTED = 1u << 9,
    OWNER_CHANGE = 1u << 30,
    CONNECTED = 1,
    ENABLED = 2,
    RESETTING = 1u << 4,
    RESET_CHANGED = 1u << 20,
};
struct ed {
    volatile u32 control, tail, head, next;
} ALIGN(16);
struct otd {
    volatile u32 flags, start, next, end;
} ALIGN(16);
static struct ed ed;
static struct otd td[2];
struct hcca {
    u32 periodic[32];
    u16 frame, pad;
    volatile u32 done_head;
    u8 reserved[120];
} ALIGN(256);
/* Each active controller writes its own HCCA on every frame. */
static struct hcca areas[8];
static unsigned used;
bool ohci_init(struct host *h)
{
    if (!h->root && used == COUNT(areas))
        return false;
    u32 revision = reg(h, 0);
    if (!revision || revision == ~0u) {
        say("OHCI registers unavailable, revision ");
        hex(revision);
        say("\n");
        return false;
    }
    u32 control = reg(h, CONTROL);
    if (control & BIOS_OWNS) {
        u32 original_enable = reg(h, INTERRUPT_ENABLE);
        wr(h, INTERRUPT_ENABLE, OWNER_CHANGE);
        wr(h, COMMAND, 8);
        if (!reg_wait(h, CONTROL, BIOS_OWNS, 0, 5000)) {
            if (!(original_enable & OWNER_CHANGE))
                wr(h, INTERRUPT_DISABLE, OWNER_CHANGE);
            say("OHCI BIOS ownership timeout\n");
            return false;
        }
    }
    /* An empty controller is parked with PCI bus mastering off between scans. */
    pci_write(h->pci, 4, (pci_read(h->pci, 4) & 0xffff) | 4);
    wr(h, INTERRUPT_DISABLE, ~0u);
    u32 interval = reg(h, 0x34);
    wr(h, CONTROL, control & REMOTE_WAKE_CONNECTED);
    (void)reg(h, CONTROL);
    delay(50);
    wr(h, COMMAND, 1);
    if (!reg_wait(h, COMMAND, 1, 0, 100)) {
        say("OHCI controller reset timeout\n");
        ohci_stop(h);
        return false;
    }
    u32 fi = interval & 0x3fff;
    if (!fi)
        fi = 11999;
    wr(h, 0x34, fi | (((fi - 210) * 6 / 7) << 16) | ((~reg(h, 0x34)) & 0x80000000));
    wr(h, 0x40, fi * 9 / 10);
    if (!h->root)
        h->root = phys(&areas[used++]);
    memset((void *)h->root, 0, sizeof(struct hcca));
    wr(h, 0x18, h->root);
    wr(h, 0x20, 0);
    wr(h, 0x28, 0);
    wr(h, INTERRUPT_STATUS, ~0u);
    wr(h, CONTROL, 0x80 | (control & REMOTE_WAKE_CONNECTED));
    u32 desc = reg(h, HUB_DESC_A);
    h->ports = desc & 255;
    if (!h->ports || h->ports > 15) {
        say("OHCI invalid root hub descriptor ");
        hex(desc);
        say("\n");
        ohci_stop(h);
        return false;
    }
    wr(h, 0x50, 1 << 16);
    for (unsigned p = 0; p < h->ports; p++)
        wr(h, 0x54 + 4 * p, 1 << 8);
    delay(2 * (desc >> 24) + 20);
    return true;
}

void ohci_stop(struct host *h)
{
    /* Even with empty ED lists, an operational HC writes the frame number to
       the HCCA every millisecond. Firmware can reuse that RAM on a warm boot. */
    wr(h, INTERRUPT_DISABLE, ~0u);
    wr(h, CONTROL, reg(h, CONTROL) & REMOTE_WAKE_CONNECTED);
    (void)reg(h, CONTROL);
    pci_write(h->pci, 4, (pci_read(h->pci, 4) & 0xffff) & ~4u);
    wr(h, 0x18, 0);
    wr(h, 0x20, 0);
    wr(h, 0x28, 0);
    h->ready = false;
}
int ohci_port(struct host *h, unsigned p)
{
    unsigned off = PORT_BASE + 4 * p;
    u32 status = reg(h, off);
    if (h->trace_scan) {
        say("OHCI port ");
        hex(p + 1);
        say(" status ");
        hex(status);
        say("\n");
    }
    if (!(status & CONNECTED))
        return -1;
    /* Hardware ends each reset pulse itself. Root ports need a 50 ms reset
       window; a stale PRSC from firmware must not count as its completion. */
    u32 reset_end = deadline(50);
    do {
        if (!reg_wait(h, off, RESETTING, 0, 100))
            goto failed;
        if (!(reg(h, off) & CONNECTED))
            goto failed;
        wr(h, off, RESET_CHANGED);
        wr(h, off, RESETTING);
        delay(10);
        if (!reg_wait(h, off, RESETTING | RESET_CHANGED, RESET_CHANGED, 100))
            goto failed;
    } while (!expired(reset_end));
    wr(h, off, RESET_CHANGED);
    delay(10);
    status = reg(h, off);
    if ((status & (CONNECTED | ENABLED)) != (CONNECTED | ENABLED))
        goto failed;
    return (status & (1 << 9)) ? LOW : FULL;
failed:
    if (h->trace_scan) {
        say("OHCI port reset failed, status ");
        hex(reg(h, off));
        say("\n");
    }
    return -1;
}
int ohci_transfer(struct transfer *t)
{
    struct host *h = t->d->h;
    struct hcca *area = (void *)h->root;
    if (reg(h, 0xc) & 2) {
        area->done_head = 0;
        wr(h, 0xc, 2);
    }
    bool control = t->p->ep == 0;
    unsigned enable = t->periodic ? 4 : control ? 16 : 32;
    memset(&ed, 0, sizeof ed);
    memset(td, 0, sizeof td);
    ed.control =
        t->d->addr | (t->p->ep << 7) | (t->d->speed == LOW ? 1 << 13 : 0) | (t->p->packet << 16);
    ed.head = phys(td);
    ed.tail = phys(td + 1);
    unsigned token = t->token == SETUP ? 0 : t->token == IN ? 2 : 1;
    td->flags = 0xf0000000 | (1 << 18) | (token << 19) | ((2u + t->p->toggle) << 24);
    td->start = t->len ? phys(t->buf) : 0;
    td->end = t->len ? td->start + t->len - 1 : 0;
    td->next = ed.tail;
    bool zfmicro = !t->periodic && h->pci_id == PCI_ID_ZFMICRO_USB;
    if (t->periodic) {
        for (unsigned i = 0; i < 32; i++)
            area->periodic[i] = phys(&ed);
    } else {
        if (zfmicro)
            delay(1);
        wr(h, control ? 0x24 : 0x2c, 0);
        wr(h, control ? 0x20 : 0x28, phys(&ed));
    }
    if (zfmicro)
        delay(1);
    barrier();
    wr(h, 4, reg(h, 4) | enable);
    if (!t->periodic) {
        if (zfmicro)
            delay(1);
        wr(h, 8, control ? 2 : 4);
    }
    u32 end = deadline(t->periodic ? 12 : 1000);
    while ((ed.head & ~15u) != ed.tail && !(ed.head & 1) && !expired(end)) {
    }
    wr(h, 4, reg(h, 4) & ~enable);
    /* Wait for the controller to retire the old list before recycling the TD. */
    u16 frame = reg(h, FRAME_NUMBER);
    end = deadline(5);
    while ((u16)reg(h, FRAME_NUMBER) == frame)
        if (expired(end)) {
            ohci_stop(h);
            if (h->trace_scan)
                say("OHCI frame counter stalled\n");
            return -1;
        }
    unsigned cc = td->flags >> 28;
    if (cc) {
        if (h->trace_scan && !t->periodic) {
            say("OHCI transfer failed, ep ");
            hex(t->p->ep);
            say(" token ");
            hex(t->token);
            say(" cc ");
            hex(cc);
            say("\n");
        }
        return -1;
    }
    return td->start ? t->len - (td->end - td->start + 1) : t->len;
}
