#include "usb.h"
#include "disktrace.h"
struct qtd {
    volatile u32 next, alt, token, page[5];
} ALIGN(32);
struct qhead {
    volatile u32 link, ep, caps, current, next, alt, token, page[5];
} ALIGN(64);
static struct qhead qh;
static struct qtd td;
static u32 frames[1024] ALIGN(4096);

bool ehci_init(struct host *h)
{
    u32 cap = h->base;
    h->ports = reg(h, 4) & 15;
    unsigned legacy = (reg(h, 8) >> 8) & 255;
    for (unsigned i = 0; legacy >= 0x40 && i < 32; i++) {
        u32 hdr = pci_read(h->pci, legacy);
        if ((hdr & 255) == 1) {
            pci_write(h->pci, legacy, hdr | (1u << 24));
            u32 end = deadline(1000);
            while (pci_read(h->pci, legacy) & (1u << 16))
                if (expired(end))
                    return false;
            pci_write(h->pci, legacy + 4, 0);
            break;
        }
        legacy = (hdr >> 8) & 255;
    }
    h->base = cap + (reg(h, 0) & 255);
    wr(h, 0, 0);
    if (!reg_wait(h, 4, 1 << 12, 1 << 12, 100))
        return false;
    wr(h, 0, 2);
    if (!reg_wait(h, 0, 2, 0, 100))
        return false;
    wr(h, 8, 0);
    if (*(volatile u32 *)(cap + 8) & 1)
        wr(h, 0x10, 0);
    wr(h, 0, 1);
    wr(h, 0x40, 1);
    for (unsigned p = 0; p < h->ports; p++)
        wr(h, 0x44 + 4 * p, reg(h, 0x44 + 4 * p) | 0x1000);
    delay(25);
    return true;
}
int ehci_port(struct host *h, unsigned p)
{
    unsigned off = 0x44 + 4 * p;
    u32 v = reg(h, off);
    if (!(v & 1) || (v & 0x2000))
        return -1;
    if ((v & 0xc00) != 0x400) {
        wr(h, off, (v & ~0x2e) | 0x100);
        delay(55);
        wr(h, off, reg(h, off) & ~0x12e);
        if (!reg_wait(h, off, 0x100, 0, 100))
            return -1;
        delay(10);
        if (reg(h, off) & 4)
            return HIGH;
    }
    wr(h, off, (reg(h, off) & ~0x2a) | 0x2000);
    return -1;
}
int ehci_transfer(struct transfer *t)
{
    struct host *h = t->d->h;
    unsigned sched = t->periodic ? 0x10 : 0x20;
    memset(&qh, 0, sizeof qh);
    memset(&td, 0, sizeof td);
    td.next = td.alt = 1;
    td.token = ((u32)t->p->toggle << 31) | (t->len << 16) | (3 << 10) | (t->token << 8) | 0x80;
    td.page[0] = phys(t->buf);
    for (unsigned i = 1; i < 5; i++)
        td.page[i] = (td.page[0] & ~4095u) + 4096 * i;
    qh.link = t->periodic ? 1 : phys(&qh) | 2;
    qh.ep = t->d->addr | (t->p->ep << 8) | (2 << 12) | (1 << 14) | (t->p->packet << 16);
    if (!t->periodic)
        qh.ep |= (1 << 15) | (4u << 28); /* reclamation head, NAK reload */
    qh.caps = (1u << 30) | (t->periodic ? 1 : 0);
    qh.next = phys(&td);
    qh.alt = 1;
    if (t->periodic) {
        for (unsigned i = 0; i < COUNT(frames); i++)
            frames[i] = phys(&qh) | 2;
        wr(h, 0x14, phys(frames));
    } else
        wr(h, 0x18, phys(&qh));
    barrier();
    wr(h, 0, reg(h, 0) | sched);
    trace_ehci("WAIT", t, td.token, false);
    u32 end = deadline(t->periodic ? 12 : 1000);
    while ((td.token & 0x80) && !expired(end)) {
    }
    trace_ehci("STOP", t, td.token, (td.token & 0xfc) != 0);
    wr(h, 0, reg(h, 0) & ~sched);
    if (!reg_wait(h, 4, sched << 10, 0, 100)) {
        trace_ehci("STUCK", t, td.token, true);
        wr(h, 0, 0);
        h->ready = false;
        return -1;
    }
    if (td.token & 0xfc) {
        trace_ehci("ERROR", t, td.token, true);
        return -1;
    }
    trace_ehci("DONE", t, td.token, false);
    return t->len - ((td.token >> 16) & 0x7fff);
}
