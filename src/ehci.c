#include "usb.h"
#include "disktrace.h"

enum {
    CMD = 0, STATUS = 4, FRAME_INDEX = 0x0c,
    RUN = 1, HC_RESET = 2, PERIODIC_ENABLE = 0x10, ASYNC_ENABLE = 0x20,
    HALTED = 1 << 12, ITC_1MS = 8 << 16,
};

struct qtd {
    volatile u32 next, alt, token, page[5];
} ALIGN(32);
struct qhead {
    volatile u32 link, ep, caps, current, next, alt, token, page[5];
} ALIGN(64);
static struct qhead qh;
static struct qtd td;
static u32 frames[1024] ALIGN(4096);

void ehci_stop(struct host *h)
{
    wr(h, CMD, reg(h, CMD) & ~RUN);
    reg_wait(h, STATUS, HALTED, HALTED, 100);
    /* Fence DMA even if the controller fails to acknowledge the halt. */
    pci_write(h->pci, 4, (pci_read(h->pci, 4) & 0xffffu) & ~4u);
    (void)pci_read(h->pci, 4);
    h->ready = false;
}

bool ehci_init(struct host *h)
{
    /* h->base holds the operational registers after the first initialization. */
    u32 cap = pci_read(h->pci, 0x10) & ~15u;
    h->base = cap;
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
    wr(h, CMD, reg(h, CMD) & ~RUN);
    if (!reg_wait(h, STATUS, HALTED, HALTED, 100))
        return false;
    wr(h, CMD, ITC_1MS | HC_RESET);
    if (!reg_wait(h, CMD, HC_RESET, 0, 100))
        return false;
    wr(h, 8, 0);
    if (usb11_only) {
        wr(h, 0x40, 0); /* CONFIGFLAG routes all switchable ports to the companions. */
        bool released = (reg(h, 0x40) & 1) == 0;
        ehci_stop(h);
        return released;
    }
    pci_write(h->pci, 4, (pci_read(h->pci, 4) & 0xffffu) | 6);
    if (*(volatile u32 *)(cap + 8) & 1)
        wr(h, 0x10, 0);
    wr(h, STATUS, 0x3f); /* clear inherited write-one-to-clear events */
    /* An interrupt threshold of zero is reserved, even with USBINTR masked. */
    wr(h, CMD, ITC_1MS | RUN);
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
    unsigned sched = t->periodic ? PERIODIC_ENABLE : ASYNC_ENABLE;
    unsigned active = sched << 10;
#ifdef DISK_TRACE
    u16 first_frame = reg(h, FRAME_INDEX);
#endif
    if (!(reg(h, CMD) & RUN)) {
        trace_ehci("HALT", t, td.token, true, first_frame, qh.token);
        ehci_stop(h);
        return -1;
    }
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
    wr(h, CMD, reg(h, CMD) | sched);
    trace_ehci("START", t, td.token, false, first_frame, qh.token);
    /* EHCI 4.8 requires matching enable/status before changing enable again. */
    if (!reg_wait(h, STATUS, active, active, 100)) {
        trace_ehci("START", t, td.token, true, first_frame, qh.token);
        ehci_stop(h);
        return -1;
    }
    trace_ehci("WAIT", t, td.token, false, first_frame, qh.token);
    u32 end = deadline(t->periodic ? 12 : 1000);
    while ((td.token & 0x80) && !expired(end)) {
    }
    if ((td.token & 0x80) && !(reg(h, CMD) & RUN)) {
        trace_ehci("HALT", t, td.token, true, first_frame, qh.token);
        ehci_stop(h);
        return -1;
    }
    trace_ehci("STOP", t, td.token, (td.token & 0xfc) != 0, first_frame, qh.token);
    wr(h, CMD, reg(h, CMD) & ~sched);
    if (!reg_wait(h, STATUS, active, 0, 100)) {
        trace_ehci("STUCK", t, td.token, true, first_frame, qh.token);
        ehci_stop(h);
        return -1;
    }
    if (td.token & 0xfc) {
        trace_ehci("ERROR", t, td.token, true, first_frame, qh.token);
        return -1;
    }
    trace_ehci("DONE", t, td.token, false, first_frame, qh.token);
    return t->len - ((td.token >> 16) & 0x7fff);
}
