#include "usb.h"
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
    if (used == COUNT(areas))
        return false;
    if (reg(h, 4) & 0x100) {
        wr(h, 8, 8);
        if (!reg_wait(h, 4, 0x100, 0, 500))
            return false;
    }
    wr(h, 0x14, ~0u);
    u32 interval = reg(h, 0x34);
    wr(h, 4, 0);
    delay(50);
    wr(h, 8, 1);
    if (!reg_wait(h, 8, 1, 0, 100))
        return false;
    u32 fi = interval & 0x3fff;
    if (!fi)
        fi = 11999;
    wr(h, 0x34, fi | (((fi - 210) * 6 / 7) << 16) | ((~reg(h, 0x34)) & 0x80000000));
    wr(h, 0x40, fi * 9 / 10);
    h->root = phys(&areas[used++]);
    wr(h, 0x18, h->root);
    wr(h, 0x20, 0);
    wr(h, 0x28, 0);
    wr(h, 4, 0x80);
    u32 desc = reg(h, 0x48);
    h->ports = desc & 255;
    if (h->ports > 15)
        return false;
    wr(h, 0x50, 1 << 16);
    for (unsigned p = 0; p < h->ports; p++)
        wr(h, 0x54 + 4 * p, 1 << 8);
    delay(2 * (desc >> 24) + 20);
    return true;
}
int ohci_port(struct host *h, unsigned p)
{
    unsigned off = 0x54 + 4 * p;
    if (!(reg(h, off) & 1))
        return -1;
    wr(h, off, 1 << 4);
    if (!reg_wait(h, off, 1 << 20, 1 << 20, 200))
        return -1;
    wr(h, off, 0x1f0000);
    delay(10);
    u32 v = reg(h, off);
    return (v & 3) == 3 ? ((v & (1 << 9)) ? LOW : FULL) : -1;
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
    if (t->periodic) {
        for (unsigned i = 0; i < 32; i++)
            area->periodic[i] = phys(&ed);
    } else {
        wr(h, control ? 0x24 : 0x2c, 0);
        wr(h, control ? 0x20 : 0x28, phys(&ed));
    }
    bool zfmicro = !t->periodic && h->pci_id == 0xa0f80e11;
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
    u16 frame = reg(h, 0x3c);
    end = deadline(5);
    while ((u16)reg(h, 0x3c) == frame)
        if (expired(end)) {
            h->ready = false;
            return -1;
        }
    unsigned cc = td->flags >> 28;
    if (cc)
        return -1;
    return td->start ? t->len - (td->end - td->start + 1) : t->len;
}
