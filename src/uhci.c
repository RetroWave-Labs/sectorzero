#include "usb.h"
#include "debug.h"
enum {
    TERMINATE = 1,
    QUEUE_HEAD = 2,
    DEPTH_FIRST = 4,
    RUN = 1,
    HC_RESET = 2,
    LEGACY_SUPPORT = 0xc0,
    LEGACY_CHANGE_BITS = 0x8f00,
    CONFIGURED = 0xc0,
    HALTED = 0x20,
    TD_ERRORS = 0x00760000, /* NAK is a retry, not a transfer error. */
    ACTIVE = 1 << 23,
    SHORT_PACKET = 1 << 29,
    LENGTH_MASK = 0x7ff,
};
struct utd {
    volatile u32 link, status, token, buf;
} ALIGN(16);
struct qhead {
    volatile u32 next, element;
} ALIGN(16);

enum { ROOT_PORTS = 2 };
struct key_queue {
    struct qhead qh;
    struct utd td[UHCI_KEY_REPORTS];
    u8 reports[UHCI_KEY_REPORTS][8];
    unsigned head;
    u32 armed;
};
struct schedule {
    struct qhead every_frame, work;
    struct key_queue keys[2]; /* shared by root and downstream keyboards; extra keyboards use polling */
    unsigned key_count;
    u32 *frames;
};
static struct schedule schedules[MAX_USB_HOSTS];
static u32 frame_lists[MAX_USB_HOSTS][1024] ALIGN(4096);
static unsigned schedule_count;
/* Only one synchronous request runs at a time. Idle controllers have an
   empty work QH, and each keyboard always uses its own descriptors. */
static struct utd desc[UHCI_WORK_TDS];

static void run(struct host *h)
{
    barrier();
    outw(h->base, CONFIGURED | RUN);
}

static bool halt(struct host *h)
{
    u16 io = h->base;
    outw(io, CONFIGURED);
    u32 end = deadline(10);
    while (!(inw(io + 2) & HALTED))
        if (expired(end)) {
            pci_write(h->pci, 4, (pci_read(h->pci, 4) & 0xffff) & ~4u);
            (void)pci_read(h->pci, 4);
            h->ready = false;
            return false;
        }
    barrier();
    return true;
}

/* Rebuild links only with DMA stopped. */
static void empty_schedule(struct schedule *s)
{
    s->key_count = 0;
    s->work.element = s->work.next = TERMINATE;
    s->every_frame.next = phys(&s->work) | QUEUE_HEAD;
    s->every_frame.element = TERMINATE;
    for (unsigned i = 0; i < COUNT(frame_lists[0]); i++)
        s->frames[i] = phys(&s->every_frame) | QUEUE_HEAD;
}

void uhci_forget_keyboards(struct host *h)
{
    if (halt(h)) {
        empty_schedule((void *)h->root);
        run(h);
    }
}

static bool reset_controller(u16 io)
{
    outw(io, HC_RESET);
    u32 end = deadline(100);
    while (inw(io) & HC_RESET)
        if (expired(end))
            return false;
    return true;
}

/* HCRESET leaves some root-port suspend and resume bits intact. */
void uhci_reset_for_reboot(struct host *h)
{
    u16 io = h->base;
    pci_write16(h->pci, LEGACY_SUPPORT, LEGACY_CHANGE_BITS);
    reset_controller(io);
    outw(io + 4, 0);
    outw(io, 0);
    for (unsigned p = 0; p < ROOT_PORTS; p++)
        outw(io + 16 + 2 * p, 0);
}

bool uhci_init(struct host *h)
{
    u16 io = h->base;
    pci_write16(h->pci, LEGACY_SUPPORT, LEGACY_CHANGE_BITS);
    h->reset_on_reboot = true;
    outw(io, 4);
    delay(55);
    outw(io, 0);
    delay(10);
    if (!reset_controller(io))
        return false;
    outw(io + 4, 0);
    outw(io + 2, 0x3f);
    if (schedule_count == COUNT(schedules))
        return false;
    struct schedule *s = &schedules[schedule_count];
    s->frames = frame_lists[schedule_count++];
    h->root = phys(s);
    empty_schedule(s);
    outw(io + 6, 0);
    outl(io + 8, phys(s->frames));
    run(h);
    h->ports = ROOT_PORTS;
    return true;
}
int uhci_port(struct host *h, unsigned p)
{
    unsigned port = h->base + 16 + 2 * p;
    if (!(inw(port) & 1))
        return -1;
    outw(port, (inw(port) & ~0xa) | 0x200);
    delay(55);
    outw(port, inw(port) & ~0x20a);
    delay(1);
    outw(port, inw(port) | 4 | 0xa);
    delay(10);
    u16 v = inw(port);
    return (v & 5) == 5 ? ((v & 0x100) ? LOW : FULL) : -1;
}
/* Low/full-speed interrupt endpoints give bInterval in milliseconds.
   Use a power-of-two frame period no greater than that interval. */
bool uhci_start_keyboard(struct device *d, unsigned interval)
{
    struct schedule *s = (void *)d->h->root;
    if (s->key_count == COUNT(s->keys))
        return false;
    struct key_queue *k = &s->keys[s->key_count++];
    d->key_queue = s->key_count;
    unsigned period = 1;
    while (period * 2 <= interval)
        period *= 2;
    k->head = 0;
    k->armed = (3u << 27) | ACTIVE | LENGTH_MASK | (d->speed == LOW ? 1u << 26 : 0);
    for (unsigned i = 0; i < UHCI_KEY_REPORTS; i++) {
        struct utd *td = &k->td[i];
        td->link = phys(&k->td[(i + 1) % UHCI_KEY_REPORTS]); /* breadth first: one per frame */
        td->buf = phys(k->reports[i]);
        td->token = (7u << 21) | ((i & 1) << 19) | (d->key.ep << 15) | (d->addr << 8) | 0x69;
        td->status = k->armed;
    }
    k->qh.element = phys(k->td);
    u32 link = phys(&k->qh) | QUEUE_HEAD;
    if (period == 1) {
        k->qh.next = s->every_frame.next;
        barrier();
        s->every_frame.next = link;
    } else {
        /* Each period occupies a distinct phase. Equal periods share a chain. */
        unsigned phase = period / 2;
        k->qh.next = s->frames[phase];
        barrier();
        for (unsigned i = phase; i < COUNT(frame_lists[0]); i += period)
            s->frames[i] = link;
    }
    return true;
}

int uhci_keyboard_report(struct device *d, u8 report[8])
{
    if (!d->h->ready)
        return -1;
    struct schedule *s = (void *)d->h->root;
    struct key_queue *k = &s->keys[d->key_queue - 1];
    struct utd *td = &k->td[k->head];
    u32 status = td->status;
    if (status & ACTIVE)
        return -1;
    barrier();
    if (status & TD_ERRORS) {
        /* An errored TD remains at the QH element. Retry its original toggle. */
        trace_hid_result(false, status & TD_ERRORS);
        td->status = k->armed;
        return -1;
    }
    unsigned size = (status + 1) & LENGTH_MASK;
    if (size <= sizeof k->reports[0])
        memcpy(report, k->reports[k->head], size);
    k->head = (k->head + 1) % UHCI_KEY_REPORTS;
    barrier();
    td->status = k->armed;
    return size <= sizeof k->reports[0] ? (int)size : -1;
}

int uhci_transfer(struct transfer *t)
{
    struct host *h = t->d->h;
    unsigned packets = t->len ? (t->len + t->p->packet - 1) / t->p->packet : 1;
    if (packets > COUNT(desc))
        return -1;
    unsigned bytes = 0, pid = t->token == SETUP ? 0x2d : t->token == IN ? 0x69 : 0xe1;
    for (unsigned i = 0; i < packets; i++) {
        unsigned len = t->len - bytes;
        if (len > t->p->packet)
            len = t->p->packet;
        desc[i].link = i + 1 < packets ? phys(&desc[i + 1]) | DEPTH_FIRST : TERMINATE;
        desc[i].status = (3u << 27) | ACTIVE | LENGTH_MASK | (t->d->speed == LOW ? 1 << 26 : 0) |
                         (t->token == IN ? SHORT_PACKET : 0);
        desc[i].token =
            pid | (t->d->addr << 8) | (t->p->ep << 15) | (((t->p->toggle + i) & 1) << 19) | (((len - 1) & 0x7ff) << 21);
        desc[i].buf = phys(t->buf) + bytes;
        bytes += len;
    }
    /* A NAK leaves element on this TD, so later data toggles cannot overtake it. */
    struct schedule *s = (void *)h->root;
    if (!halt(h))
        return -1;
    s->work.element = phys(desc);
    run(h);
    u32 end = deadline(t->timeout_ms);
    int result = 0;
    bool stopped = false;
    for (unsigned i = 0; i < packets; i++) {
        while (!stopped && (desc[i].status & ACTIVE) && !expired(end)) {
        }
        u32 status = desc[i].status;
        if ((status & ACTIVE) && !stopped) {
            /* The device can still ACK the last IN while the HC finishes its
               frame. Take the final TD status after DMA has stopped. */
            if (!halt(h))
                return -1;
            stopped = true;
            status = desc[i].status;
        }
        unsigned n = (status + 1) & LENGTH_MASK;
        unsigned requested = ((desc[i].token >> 21) + 1) & LENGTH_MASK;
        if ((status & (ACTIVE | TD_ERRORS)) || n > requested || (t->token != IN && n != requested)) {
            t->actual = result;
            result = (status & (ACTIVE | TD_ERRORS)) == (1u << 22) ? USB_STALL : -1;
            break;
        }
        result += n;
        if (n < requested)
            break;
    }
    if (!stopped && !halt(h))
        return -1;
#ifdef SECTORZERO_FULL_TRACE
    if (t->periodic && packets == 1 && (stopped || result < 0))
        trace_hid_result(stopped && result == (int)t->len, desc[0].status & TD_ERRORS);
#endif
    s->work.element = TERMINATE;
    run(h);
    return result;
}
