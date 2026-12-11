/* Run the storage state machine against scripted endpoint replies. During
   enumeration, use QEMU's UHCI hardware and fail only the first descriptor. */
#include "../src/usb.c"

static struct host controller = {.type = UHCI, .ready = true};
static struct {
    unsigned tag, commands, chunks, status_reads, clears_in, clears_out, resets;
    unsigned status_stalls, residue;
    bool stall_data, refuse_reset, refuse_clear;
    u8 ascq;
} replies;
static bool descriptor_failed, address_collision;
static u8 data[4096];

int __real_uhci_transfer(struct transfer *);
bool check_periodic(void);
bool check_split_recovery(void);
static unsigned tt_requests;
static u16 tt_values[3];

int __wrap_ehci_transfer(struct transfer *t)
{
    /* Only the high-speed hub's control replies are synthetic. */
    if (t->d->addr != 5 || t->p != &t->d->ctrl)
        return -1;
    if (t->token == SETUP) {
        const struct setup *s = t->buf;
        if (s->type != 0x23 || s->request != 8 || s->index != 1 || s->len || tt_requests >= COUNT(tt_values))
            return -1;
        tt_values[tt_requests++] = s->value;
    }
    return t->len;
}

int __wrap_uhci_transfer(struct transfer *t)
{
    struct device *d = t->d;
    if (d->h != &controller) {
        if (!d->addr && t->token == SETUP) {
            if (!d->port) {
                descriptor_failed = true;
                return -1;
            }
            if (inw(d->h->base + 16) & 4)
                address_collision = true;
        }
        return __real_uhci_transfer(t);
    }
    if (t->token == SETUP) {
        struct setup *s = t->buf;
        if (s->request == 0xff) {
            replies.resets++;
            if (replies.refuse_reset)
                return USB_STALL;
        }
        if (s->type == 2 && s->request == 1) {
            replies.clears_in += s->index == (0x80 | d->in.ep);
            replies.clears_out += s->index == d->out.ep;
            if (replies.refuse_clear && s->index == (0x80 | d->in.ep))
                return USB_STALL;
        }
    } else if (t->p == &d->out) {
        const struct cbw *cb = t->buf;
        replies.tag = cb->tag;
        replies.commands++;
    } else if (t->p == &d->cbi_status) {
        ((u8 *)t->buf)[1] = replies.ascq;
        ((u8 *)t->buf)[0] = 0;
    } else if (t->p == &d->in && t->len == sizeof(struct csw)) {
        if (++replies.status_reads <= replies.status_stalls)
            return USB_STALL;
        *(struct csw *)t->buf = (struct csw){.sig = 0x53425355, .tag = replies.tag, .residue = replies.residue};
    } else if (t->p == &d->in) {
        if (t->len > d->in.packet * UHCI_WORK_TDS)
            return -1;
        memset(t->buf, ++replies.chunks, t->len);
        if (replies.stall_data) {
            t->actual = 8;
            return USB_STALL;
        }
    }
    return t->len;
}

static void check(bool passed, const char *description)
{
    if (passed)
        return;
    say("USB transport check failed: ");
    say(description);
    say("\n");
    for (;;)
        __asm__ volatile("hlt");
}

void __wrap_menu(void)
{
    timer_init();
    console_init();
    struct device d = {.h = &controller, .ctrl = {.packet = 8}, .in = {.ep = 1}, .out = {.ep = 2, .packet = 8}};
    u8 read[10] = {0x28};
    const u8 sense[6] = {3, 0, 0, 0, 18}, inquiry[6] = {0x12, 0, 0, 0, 36};
    for (unsigned packet = 8; packet <= 16; packet *= 2) {
        d.in.packet = packet;
        for (unsigned bytes = 2048; bytes <= sizeof data; bytes *= 2) {
            read[8] = bytes == 2048 ? 1 : bytes / 512; /* One CD sector or several disk sectors. */
            memset(&replies, 0, sizeof replies);
            check(scsi(&d, read, sizeof read, data, bytes) == (int)bytes, "small bulk endpoint");
            unsigned chunk = packet * UHCI_WORK_TDS;
            check(replies.commands == 1 && replies.chunks == bytes / chunk, "split one SCSI command");
            for (unsigned i = 0; i < bytes; i++)
                check(data[i] == 1 + i / chunk, "chunk contents");
        }
    }

    read[8] = 1;
    memset(&replies, 0, sizeof replies);
    replies.status_stalls = 1;
    check(scsi(&d, read, sizeof read, data, 512) == 512 && replies.commands == 1 && replies.status_reads == 2 &&
              replies.clears_in == 1 && !replies.resets,
          "retry the first stalled CSW");

    memset(&replies, 0, sizeof replies);
    replies.stall_data = true;
    replies.residue = 10;
    memset(data, 0, 18);
    check(scsi(&d, sense, sizeof sense, data, 18) == 8 && data[7] == 1 && data[8] == 0 && replies.status_reads == 1 &&
              replies.clears_in == 1 && !replies.resets,
          "partial data before STALL");
    replies.residue = 504;
    check(scsi(&d, read, sizeof read, data, 512) < 0 && !replies.resets, "incomplete disk sector");

    memset(&replies, 0, sizeof replies);
    replies.status_stalls = 2;
    replies.refuse_reset = true;
    check(scsi(&d, read, sizeof read, data, 512) < 0 && d.needs_reset && replies.status_reads == 2 &&
              replies.clears_in == 2 && replies.clears_out == 1 && replies.resets == 1,
          "double CSW stall");
    check(scsi(&d, read, sizeof read, data, 512) < 0 && replies.commands == 1 && replies.resets == 2,
          "block the next command after failed recovery");
    replies.refuse_reset = false;
    check(scsi(&d, read, sizeof read, data, 512) == 512 && replies.commands == 2 && replies.resets == 3 &&
              !d.needs_reset,
          "resume after recovery");
    memset(&replies, 0, sizeof replies);
    d.in.toggle = 1;
    replies.refuse_clear = true;
    check(!reset_storage(&d) && d.needs_reset && d.in.toggle == 1 && replies.clears_out == 1,
          "keep the endpoint toggle when CLEAR_FEATURE fails");
    replies.refuse_clear = false;
    check(reset_storage(&d) && !d.needs_reset && !d.in.toggle, "reset the toggle after acknowledged recovery");

    d.cbi_status = (struct pipe){.ep = 3, .packet = 2};
    replies.ascq = 1;
    check(scsi(&d, read, sizeof read, data, 512) < 0 && scsi(&d, inquiry, sizeof inquiry, data, 36) == 36 &&
              scsi(&d, sense, sizeof sense, data, 18) == 18,
          "UFI ASCQ and sense exceptions");
    check(check_periodic(), "EHCI completion during periodic schedule stop");
    check(check_split_recovery() && tt_requests == 3 && tt_values[0] == 0x9071 && tt_values[1] == 0x8070 &&
              tt_values[2] == 0x0070,
          "bulk and control split recovery through the upstream high-speed hub");
    usb_scan(false);
    check(descriptor_failed && !address_collision && nd == 1 && devices[0].keyboard && devices[0].port == 1,
          "isolate address zero before probing the second root port");
    say("USB transport checks passed\n");
    for (;;)
        __asm__ volatile("hlt");
}
