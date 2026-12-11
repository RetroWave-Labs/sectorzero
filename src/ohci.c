#include "usb.h"
#include "debug.h"

enum {
    CONTROL = 0x04,
    COMMAND = 0x08,
    INTERRUPT_STATUS = 0x0c,
    INTERRUPT_ENABLE = 0x10,
    INTERRUPT_DISABLE = 0x14,
    HCCA = 0x18,
    CONTROL_HEAD = 0x20,
    CONTROL_CURRENT = 0x24,
    BULK_HEAD = 0x28,
    BULK_CURRENT = 0x2c,
    FRAME_INTERVAL = 0x34,
    FRAME_NUMBER = 0x3c,
    PERIODIC_START = 0x40,
    HUB_DESC_A = 0x48,
    HUB_STATUS = 0x50,
    PORT_BASE = 0x54,
    BIOS_OWNS = 1u << 8,
    REMOTE_WAKE_CONNECTED = 1u << 9,
    OWNER_CHANGE = 1u << 30,
    CONNECTED = 1,
    ENABLED = 2,
    RESETTING = 1u << 4,
    CONNECT_CHANGED = 1u << 16,
    RESET_CHANGED = 1u << 20,
    MAX_PORTS = 15,
    POLL_MS = 25,
    STABLE_MS = 100,
    ATTACH_WINDOW_MS = 2000,
    PERIODIC_LIST = 4,
    CONTROL_LIST = 16,
    BULK_LIST = 32,
    STATE_MASK = 0xc0,
    RESUME = 0x40,
    OPERATIONAL = 0x80,
    SUSPEND = 0xc0,
};
struct ed {
    volatile u32 control, tail, head, next;
} ALIGN(16);
struct otd {
    volatile u32 flags, start, next, end;
} ALIGN(16);
struct queue {
    struct ed ed;
    struct otd td[2];
};
struct hcca {
    u32 periodic[32];
    volatile u16 frame;
    u16 pad;
    volatile u32 done_head;
    u8 reserved[120];
} ALIGN(256);
struct schedule {
    struct hcca area;
    struct queue control, bulk, periodic;
    bool assigned;
};
static struct schedule schedules[8] ALIGN(4096);

/* A controller can hardwire more than eight low bits of HcHCCA to zero.
   Only try addresses while it is stopped, before it may write a frame. */
static bool set_schedule_address(struct host *h)
{
    if (h->root) {
        wr(h, HCCA, h->root);
        return reg(h, HCCA) == h->root;
    }
    for (unsigned i = 0; i < COUNT(schedules); i++) {
        if (schedules[i].assigned)
            continue;
        u32 addr = phys(&schedules[i]);
        wr(h, HCCA, addr);
        if (reg(h, HCCA) == addr) {
            h->root = addr;
            return true;
        }
    }
    return false;
}

static void empty_queue(struct queue *q)
{
    q->ed.head = q->ed.tail = phys(q->td);
}

static bool start_schedule(struct host *h, u32 wake, u32 fi)
{
    /* HCR leaves the HC suspended. Some chips need an explicit USBReset
       after HCR before writes to the frame timing registers take effect. */
    for (unsigned attempt = 0; attempt < 2; attempt++) {
        wr(h, COMMAND, 1);
        if (!reg_wait(h, COMMAND, 1, 0, 100)) {
            debug_puts("OHCI controller reset timeout\n");
            return false;
        }
        if (attempt) {
            wr(h, CONTROL, wake);
            (void)reg(h, CONTROL);
            delay(50);
        }
        if (!set_schedule_address(h)) {
            debug_puts("OHCI HCCA address rejected\n");
            return false;
        }
        struct schedule *s = (void *)h->root;
        memset(s, 0, sizeof *s);
        s->assigned = true;
        empty_queue(&s->control);
        empty_queue(&s->bulk);
        empty_queue(&s->periodic);
        for (unsigned i = 0; i < COUNT(s->area.periodic); i++)
            s->area.periodic[i] = phys(&s->periodic.ed);
        barrier();
        wr(h, CONTROL_HEAD, phys(&s->control.ed));
        wr(h, BULK_HEAD, phys(&s->bulk.ed));
        u32 timing = fi | (((fi - 210) * 6 / 7) << 16);
        wr(h, FRAME_INTERVAL, timing | ((~reg(h, FRAME_INTERVAL)) & 0x80000000u));
        wr(h, PERIODIC_START, fi * 9 / 10);
        if ((reg(h, FRAME_INTERVAL) & 0x7fff3fff) == timing && reg(h, PERIODIC_START) == fi * 9 / 10 &&
            reg(h, CONTROL_HEAD) == phys(&s->control.ed) && reg(h, BULK_HEAD) == phys(&s->bulk.ed)) {
            wr(h, INTERRUPT_STATUS, ~0u);
            pci_write(h->pci, 4, (pci_read(h->pci, 4) & 0xffff) | 4);
            wr(h, CONTROL, OPERATIONAL | CONTROL_LIST | BULK_LIST | wake);
            return true;
        }
    }
    debug_field("OHCI schedule rejected, interval ", reg(h, FRAME_INTERVAL));
    debug_field(" periodic ", reg(h, PERIODIC_START));
    debug_field("\nOHCI control head ", reg(h, CONTROL_HEAD));
    debug_field(" bulk head ", reg(h, BULK_HEAD));
    debug_puts("\n");
    return false;
}

bool ohci_init(struct host *h)
{
    u32 revision = reg(h, 0);
    if (!revision || revision == ~0u) {
        debug_field("OHCI registers unavailable, revision ", revision);
        debug_puts("\n");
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
            debug_puts("OHCI BIOS ownership timeout\n");
            return false;
        }
    }
    control = reg(h, CONTROL);
    u32 wake = control & REMOTE_WAKE_CONNECTED;
    u32 state = control & STATE_MASK;
    if (trace_usb_scan) {
        u32 desc = reg(h, HUB_DESC_A), attached = 0;
        for (unsigned p = 0; p < (desc & 255) && p < MAX_PORTS; p++)
            if (reg(h, PORT_BASE + 4 * p) & CONNECTED)
                attached |= 1u << p;
        debug_field("OHCI entry ctl ", control);
        debug_field(" attached ", attached);
        debug_field(" hubdesc ", desc);
        debug_puts("\n");
    }
    wr(h, INTERRUPT_DISABLE, ~0u);
    u32 fi = reg(h, FRAME_INTERVAL) & 0x3fff;
    if (fi <= 210)
        fi = 11999;
    /* HCR rebuilds the schedule. Only hold bus reset if we found the bus
       already in reset. Preserve an operational bus at firmware takeover. */
    if (state == SUSPEND || state == RESUME) {
        if (state == SUSPEND) {
            delay(5);
            wr(h, CONTROL, wake | RESUME);
            (void)reg(h, CONTROL);
        }
        delay(25);
    } else if (!state) {
        delay(50);
    }
    if (!start_schedule(h, wake, fi)) {
        ohci_stop(h);
        return false;
    }
    u32 desc = reg(h, HUB_DESC_A);
    h->ports = desc & 255;
    if (!h->ports || h->ports > MAX_PORTS) {
        debug_field("OHCI invalid root hub descriptor ", desc);
        debug_puts("\n");
        ohci_stop(h);
        return false;
    }
    wr(h, HUB_STATUS, 1 << 16);
    for (unsigned p = 0; p < h->ports; p++) {
        unsigned off = PORT_BASE + 4 * p;
        /* A firmware-enabled port may still answer at an old USB address. */
        if (reg(h, off) & ENABLED)
            wr(h, off, 1);
        wr(h, off, 1 << 8);
    }
    u16 frame = reg(h, FRAME_NUMBER);
    delay(2 * (desc >> 24) + 20);
    if ((reg(h, CONTROL) & STATE_MASK) != OPERATIONAL || (u16)reg(h, FRAME_NUMBER) == frame) {
        debug_field("OHCI failed to start frames, ctl ", reg(h, CONTROL));
        debug_puts("\n");
        ohci_stop(h);
        return false;
    }
    return true;
}

static void quiesce(struct host *h, u32 state)
{
    /* Even with empty ED lists, an operational HC writes the frame number to
       the HCCA every millisecond. Firmware can reuse that RAM on a warm boot. */
    wr(h, INTERRUPT_DISABLE, ~0u);
    wr(h, CONTROL, (reg(h, CONTROL) & REMOTE_WAKE_CONNECTED) | state);
    (void)reg(h, CONTROL);
    pci_write(h->pci, 4, (pci_read(h->pci, 4) & 0xffff) & ~4u);
    wr(h, HCCA, 0);
    wr(h, CONTROL_HEAD, 0);
    wr(h, BULK_HEAD, 0);
    h->ready = false;
}

void ohci_stop(struct host *h)
{
    quiesce(h, 0);
}

void ohci_idle(struct host *h)
{
    /* No frames or DMA in suspend. Devices can attach between scans without
       spending the whole time at the menu under USB reset signaling. */
    quiesce(h, SUSPEND);
}

u16 ohci_connected_ports(struct host *h, bool rescan)
{
    u8 stable_samples[MAX_PORTS] = {0};
    u16 all = (1u << h->ports) - 1;
    u16 previous = 0, initial = 0, seen = 0, changes = 0, stable;
    bool first = true;
    bool watch_empty = rescan || h->pci_id == PCI_ID_ZFMICRO_USB;
    if (trace_usb_scan)
        debug_puts("OHCI watching root ports\n");
    struct schedule *s = (void *)h->root;
    u16 first_frame = trace_usb_scan ? reg(h, FRAME_NUMBER) : 0;
    u16 first_dma = trace_usb_scan ? s->area.frame : 0;
    u32 end = deadline(ATTACH_WINDOW_MS);
    do {
        u16 connected = 0, changed = 0;
        stable = 0;
        for (unsigned p = 0; p < h->ports; p++) {
            unsigned off = PORT_BASE + 4 * p;
            u32 status = reg(h, off);
            u16 bit = 1u << p;
            if (status & CONNECT_CHANGED) {
                changed |= bit;
                wr(h, off, CONNECT_CHANGED);
            }
            if (status & CONNECTED)
                connected |= bit;
            if (!(connected & bit) || !(previous & bit) || (changed & bit))
                stable_samples[p] = 0;
            else if (stable_samples[p] < STABLE_MS / POLL_MS)
                stable_samples[p]++;
            if (stable_samples[p] == STABLE_MS / POLL_MS)
                stable |= bit;
        }
        if (first) {
            initial = connected;
            first = false;
        } else {
            /* The first sample may carry a latched event from before this scan. */
            changes |= changed | (previous ^ connected);
        }
        seen |= connected;
        previous = connected;
        if (stable == all || (!watch_empty && stable && stable == connected) || expired(end))
            break;
        delay(POLL_MS);
    } while (true);
    if (trace_usb_scan) {
        u16 frames = (u16)reg(h, FRAME_NUMBER) - first_frame;
        u16 dma_frames = s->area.frame - first_dma;
        debug_field("OHCI attach first ", initial);
        debug_field(" seen ", seen);
        debug_field(" change ", changes);
        debug_field(" stable ", stable);
        debug_puts("\n");
        if (!seen) {
            debug_field("OHCI empty frames ", frames);
            debug_field(" DMA frames ", dma_frames);
            debug_field(" ctl ", reg(h, CONTROL));
            debug_field(" hub ", reg(h, HUB_STATUS));
            debug_puts("\n");
        }
        for (unsigned p = 0; p < h->ports; p++) {
            debug_field("OHCI port ", p + 1);
            debug_field(" status ", reg(h, PORT_BASE + 4 * p));
            debug_puts("\n");
        }
    }
    return stable;
}

int ohci_port(struct host *h, unsigned p)
{
    unsigned off = PORT_BASE + 4 * p;
    u32 status = reg(h, off);
    if (!(status & CONNECTED) || (status & CONNECT_CHANGED))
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
    if (trace_usb_scan) {
        debug_field("OHCI port reset failed, status ", reg(h, off));
        debug_puts("\n");
    }
    return -1;
}
struct queue_trace {
    u32 ctl, cmd, irq, pci, list, current, head, tail, flags, frame, ram_frame, port;
};

static void report_failure(struct transfer *t, struct queue *q, const struct queue_trace *d, unsigned first_frame)
{
    debug_field("OHCI transfer failed, ep ", t->p->ep);
    debug_field(" token ", t->token);
    debug_field(" cc ", d->flags >> 28);
    debug_field(" portstat ", d->port);
    debug_field("\nOHCI ctl ", d->ctl);
    debug_field(" cmd ", d->cmd);
    debug_field(" irq ", d->irq);
    debug_field(" pci ", d->pci);
    debug_field("\nOHCI list ", d->list);
    debug_field(" expected ", phys(&q->ed));
    debug_field(" current ", d->current);
    debug_field("\nOHCI head ", d->head);
    debug_field(" tail ", d->tail);
    debug_field(" tdflags ", d->flags);
    debug_field("\nOHCI frame start ", first_frame);
    debug_field(" end ", d->frame);
    debug_field(" RAM ", d->ram_frame);
    debug_puts("\n");
}

int ohci_transfer(struct transfer *t)
{
    struct host *h = t->d->h;
    struct schedule *s = (void *)h->root;
    bool control = t->p->ep == 0;
    struct queue *q = t->periodic ? &s->periodic : control ? &s->control : &s->bulk;
    unsigned enable = t->periodic ? PERIODIC_LIST : control ? CONTROL_LIST : BULK_LIST;
    if (reg(h, INTERRUPT_STATUS) & 2) {
        s->area.done_head = 0;
        wr(h, INTERRUPT_STATUS, 2);
    }

    /* Fill the current dummy TD. Only advancing TailP gives it to the HC.
       The ED stays at the list head, including between control stages. */
    struct otd *td = (void *)q->ed.tail;
    u32 tail = phys(td == q->td ? q->td + 1 : q->td);
    unsigned token = t->token == SETUP ? 0 : t->token == IN ? 2 : 1;
    q->ed.control = t->d->addr | (t->p->ep << 7) | (t->d->speed == LOW ? 1 << 13 : 0) | (t->p->packet << 16);
    td->flags = 0xf0000000 | (1 << 18) | (token << 19) | ((2u + t->p->toggle) << 24);
    td->start = t->len ? phys(t->buf) : 0;
    td->end = t->len ? td->start + t->len - 1 : 0;
    td->next = tail;
    barrier();
    q->ed.tail = tail;
    barrier();

    bool trace = trace_usb_scan && !t->periodic;
    u16 first_frame = trace ? reg(h, FRAME_NUMBER) : 0;
    u32 ctl = reg(h, CONTROL);
    if (!(ctl & enable)) {
        bool slow = !t->periodic && h->pci_id == PCI_ID_ZFMICRO_USB;
        if (slow)
            delay(1);
        wr(h, CONTROL, ctl | enable);
        if (slow)
            delay(1);
    }
    if (!t->periodic)
        wr(h, COMMAND, control ? 2 : 4);

    u32 end = deadline(t->timeout_ms);
    u32 head;
    do {
        head = q->ed.head;
        if ((head & ~15u) == tail || (head & 1))
            break;
    } while (!expired(end));

    u32 flags = td->flags;
    bool failed = (head & ~15u) != tail || (head & 1) || (flags >> 28);
    struct queue_trace d;
    if (failed && trace) {
        /* Sample running state before clearing the list enable or calling BIOS video. */
        d.ctl = reg(h, CONTROL);
        d.cmd = reg(h, COMMAND);
        d.irq = reg(h, INTERRUPT_STATUS);
        d.frame = (u16)reg(h, FRAME_NUMBER);
        d.ram_frame = s->area.frame;
        d.list = reg(h, control ? CONTROL_HEAD : BULK_HEAD);
        d.current = reg(h, control ? CONTROL_CURRENT : BULK_CURRENT);
        d.pci = pci_read(h->pci, 4);
        d.port = reg(h, PORT_BASE + 4 * t->d->port);
        d.head = head;
        d.tail = tail;
        d.flags = flags;
    }
    if (failed || t->periodic)
        wr(h, CONTROL, reg(h, CONTROL) & ~enable);
    /* Allow the final done writeback, or quiesce the list before cancellation. */
    u16 frame = reg(h, FRAME_NUMBER);
    end = deadline(5);
    while ((u16)reg(h, FRAME_NUMBER) == frame)
        if (expired(end)) {
            ohci_stop(h);
            if (failed && trace)
                report_failure(t, q, &d, first_frame);
            if (trace_usb_scan)
                debug_puts("OHCI frame counter stalled\n");
            return -1;
        }
    if (failed && t->periodic) {
        /* A keyboard may have sent its release in the last active frame.
           Honor the final TD result before cancelling the transfer. */
        head = q->ed.head;
        unsigned cc = td->flags >> 28;
        failed = (head & ~15u) != tail || (head & 1) || cc;
        trace_hid_result(!failed && !td->start, cc < 14 ? cc : 0);
    }
    if (failed) {
        if (!t->periodic) {
            if (h->pci_id == PCI_ID_ZFMICRO_USB)
                delay(1);
            wr(h, control ? CONTROL_CURRENT : BULK_CURRENT, 0);
        }
        q->ed.head = tail;
        if (trace)
            report_failure(t, q, &d, first_frame);
        if ((td->flags >> 28) == 4) {
            t->actual = td->start ? td->start - phys(t->buf) : t->len;
            return USB_STALL;
        }
        return -1;
    }
    return td->start ? t->len - (td->end - td->start + 1) : t->len;
}
