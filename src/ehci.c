#include "usb.h"
#include "debug.h"

enum {
    CMD = 0,
    STATUS = 4,
    INTR = 8,
    FRAME_INDEX = 0x0c,
    CONFIGFLAG = 0x40,
    PORTSC = 0x44,
    PORT_CHANGE_BITS = 0x2a,
    RUN = 1,
    HC_RESET = 2,
    PERIODIC_ENABLE = 0x10,
    ASYNC_ENABLE = 0x20,
    HALTED = 1 << 12,
    HOST_ERROR = 1 << 4,
    BIOS_OWNED = 1 << 16,
    ITC_1MS = 8 << 16,
    END = 1,
    QH_LINK = 2,
    HEAD = 1 << 15,
    TD_HALTED = 0x40,
    TD_ACTIVE = 0x80,
};

struct qtd {
    volatile u32 next, alt, token, page[5], high[5];
} ALIGN(64);
struct qhead {
    volatile u32 link, ep, caps, current, next, alt, token, page[5], high[5];
} ALIGN(128);

/* One transfer runs at a time. Keep separate queues for control, bulk IN and
   bulk OUT so BOT commands can use their existing endpoint across reads. */
struct queue {
    struct qhead qh;
    struct qtd td[2];
};
struct schedule {
    struct qhead head;
    struct queue async[3];
    u8 producer[3];
};
static struct schedule schedules[8];
static unsigned schedule_count;
/* Periodic DMA is disabled and acknowledged before another host can use it. */
static struct qhead periodic_qh;
static struct qtd periodic_td;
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

/* Called only before CPU reset, after all native schedules have been fenced. */
void ehci_release_ports(struct host *h)
{
    wr(h, INTR, 0);
    for (unsigned p = 0; p < h->ports; p++)
        wr(h, PORTSC + 4 * p, PORT_CHANGE_BITS);
    /* Firmware can now enumerate through the USB 1.1 companions. */
    wr(h, CONFIGFLAG, 0);
    (void)reg(h, CONFIGFLAG);
}

static bool init_schedule(struct host *h)
{
    if (!h->root) {
        if (schedule_count == COUNT(schedules))
            return false;
        h->root = phys(&schedules[schedule_count++]);
    }
    struct schedule *s = (void *)h->root;
    memset(s, 0, sizeof *s);
    s->head.ep = HEAD;
    s->head.next = s->head.alt = END;
    s->head.token = TD_HALTED;
    u32 link = phys(&s->head) | QH_LINK;
    for (unsigned i = COUNT(s->async); i-- > 0;) {
        struct qhead *qh = &s->async[i].qh;
        qh->link = link;
        qh->next = qh->alt = END;
        qh->token = TD_HALTED;
        link = phys(qh) | QH_LINK;
    }
    s->head.link = link;
    periodic_qh.link = periodic_qh.next = periodic_qh.alt = END;
    periodic_qh.token = TD_HALTED;
    for (unsigned i = 0; i < COUNT(frames); i++)
        frames[i] = phys(&periodic_qh) | QH_LINK;
    barrier();
    wr(h, 0x14, phys(frames));
    wr(h, 0x18, phys(&s->head));
    return true;
}

static bool claim_legacy(struct host *h, unsigned legacy)
{
    for (unsigned i = 0; legacy && i < 48; i++) {
        if (legacy < 0x40 || legacy > 0xfc || (legacy & 3))
            break;
        u32 hdr = pci_read(h->pci, legacy);
        if ((hdr & 255) != 1) {
            legacy = (hdr >> 8) & 255;
            continue;
        }
        if (legacy == 0xfc)
            break; /* USBLEGCTLSTS would lie outside PCI configuration space. */
        debug_field("EHCI USBLEGSUP ", hdr);
        debug_puts("\n");
        if (hdr & BIOS_OWNED) {
            /* The OS and BIOS semaphores are separate bytes. */
            pci_write8(h->pci, legacy + 3, 1);
            u32 end = deadline(1000);
            while (pci_read(h->pci, legacy) & BIOS_OWNED) {
                if (expired(end)) {
                    debug_puts("EHCI BIOS handoff timed out\n");
                    pci_write(h->pci, legacy + 4, 0);
                    pci_write8(h->pci, legacy + 2, 0);
                    if (pci_read(h->pci, legacy) & BIOS_OWNED) {
                        debug_puts("EHCI BIOS retained ownership\n");
                        return false;
                    }
                    break;
                }
            }
        }
        pci_write(h->pci, legacy + 4, 0);
        return true;
    }
    if (legacy) {
        debug_field("EHCI invalid legacy pointer ", legacy);
        debug_puts("\n");
    }
    return !legacy;
}

static bool init_failed(struct host *h, const char *stage)
{
    (void)stage;
    debug_puts("EHCI init failed: ");
    debug_puts(stage);
    debug_field(" CMD ", reg(h, CMD));
    debug_field(" STS ", reg(h, STATUS));
    debug_field(" CF ", reg(h, CONFIGFLAG));
    debug_puts("\n");
    ehci_stop(h);
    wr(h, CONFIGFLAG, 0);
    (void)reg(h, CONFIGFLAG);
    return false;
}

bool ehci_init(struct host *h)
{
    /* h->base holds the operational registers after the first initialization. */
    u32 cap = pci_read(h->pci, 0x10) & ~15u;
    h->reset_on_reboot = false;
    h->base = cap;
    h->ports = reg(h, 4) & 15;
    unsigned legacy = (reg(h, 8) >> 8) & 255;
    if (!claim_legacy(h, legacy))
        return false;
    h->base = cap + (reg(h, 0) & 255);
    h->reset_on_reboot = true;
    wr(h, INTR, 0);
    wr(h, CMD, reg(h, CMD) & ~RUN);
    if (!reg_wait(h, STATUS, HALTED, HALTED, 100))
        return init_failed(h, "halt");
    wr(h, CMD, ITC_1MS | HC_RESET);
    if (!reg_wait(h, CMD, HC_RESET, 0, 250))
        return init_failed(h, "reset");
    wr(h, INTR, 0);
    if (usb11_only) {
        wr(h, CONFIGFLAG, 0); /* CONFIGFLAG routes all switchable ports to the companions. */
        bool released = (reg(h, CONFIGFLAG) & 1) == 0;
        ehci_stop(h);
        return released;
    }
    pci_write(h->pci, 4, (pci_read(h->pci, 4) & 0xffffu) | 6);
    if (*(volatile u32 *)(cap + 8) & 1)
        wr(h, 0x10, 0);
    if (!init_schedule(h))
        return init_failed(h, "allocate schedule");
    wr(h, STATUS, 0x3f); /* clear inherited write-one-to-clear events */
    /* An interrupt threshold of zero is reserved, even with USBINTR masked. */
    wr(h, CMD, ITC_1MS | RUN);
    wr(h, CONFIGFLAG, 1);
    if (!(reg(h, CONFIGFLAG) & 1))
        return init_failed(h, "port routing");
    if (!reg_wait(h, STATUS, HALTED, 0, 100))
        return init_failed(h, "run");
    wr(h, CMD, ITC_1MS | RUN | ASYNC_ENABLE);
    if (!reg_wait(h, STATUS, ASYNC_ENABLE << 10, ASYNC_ENABLE << 10, 100))
        return init_failed(h, "async schedule");
    for (unsigned p = 0; p < h->ports; p++)
        wr(h, PORTSC + 4 * p, reg(h, PORTSC + 4 * p) | 0x1000);
    delay(25);
    return true;
}
int ehci_port(struct host *h, unsigned p)
{
    unsigned off = PORTSC + 4 * p;
    u32 v = reg(h, off);
    if (trace_usb_scan) {
        debug_field("EHCI port ", p + 1);
        debug_field(" status ", v);
        say("\n");
    }
    if (!(v & 0x2001))
        h->watch_ports |= 1u << p;
    if (!(v & 1) || (v & 0x2000))
        return -1;
    if ((v & 0xc00) != 0x400) {
        wr(h, off, (v & ~0x2e) | 0x100);
        delay(55);
        wr(h, off, reg(h, off) & ~0x12e);
        if (!reg_wait(h, off, 0x100, 0, 100)) {
            h->watch_ports |= 1u << p;
            return -1;
        }
        delay(10);
        if (reg(h, off) & 4)
            return HIGH;
    }
    wr(h, off, (reg(h, off) & ~0x2a) | 0x2000);
    return -1;
}
/* Reading PORTSC does not acknowledge changes or disturb a companion. */
u16 ehci_watch_sample(struct host *h)
{
    u16 connected = 0;
    for (unsigned p = 0; p < h->ports; p++) {
        u16 bit = 1u << p;
        if ((h->watch_ports & bit) && (reg(h, PORTSC + 4 * p) & 0x2001) == 1)
            connected |= bit;
    }
    return connected;
}

/* Wait for ownership before rewriting an endpoint or recycling an in-flight
   descriptor after timeout. On failure, fence the controller's DMA. */
static bool set_schedule(struct host *h, u32 enable, bool on)
{
    u32 cmd = reg(h, CMD);
    if (cmd & RUN) {
        wr(h, CMD, on ? cmd | enable : cmd & ~enable);
        u32 mask = enable << 10;
        if (reg_wait(h, STATUS, mask, on ? mask : 0, 100) && !(reg(h, STATUS) & (HALTED | HOST_ERROR)))
            return true;
    }
    ehci_stop(h);
    return false;
}

static bool configure_async(struct host *h, unsigned index, u32 endpoint, u32 caps)
{
    struct schedule *s = (void *)h->root;
    struct queue *q = &s->async[index];
    if (!set_schedule(h, ASYNC_ENABLE, false))
        return false;
    s->producer[index] = 0;
    /* The horizontal link remains part of the controller's permanent ring. */
    q->qh.ep = endpoint;
    q->qh.caps = caps;
    q->qh.current = 0;
    q->qh.next = phys(q->td);
    q->qh.alt = END;
    q->qh.token = 0;
    for (unsigned i = 0; i < COUNT(q->td); i++) {
        q->td[i].token = 0;
        q->td[i].next = q->td[i].alt = phys(&q->td[i ^ 1]);
    }
    barrier();
    return set_schedule(h, ASYNC_ENABLE, true);
}

int ehci_transfer(struct transfer *t)
{
    struct host *h = t->d->h;
    struct schedule *s = (void *)h->root;
    unsigned index = t->p->ep == 0 ? 0 : t->token == IN ? 1 : 2;
    struct queue *q = &s->async[index];
    struct qhead *qh = t->periodic ? &periodic_qh : &q->qh;
    struct qtd *td = t->periodic ? &periodic_td : &q->td[s->producer[index]];
    u32 addr = phys(t->buf);
    unsigned offset = addr & 4095;
    if (t->len > 5 * 4096u - offset)
        return -1;
    u32 endpoint = t->d->addr | (t->p->ep << 8) | (1 << 14) | ((u32)t->p->packet << 16);
    u32 caps = 1u << 30;
    struct device *translator = NULL;
    if (t->d->speed == HIGH) {
        endpoint |= 2 << 12;
    } else {
        /* The first high-speed upstream hub translates every transaction on
           this full/low-speed branch. Its port is required even at address 0. */
        struct device *child = t->d;
        while (child->parent && child->parent->speed != HIGH)
            child = child->parent;
        if (!child->parent)
            return -1;
        translator = child->parent;
        caps |= ((u32)child->hub_port << 23) | (translator->addr << 16);
        if (t->d->speed == LOW)
            endpoint |= 1 << 12;
        if (!t->p->ep)
            endpoint |= 1 << 27; /* split control endpoint */
        if (t->periodic)
            caps |= 0x1c << 8; /* start in microframe 0, complete in 2..4 */
    }
#ifdef SECTORZERO_FULL_TRACE
    u16 first_frame = reg(h, FRAME_INDEX);
#endif
    if (!(reg(h, CMD) & RUN) || (reg(h, STATUS) & HOST_ERROR)) {
        trace_ehci("HALT", t, td->token, true, first_frame, qh->token);
        ehci_stop(h);
        return -1;
    }
    if (t->periodic) {
        memset(qh, 0, sizeof *qh);
        qh->link = qh->alt = END;
        qh->ep = endpoint;
        qh->caps = caps | 1;
        qh->next = phys(td);
        td->next = td->alt = END;
    } else {
        endpoint |= 4u << 28; /* The reclamation head is a separate, halted QH. */
        if (qh->ep != endpoint || qh->caps != caps || (qh->token & TD_HALTED)) {
            if (!configure_async(h, index, endpoint, caps))
                return -1;
            td = &q->td[0];
        }
    }

    /* The successor is already linked and inactive. Publish Active last so
       the HC can revisit this queue without seeing partially written pages. */
    td->page[0] = t->len ? addr : 0;
    for (unsigned i = 1; i < COUNT(td->page); i++)
        td->page[i] = offset + t->len > 4096 * i ? addr - offset + 4096 * i : 0;
    barrier();
    td->token = ((u32)t->p->toggle << 31) | (t->len << 16) | (1 << 15) | (3 << 10) | (t->token << 8) | TD_ACTIVE;
    barrier();
    if (t->periodic && !set_schedule(h, PERIODIC_ENABLE, true))
        return -1;
    trace_ehci("WAIT", t, td->token, false, first_frame, qh->token);
    u32 end = deadline(t->timeout_ms);
    while ((td->token & TD_ACTIVE) && !expired(end)) {
    }
    u32 token = td->token;
    if (reg(h, STATUS) & (HALTED | HOST_ERROR)) {
        trace_ehci("HALT", t, token, true, first_frame, qh->token);
        ehci_stop(h);
        return -1;
    }
    if (t->periodic) {
        if (!set_schedule(h, PERIODIC_ENABLE, false))
            return -1;
        /* A report can arrive before the last scheduled microframe finishes. */
        u32 final = td->token;
        if ((token & 0xfc) || ((token >> 16) & 0x7fff) > t->len)
            trace_hid_result(!(final & (0xfc | (0x7fff << 16))), final & 0x7c);
        token = final;
    }
    unsigned left = (token >> 16) & 0x7fff;
    bool failed = (token & 0xfc) || left > t->len;
    trace_ehci(failed ? "ERROR" : "DONE", t, token, failed, first_frame, qh->token);
    if (!t->periodic) {
        if (failed) {
            if (!configure_async(h, index, endpoint, caps))
                return -1;
        } else
            s->producer[index] ^= 1;
    }
    barrier();
    if ((token & 0xfc) == TD_HALTED && (token & (3 << 10)) && left <= t->len) {
        t->actual = t->len - left;
        return USB_STALL;
    }
    if (failed && translator && !t->periodic)
        usb_clear_tt(translator, t);
    return failed ? -1 : (int)(t->len - left);
}
