#include "usb.h"
#include "debug.h"
enum {
    TERMINATE = 1, QUEUE_HEAD = 2, DEPTH_FIRST = 4,
    RUN = 1, CONFIGURED = 0xc0, HALTED = 0x20,
    TD_ERRORS = 0x00760000, /* NAK is a retry, not a transfer error. */
    ACTIVE = 1 << 23, SHORT_PACKET = 1 << 29, LENGTH_MASK = 0x7ff,
};
struct utd {
    volatile u32 link, status, token, buf;
} ALIGN(16);
static struct {
    volatile u32 next, element;
} ALIGN(16) queue;
static struct utd desc[128];
static u32 frames[1024] ALIGN(4096);
static u32 idle_frames[1024] ALIGN(4096);
static bool lists_ready;

/* The shared idle list has no DMA write targets. Only the controller doing
   the current synchronous transfer may use the list containing the queue. */
static void start_list(u16 io, const u32 *list)
{
    barrier();
    outl(io + 8, phys(list));
    outw(io, CONFIGURED | RUN);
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

bool uhci_init(struct host *h)
{
    u16 io = h->base;
    pci_write(h->pci, 0xc0, 0x8f00); /* disable legacy SMI and clear status */
    outw(io, 4);
    delay(55);
    outw(io, 0);
    delay(10);
    outw(io, 2);
    u32 end = deadline(100);
    while (inw(io) & 2)
        if (expired(end))
            return false;
    outw(io + 4, 0);
    outw(io + 2, 0x3f);
    if (!lists_ready) {
        for (unsigned i = 0; i < COUNT(frames); i++) {
            frames[i] = phys(&queue) | QUEUE_HEAD;
            idle_frames[i] = TERMINATE;
        }
        lists_ready = true;
    }
    outw(io + 6, 0);
    start_list(io, idle_frames);
    h->ports = 2;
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
        desc[i].status = (3u << 27) | ACTIVE | LENGTH_MASK |
                         (t->d->speed == LOW ? 1 << 26 : 0) | (t->token == IN ? SHORT_PACKET : 0);
        desc[i].token = pid | (t->d->addr << 8) | (t->p->ep << 15) |
                        (((t->p->toggle + i) & 1) << 19) | (((len - 1) & 0x7ff) << 21);
        desc[i].buf = phys(t->buf) + bytes;
        bytes += len;
    }
    /* A NAK leaves element on this TD, so later data toggles cannot overtake it. */
    queue.next = TERMINATE;
    queue.element = phys(desc);
    u16 io = h->base;
    if (!halt(h))
        return -1;
    start_list(io, frames);
    u32 end = deadline(t->periodic ? 12 : 1000);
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
            result = -1;
            break;
        }
        result += n;
        if (n < requested)
            break;
    }
    if (!stopped && !halt(h))
        return -1;
#ifdef SECTORZERO_DEBUG
    if (t->periodic && packets == 1 && (stopped || result < 0))
        trace_hid_result(stopped && result == (int)t->len, desc[0].status & TD_ERRORS);
#endif
    start_list(io, idle_frames); /* Keep sending SOFs while waiting at either boot menu. */
    return result;
}
