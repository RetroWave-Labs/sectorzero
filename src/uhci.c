#include "usb.h"
struct utd {
    volatile u32 link, status, token, buf;
} ALIGN(16);
static struct utd desc[128];
static u32 frames[1024] ALIGN(4096);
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
        desc[i].link = i + 1 < packets ? phys(&desc[i + 1]) | 4 : 1;
        desc[i].status = (3u << 27) | (1 << 23) | (t->d->speed == LOW ? 1 << 26 : 0);
        desc[i].token = pid | (t->d->addr << 8) | (t->p->ep << 15) |
                        (((t->p->toggle + i) & 1) << 19) | (((len - 1) & 0x7ff) << 21);
        desc[i].buf = phys(t->buf) + bytes;
        bytes += len;
    }
    for (unsigned i = 0; i < COUNT(frames); i++)
        frames[i] = phys(desc);
    u16 io = h->base;
    outl(io + 8, phys(frames));
    outw(io + 6, 0);
    barrier();
    outw(io, 0xc1);
    u32 end = deadline(t->periodic ? 12 : 1000);
    int result = 0;
    for (unsigned i = 0; i < packets; i++) {
        while ((desc[i].status & (1 << 23)) && !expired(end)) {
        }
        if (desc[i].status & 0x00f60000) {
            result = -1;
            break;
        }
        unsigned n = (desc[i].status + 1) & 0x7ff;
        result += n;
        if (n < t->p->packet)
            break;
    }
    outw(io, 0);
    end = deadline(10);
    while (!(inw(io + 2) & 0x20))
        if (expired(end)) {
            h->ready = false;
            return -1;
        }
    return result;
}
