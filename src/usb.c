#include "usb.h"
#include "debug.h"

static struct host hosts[MAX_USB_HOSTS];
static struct device devices[24];
static unsigned nh, nd;
static u8 next_address = 1;
static u16 queued[16];
static unsigned queue_head, queued_count;
static bool scanned, buffered_keyboards, watching_ehci;
static u32 watch_end, next_sample;
enum { WATCH_MS = 3000, SAMPLE_MS = 100 };
static struct {
    struct device *device;
    u8 usage;
    u16 frame, wait;
    u32 bios_tick;
} repeat;
enum { DEFAULT_DELAY_MS = 500, DEFAULT_PERIOD_MS = 92 };
static u16 repeat_delay = DEFAULT_DELAY_MS, repeat_period = DEFAULT_PERIOD_MS;
#ifdef SECTORZERO_FULL_TRACE
bool trace_usb_scan; /* BIOS console calls are safe during the menu scan. */
#endif
static u32 tag;
static u8 config[512] ALIGN(16);
static u8 bounce[4096] ALIGN(4096);
bool reg_wait(struct host *h, unsigned off, u32 mask, u32 value, unsigned ms)
{
    u32 end = deadline(ms);
    do {
        if ((reg(h, off) & mask) == value)
            return true;
    } while (!expired(end));
    return false;
}
static const char *host_name(unsigned type)
{
    return type == EHCI ? "EHCI" : type == OHCI ? "OHCI" : "UHCI";
}

static void discover(u16 id, u32 cls)
{
    if ((cls >> 8) != 0x0c03 || nh == COUNT(hosts))
        return;
    u8 type = cls;
    if (type != UHCI && type != OHCI && type != EHCI)
        return;
    u32 bar = pci_read(id, type == UHCI ? 0x20 : 0x10);
    if (!bar || bar == ~0u)
        return;
    if (type == UHCI ? !(bar & 1) : (bar & 1))
        return;
    if (type != UHCI && (bar & 6) == 4 && pci_read(id, 0x14))
        return;
    u32 base = bar & (type == UHCI ? ~31u : ~15u);
    if (!base || (type == UHCI && base > 0xffe0))
        return;
    struct host *h = &hosts[nh++];
    h->type = type;
    h->pci = id;
    h->pci_id = pci_read(id, 0);
    h->base = base;
    debug_puts(host_name(type));
    debug_field(" PCI ", id);
    debug_field(" ID ", h->pci_id);
    debug_field(type == UHCI ? " BAR4 " : " BAR0 ", bar);
    debug_puts("\n");
    /* The memory-mapped controllers enable DMA after taking firmware ownership. */
    u32 command = type == UHCI ? 5 : 2;
    pci_write(id, 4, (pci_read(id, 4) & 0xffff) | command);
}
static int transfer(struct device *d, struct pipe *p, unsigned token, void *buf, unsigned len, bool periodic,
                    unsigned *on_stall)
{
    if (!d->h->ready || !p->packet)
        return -1;
    /* The disk may need to spin up or seek before data or CBI status arrives. */
    unsigned timeout = d->cbi_status.packet && p != &d->key ? 5000 : periodic ? 12 : 1000;
    struct transfer t = {d, p, buf, len, token, timeout, periodic, 0};
    int n;
    switch (d->h->type) {
    case EHCI:
        n = ehci_transfer(&t);
        break;
    case OHCI:
        n = ohci_transfer(&t);
        break;
    default:
        n = uhci_transfer(&t);
        break;
    }
    if (n == USB_STALL && on_stall)
        *on_stall = t.actual;
    if (n >= 0) {
        unsigned packets = n ? ((unsigned)n + p->packet - 1) / p->packet : 1;
        if (n > 0 && (unsigned)n < len && !(n % p->packet))
            packets++;
        p->toggle ^= packets & 1;
    }
    return n;
}
struct setup {
    u8 type, request;
    u16 value, index, len;
} PACK;
static int control(struct device *d, u8 type, u8 req, u16 value, u16 index, void *buf, u16 len)
{
    struct setup s = {type, req, value, index, len};
    d->ctrl.toggle = 0;
    int n = transfer(d, &d->ctrl, SETUP, &s, 8, false, NULL);
    if (n != 8)
        goto failed;
    d->ctrl.toggle = 1;
    n = len ? transfer(d, &d->ctrl, (type & 128) ? IN : OUT, buf, len, false, NULL) : 0;
    if (n < 0)
        goto failed;
    d->ctrl.toggle = 1;
    int status = transfer(d, &d->ctrl, (len && (type & 128)) ? OUT : IN, 0, 0, false, NULL);
    if (status >= 0)
        return n;
    n = status;
failed:
    if (trace_usb_scan) {
        debug_field("USB control failed, request ", req);
        debug_field(" value ", value);
        say("\n");
    }
    return n == USB_STALL ? USB_STALL : -1;
}

void usb_clear_tt(struct device *hub, const struct transfer *t)
{
    /* USB 2.0 11.24.2.3. We use the default single-TT alternate setting.
       Clear both directions for endpoint zero, which shares one control pipe. */
    u16 value = (t->d->addr << 4) | t->p->ep;
    if (t->token == IN)
        value |= 0x8000;
    if (t->p->ep)
        value |= 2 << 11; /* bulk */
    else
        control(hub, 0x23, 8, value ^ 0x8000, 1, NULL, 0);
    control(hub, 0x23, 8, value, 1, NULL, 0);
}
struct cbw {
    u32 sig, tag, len;
    u8 flags, lun, cdb_len, cmd[16];
} PACK;
struct csw {
    u32 sig, tag, residue;
    u8 status;
} PACK;
#ifdef SECTORZERO_FULL_TRACE
static struct {
    const char *phase;
    int received;
    u32 expected, residue;
    u8 status;
} read_error;

void usb_report_read_error(void)
{
    if (!read_error.phase)
        return;
    say("USB READ(10) ");
    say(read_error.phase);
    debug_field(" expected ", read_error.expected);
    if (read_error.received < 0)
        say(" transfer failed");
    else {
        debug_field(" got ", read_error.received);
    }
    say("\n");
    if (read_error.status || read_error.residue) {
        debug_field("USB CSW status ", read_error.status);
        debug_field(" residue ", read_error.residue);
        say("\n");
    }
}

static void trace_read_failure(u8 command, const char *phase, unsigned expected, int received, const struct csw *cs)
{
    if (command == 0x28) {
        read_error.phase = phase;
        read_error.expected = expected;
        read_error.received = received;
        read_error.residue = cs->residue;
        read_error.status = cs->status;
    }
}
#else
#define trace_read_failure(command, phase, expected, received, cs) ((void)0)
#endif

static bool clear_halt(struct device *d, struct pipe *p, u8 direction)
{
    if (control(d, 2, 1, 0, direction | p->ep, NULL, 0) < 0)
        return false;
    p->toggle = 0;
    return true;
}

static bool reset_storage(struct device *d)
{
    bool reset;
    if (d->cbi_status.packet) {
        u8 command[12];
        memset(command, 0xff, sizeof command);
        command[0] = 0x1d;
        command[1] = 4;
        reset = control(d, 0x21, 0, 0, d->iface, command, sizeof command) == sizeof command;
    } else
        reset = control(d, 0x21, 0xff, 0, d->iface, NULL, 0) == 0;
    /* Attempt every clear even if the device rejected the reset. A new
       command is safe only when the whole recovery sequence succeeded. */
    bool ok = clear_halt(d, &d->in, 0x80);
    ok &= clear_halt(d, &d->out, 0);
    if (d->cbi_status.packet)
        ok &= clear_halt(d, &d->cbi_status, 0x80);
    d->needs_reset = !(reset && ok);
    return !d->needs_reset;
}

static int scsi(struct device *d, const u8 *cmd, unsigned clen, void *buf, unsigned len)
{
    if (d->needs_reset && !reset_storage(d))
        return -1;
    struct cbw cb = {.sig = 0x43425355, .tag = ++tag, .len = len, .flags = 0x80, .cdb_len = d->atapi ? 12 : clen};
    struct csw cs = {0};
    memcpy(cb.cmd, cmd, clen);
    bool cbi = d->cbi_status.packet != 0;
    int got;
    if (cbi) {
        /* UFI submits a padded 12-byte command with ADSC. A stalled ADSC
           rejects this command before there is a data or status phase. */
        got = control(d, 0x21, 0, 0, d->iface, cb.cmd, 12);
        if (got == USB_STALL)
            return -1;
        if (got != 12)
            goto recover;
    } else {
        got = transfer(d, &d->out, OUT, &cb, sizeof cb, false, NULL);
        if (got != sizeof cb) {
            trace_read_failure(cmd[0], "command", sizeof cb, got, &cs);
            goto recover;
        }
    }
    unsigned limit = sizeof bounce;
    if (d->h->type == UHCI && (unsigned)d->in.packet * UHCI_WORK_TDS < limit)
        limit = d->in.packet * UHCI_WORK_TDS;
    unsigned pos = 0;
    while (pos < len) {
        unsigned part = len - pos;
        if (part > limit)
            part = limit;
        unsigned partial = 0;
        got = transfer(d, &d->in, IN, bounce, part, false, &partial);
        bool stalled = got == USB_STALL;
        if (stalled && clear_halt(d, &d->in, 0x80))
            got = partial;
        if (got < 0 || (unsigned)got > part) {
            trace_read_failure(cmd[0], "data", part, got, &cs);
            goto recover;
        }
        memcpy((u8 *)buf + pos, bounce, got);
        pos += got;
        if (stalled || (unsigned)got < part)
            break;
    }
    if (cbi) {
        u8 sense[2];
        got = transfer(d, &d->cbi_status, IN, sense, sizeof sense, true, NULL);
        if (got != sizeof sense)
            goto recover;
        /* UFI returns ASC/ASCQ. INQUIRY and REQUEST SENSE leave the
           previous command's sense active. */
        if ((sense[0] || sense[1]) && cmd[0] != 0x12 && cmd[0] != 3)
            return -1;
        return pos == len || cmd[0] == 3 ? (int)pos : -1;
    }
    got = transfer(d, &d->in, IN, &cs, sizeof cs, false, NULL);
    if (got == USB_STALL && clear_halt(d, &d->in, 0x80))
        got = transfer(d, &d->in, IN, &cs, sizeof cs, false, NULL);
    if (got != sizeof cs || cs.sig != 0x53425355 || cs.tag != cb.tag || cs.status > 1) {
        trace_read_failure(cmd[0], "status", sizeof cs, got, &cs);
        goto recover;
    }
    if (!cs.status && cs.residue == len - pos && (pos == len || cmd[0] == 3))
        return pos;
    trace_read_failure(cmd[0], "result", len, pos, &cs);
    return -1;
recover:
    reset_storage(d);
    return -1;
}
static u32 be32(const u8 *p)
{
    return ((u32)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}
static void retry_ehci_port(struct device *d)
{
    if (d->h->type == EHCI)
        d->h->watch_ports |= 1u << d->port;
}

static void format_storage_name(char *name, const u8 *inquiry)
{
    /* Standard INQUIRY has two space-padded ASCII fields at bytes 8..31. */
    static const u8 offsets[] = {8, 16, 32};
    unsigned length = 5u + inquiry[4];
    char *out = name;
    for (unsigned field = 0; field + 1 < COUNT(offsets); field++) {
        bool space = out != name;
        for (unsigned i = offsets[field]; i < offsets[field + 1] && i < length && inquiry[i]; i++) {
            u8 c = inquiry[i];
            if (c <= ' ' || c > '~') {
                space = true;
                continue;
            }
            if (space && out != name)
                *out++ = ' ';
            *out++ = c;
            space = false;
        }
    }
    *out = 0;
}

static void show_port(const struct device *d)
{
    unsigned port = d->port + 1;
    if (d->parent) {
        show_port(d->parent);
        say(".");
        port = d->hub_port;
    }
    char n[4];
    unsigned pos = sizeof n - 1;
    n[pos] = 0;
    do {
        n[--pos] = '0' + port % 10;
        port /= 10;
    } while (port);
    say(n + pos);
}

static void show_location(const struct device *d)
{
    say(" [");
    say(host_name(d->h->type));
    say(" port ");
    show_port(d);
    say("]");
}

static bool storage_issue(struct device *d, const char *reason)
{
    say("USB storage");
    show_location(d);
    say(": ");
    say(reason);
    say("\n");
    return false;
}

static int request_sense(struct device *d, u8 sense[18])
{
    const u8 cmd[6] = {3, 0, 0, 0, 18, 0};
    return scsi(d, cmd, sizeof cmd, sense, 18);
}

static const char *capacity_error(struct device *d)
{
    u8 sense[18];
    int n = request_sense(d, sense);
    if (n >= 4) {
        u8 format = sense[0] & 0x7f;
        unsigned key, asc;
        if ((format == 0x70 || format == 0x71) && n >= 14 && sense[7] >= 6) {
            key = sense[2] & 15;
            asc = sense[12];
        } else if (format == 0x72 || format == 0x73) {
            key = sense[1] & 15;
            asc = sense[2];
        } else
            return "cannot read capacity";
        if (key == 2)
            return asc == 0x3a ? "no medium" : "drive not ready";
    }
    return "cannot read capacity";
}
static bool publish(struct device *d)
{
    for (unsigned i = 0; i < drive_count; i++)
        if (usb_drive(drives[i].kind) && drives[i].id == (unsigned)(d - devices))
            return true;
    u8 cmd[10] = {0x12, 0, 0, 0, 36}, info[36];
    if (scsi(d, cmd, 6, info, sizeof info) < 0) {
        retry_ehci_port(d);
        return storage_issue(d, "inquiry failed");
    }
    unsigned type = info[0] & 31;
    if (type != 0 && type != 5) {
        if (trace_usb_scan) {
            debug_field("Unsupported SCSI device type ", type);
            say("\n");
        }
        return false;
    }
    u8 capacity[8];
    const char *reason;
    for (unsigned retry = 0; retry < 5; retry++) {
        memset(cmd, 0, sizeof cmd);
        cmd[0] = 0x25;
        if (scsi(d, cmd, 10, capacity, 8) >= 0) {
            u32 size = be32(capacity + 4), last = be32(capacity);
            if (trace_usb_scan) {
                debug_field("USB storage last LBA ", last);
                debug_field(" block bytes ", size);
                say("\n");
            }
            if (size != (type == 5 ? 2048u : 512u))
                return storage_issue(d, "unsupported block size");
            if (last == ~0u)
                return storage_issue(d, "capacity exceeds READ(10)");
            if (drive_count == COUNT(drives))
                return false;
            format_storage_name(d->storage_name, info);
            drives[drive_count++] = (struct drive){type == 5              ? USB_CD
                                                   : d->cbi_status.packet ? USB_FLOPPY
                                                                          : USB_DISK,
                                                   d - devices, size, (u64)last + 1, false};
            if (type == 5)
                probe_cd_volume(&drives[drive_count - 1], d->storage_name);
            return true;
        }
        reason = capacity_error(d);
        delay(100);
    }
    retry_ehci_port(d);
    return storage_issue(d, reason);
}
static bool enumerate(struct device *d)
{
    d->ctrl.packet = d->speed == HIGH ? 64 : 8;
    if (control(d, 0x80, 6, 0x100, 0, config, 8) != 8)
        return false;
    u8 packet = config[7];
    if (packet != 8 && packet != 16 && packet != 32 && packet != 64)
        return false;
    d->ctrl.packet = packet;
    if (next_address >= 128 || control(d, 0, 5, next_address, 0, 0, 0) < 0)
        return false;
    d->addr = next_address++;
    delay(3);
    if (control(d, 0x80, 6, 0x200, 0, config, 9) != 9)
        return false;
    unsigned size = config[2] | (config[3] << 8);
    if (size < 9 || size > sizeof config || control(d, 0x80, 6, 0x200, 0, config, size) != (int)size)
        return false;
    u8 cfg = config[5], role = 0, key_interval = 0;
    bool found_storage = false, cbi = false;
    for (unsigned i = 0; i + 2 <= size;) {
        u8 *p = config + i;
        if (p[0] < 2 || i + p[0] > size)
            return false;
        if (p[1] == 4 && p[0] >= 9) {
            if (trace_usb_scan) {
                debug_field("USB interface class/subclass/protocol ", ((u32)p[5] << 16) | (p[6] << 8) | p[7]);
                say("\n");
            }
            role = 0;
            if (!p[3] && p[5] == 9)
                d->hub = true;
            if (!found_storage && !p[3] && p[5] == 8 && p[7] == 0x50 && (p[6] == 6 || p[6] == 2 || p[6] == 5)) {
                found_storage = true;
                role = 1;
                d->iface = p[2];
                d->atapi = p[6] != 6;
            }
            if (!found_storage && !p[3] && p[5] == 8 && p[6] == 4 && p[7] == 0) {
                found_storage = cbi = true;
                role = 3;
                d->iface = p[2];
            }
            if (!p[3] && p[5] == 3 && p[6] == 1 && p[7] == 1) {
                role = 2;
                d->key_iface = p[2];
            }
        }
        if (p[1] == 5 && p[0] >= 7) {
            struct pipe ep = {p[2] & 15, 0, (p[4] | (p[5] << 8)) & 0x7ff};
            if ((role == 1 || role == 3) && (p[3] & 3) == 2) {
                if (p[2] & 128)
                    d->in = ep;
                else
                    d->out = ep;
            }
            if (role == 3 && (p[2] & 128) && (p[3] & 3) == 3 && ep.packet >= 2)
                d->cbi_status = ep;
            if (role == 2 && (p[2] & 128) && (p[3] & 3) == 3) {
                d->key = ep;
                key_interval = p[6];
            }
        }
        i += p[0];
    }
    if (control(d, 0, 9, cfg, 0, 0, 0) < 0)
        return false;
    d->storage = d->in.packet && d->out.packet && (!cbi || d->cbi_status.packet);
    if (d->key.packet && control(d, 0x21, 11, 0, d->key_iface, 0, 0) >= 0) {
        d->keyboard = true;
        control(d, 0x21, 10, 0, d->key_iface, 0, 0);
        if (d->h->type == UHCI && d->key.packet >= 8 && key_interval && uhci_start_keyboard(d, key_interval))
            buffered_keyboards = true;
    }
    return true;
}

static bool attach_device(struct host *h, unsigned root, unsigned speed, struct device *parent, unsigned port)
{
    struct device *d = &devices[nd];
    memset(d, 0, sizeof *d);
    d->h = h;
    d->port = root;
    d->speed = speed;
    d->parent = parent;
    d->hub_port = port;
    if (enumerate(d)) {
        nd++;
        return true;
    }
    retry_ehci_port(d);
    if (trace_usb_scan) {
        debug_field("USB enumeration failed on port ", root + 1);
        say("\n");
    }
    return false;
}

enum { PORT_ENABLE = 1, PORT_RESET = 4, PORT_POWER = 8, C_PORT_CONNECTION = 16, C_PORT_RESET = 20 };
enum {
    HUB_CONNECTED = 1,
    HUB_ENABLED = 1 << PORT_ENABLE,
    HUB_OVERCURRENT = 1 << 3,
    HUB_RESETTING = 1 << PORT_RESET,
    HUB_LOW_SPEED = 1 << 9,
    HUB_HIGH_SPEED = 1 << 10,
};

static int hub_feature(struct device *hub, unsigned port, bool set, unsigned feature)
{
    return control(hub, 0x23, set ? 3 : 1, feature, port, NULL, 0);
}

static int hub_status(struct device *hub, unsigned port)
{
    u16 status[2];
    if (control(hub, 0xa3, 0, 0, port, status, sizeof status) != sizeof status)
        return -1;
    return status[0];
}

static void scan_hub(struct device *hub)
{
    u8 desc[7]; /* Fixed prefix of a USB 1.x/2.0 hub descriptor. */
    if (control(hub, 0xa0, 6, 0x2900, 0, desc, sizeof desc) != sizeof desc || desc[1] != 0x29 ||
        desc[0] < sizeof desc || !desc[2] || desc[2] > 127)
        return;
    for (unsigned port = 1; port <= desc[2]; port++)
        hub_feature(hub, port, true, PORT_POWER);
    delay(2 * desc[5] + 100); /* power-good time, then connection debounce */
    for (unsigned port = 1; port <= desc[2] && nd < COUNT(devices) && hub->h->ready; port++) {
        int status = hub_status(hub, port);
        if (status < 0 || !(status & HUB_CONNECTED) || (status & HUB_OVERCURRENT))
            continue;
        hub_feature(hub, port, false, C_PORT_CONNECTION);
        if (hub_feature(hub, port, true, PORT_RESET) < 0)
            goto isolate;
        u32 end = deadline(500);
        do {
            delay(10);
            status = hub_status(hub, port);
            if (status < 0 || !(status & HUB_CONNECTED) || (status & (HUB_RESETTING | HUB_ENABLED)) == HUB_ENABLED)
                break;
        } while (!expired(end));
        unsigned ready = HUB_CONNECTED | HUB_ENABLED;
        if (status >= 0 && (status & (ready | HUB_RESETTING | HUB_OVERCURRENT)) == ready) {
            hub_feature(hub, port, false, C_PORT_RESET);
            delay(10); /* USB reset recovery before the first SETUP */
            unsigned speed = status & HUB_HIGH_SPEED ? HIGH : status & HUB_LOW_SPEED ? LOW : FULL;
            if (attach_device(hub->h, hub->port, speed, hub, port))
                continue;
        }
    isolate:
        /* Until isolation is confirmed, even a port on another hub of this
           controller must not be reset to the default address. */
        if (hub_feature(hub, port, false, PORT_ENABLE) < 0 || (hub_status(hub, port) & (HUB_RESETTING | HUB_ENABLED))) {
            hub->h->enum_blocked = true;
            break;
        }
    }
}
static bool disable_root_port(struct host *h, unsigned p, bool reclaim)
{
    if (h->type == UHCI) {
        u16 port = h->base + 16 + 2 * p;
        outw(port, inw(port) & ~0xeu);
        return !(inw(port) & 4);
    }
    if (h->type == OHCI) {
        unsigned off = 0x54 + 4 * p;
        if (!reg_wait(h, off, 1 << 4, 0, 100))
            return false;
        wr(h, off, 1); /* ClearPortEnable */
        return reg_wait(h, off, 2, 0, 20);
    }
    unsigned off = 0x44 + 4 * p;
    u32 port = reg(h, off);
    if (!reclaim && (port & 0x2000))
        return true; /* Already routed to a companion. */
    if (port & 0x100)
        return false; /* A pending reset could enable the port again. */
    wr(h, off, port & ~0x202eu);
    return reg_wait(h, off, 4, 0, 20);
}

static void forget_devices(void)
{
    /* Disable every root port before reusing USB addresses. A keyboard and a
       replacement disk may swap ports between two menu scans. */
    for (unsigned i = 0; i < nh; i++) {
        struct host *h = hosts + i;
        if (!h->ready)
            continue;
        if (h->type == UHCI && buffered_keyboards) {
            uhci_forget_keyboards(h);
            if (!h->ready)
                continue;
        }
        h->enum_blocked = false;
        for (unsigned p = 0; p < h->ports; p++)
            if (!disable_root_port(h, p, true))
                h->enum_blocked = true;
    }
    repeat.device = NULL;
    nd = 0;
    buffered_keyboards = false;
    next_address = 1;
    queue_head = queued_count = 0;
}
void usb_scan(bool watch_late)
{
    if (!scanned)
        visit_pci(discover);
    else
        forget_devices();
    unsigned initial_drives = drive_count;
    if (!nh)
        say("No usable PCI USB controller\n");
#ifdef SECTORZERO_FULL_TRACE
    trace_usb_scan = true;
#endif
    for (unsigned pass = 0; pass < 2; pass++)
        for (unsigned i = 0; i < nh; i++) {
            struct host *h = hosts + i;
            if ((h->type != EHCI) != pass ||
                (scanned && (h->ready || h->type == UHCI || (h->type == EHCI && usb11_only))))
                continue;
            if (h->type == EHCI && usb11_only) {
                say(ehci_init(h) ? "EHCI ports released to USB 1.1 companions\n"
                                 : "EHCI companion routing unavailable\n");
                continue;
            }
            h->ready = h->type == EHCI ? ehci_init(h) : h->type == OHCI ? ohci_init(h) : uhci_init(h);
            h->enum_blocked = false;
            if (!h->ready || trace_usb_scan) {
                say(host_name(h->type));
                say(h->ready ? " ready\n" : " unavailable\n");
            }
        }
    delay(100);
    for (unsigned pass = 0; pass < 2; pass++)
        for (unsigned i = 0; i < nh; i++) {
            struct host *h = hosts + i;
            if (!h->ready || (h->type != EHCI) != pass)
                continue;
            h->watch_ports = h->last_connected = 0;
            u16 connected = h->type == OHCI ? ohci_connected_ports(h, scanned) : 0xffff;
            for (unsigned p = 0; p < h->ports && !h->enum_blocked && h->ready; p++) {
                if (nd == COUNT(devices) || !(connected & (1u << p)))
                    continue;
                int s = h->type == EHCI ? ehci_port(h, p) : h->type == OHCI ? ohci_port(h, p) : uhci_port(h, p);
                if ((s < 0 || !attach_device(h, p, s, NULL, 0)) && h->ready && !disable_root_port(h, p, false))
                    h->enum_blocked = true;
            }
        }
    /* Scanning appends children to the same bounded array. A hub is addressed
       before any of its children is reset to the default address. */
    for (unsigned i = 0; i < nd && nd < COUNT(devices); i++)
        if (devices[i].hub && devices[i].h->ready && !devices[i].h->enum_blocked)
            scan_hub(&devices[i]);
    bool needed[COUNT(hosts)] = {false};
    for (unsigned i = 0; i < nd; i++) {
        struct device *d = devices + i;
        if ((d->storage && publish(d)) || d->keyboard)
            needed[d->h - hosts] = true;
    }
    watching_ehci = false;
    for (unsigned i = 0; i < nh; i++) {
        struct host *h = hosts + i;
        if (watch_late && drive_count == initial_drives && h->type == EHCI && h->ready && h->watch_ports)
            watching_ehci = true;
        if (h->type == OHCI && h->ready && !needed[i]) {
            ohci_idle(h);
            debug_puts("OHCI idle, DMA off (suspended)\n");
        }
    }
#ifdef SECTORZERO_FULL_TRACE
    trace_usb_scan = false;
#endif
#ifdef SECTORZERO_DEBUG
    unsigned keyboards = 0;
    for (unsigned i = 0; i < nd; i++)
        if (devices[i].keyboard && devices[i].h->ready)
            keyboards++;
    trace_menu_scan(keyboards);
#endif
    scanned = true;
    if (watching_ehci) {
        watch_end = deadline(WATCH_MS);
        next_sample = deadline(SAMPLE_MS);
    }
}

/* Called by the idle menu. Two connected samples qualify a port for one
   rescan. Explicit R starts a new observation window. */
bool usb_late_attach(void)
{
    if (!watching_ehci || !expired(next_sample))
        return false;
    if (expired(watch_end)) {
        watching_ehci = false;
        return false;
    }
    next_sample = deadline(SAMPLE_MS);
    for (unsigned i = 0; i < nh; i++) {
        struct host *h = &hosts[i];
        if (h->type != EHCI || !h->ready || !h->watch_ports)
            continue;
        u16 connected = ehci_watch_sample(h);
        if (connected & h->last_connected) {
            watching_ehci = false;
            debug_field("Late EHCI device on PCI ", h->pci);
            debug_field(" port mask ", connected & h->last_connected);
            debug_puts("\n");
            return true;
        }
        h->last_connected = connected;
    }
    return false;
}
bool usb_read(unsigned n, u32 lba, unsigned count, void *buf)
{
#ifdef SECTORZERO_FULL_TRACE
    read_error.phase = NULL;
#endif
    if (n >= nd || !count || count > 65535)
        return false;
    unsigned size = 0;
    for (unsigned i = 0; i < drive_count; i++)
        if (usb_drive(drives[i].kind) && drives[i].id == n)
            size = drives[i].block;
    if (!size)
        return false;
    u8 cmd[10] = {0x28, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, count >> 8, count};
    struct device *d = devices + n;
    for (int retry = 0; retry < 2 && d->h->ready; retry++) {
        if (scsi(d, cmd, sizeof cmd, buf, count * size) >= 0)
            return true;
        if (d->cbi_status.packet) {
            /* UFI may reject a retry until REQUEST SENSE clears the error. */
            u8 sense[18];
            request_sense(d, sense);
        }
    }
    return false;
}
static void stop_host(struct host *h)
{
    if (h->type == EHCI)
        ehci_stop(h);
    else if (h->type == OHCI)
        ohci_stop(h);
    else {
        outw(h->base, 0);
        pci_write(h->pci, 4, (pci_read(h->pci, 4) & 0xffff) & ~4u);
        (void)pci_read(h->pci, 4);
        h->ready = false;
    }
}

void usb_shutdown(void)
{
    /* Stop DMA on every owned controller before switching port routing.
       Handoff may already have stopped a host that the BIOS will need. */
    for (unsigned i = 0; i < nh; i++)
        if (hosts[i].ready || hosts[i].reset_on_reboot)
            stop_host(&hosts[i]);
    for (unsigned i = 0; i < nh; i++) {
        struct host *h = &hosts[i];
        if (!h->reset_on_reboot)
            continue;
        if (h->type == EHCI)
            ehci_release_ports(h);
        else if (h->type == UHCI)
            uhci_reset_for_reboot(h);
    }
}

bool usb_finish(int keep_device)
{
    /* Do not carry a held menu selection into the guest as a repeat. */
    repeat.device = NULL;
    bool keyboard_host[COUNT(hosts)] = {false}, have_keyboard = false;
    for (unsigned i = 0; i < nd; i++)
        if (devices[i].keyboard && devices[i].h->ready) {
            keyboard_host[devices[i].h - hosts] = true;
            have_keyboard = true;
        }
    for (unsigned i = 0; i < nh; i++) {
        struct host *h = hosts + i;
        if (!h->ready || keyboard_host[i] || (keep_device >= 0 && devices[keep_device].h == h))
            continue;
        stop_host(h);
    }
    return have_keyboard;
}
void usb_menu_label(unsigned id, bool optical)
{
    const struct device *d = devices + id;
    if (optical)
        show_cd_name(d->storage_name);
    else
        say(d->storage_name[0] ? d->storage_name : "Disk");
    show_location(d);
}
static u8 locks;
extern u16 usb_shift_flags;

static bool held(const u8 *keys, u8 code)
{
    for (unsigned i = 0; i < 6; i++)
        if (keys[i] == code)
            return true;
    return false;
}

/* USB frame counters run at 1 kHz even while a BIOS client is idle.
   Use the low eleven bits common to all three controllers. */
static u16 keyboard_frame(struct host *h)
{
    if (h->type == UHCI)
        return inw(h->base + 6) & 0x7ff;
    if (h->type == EHCI)
        return (reg(h, 0x0c) >> 3) & 0x7ff;
    return reg(h, 0x3c) & 0x7ff;
}

static bool keyboard_connected(struct device *d)
{
    struct host *h = d->h;
    if (!h->ready)
        return false;
    /* A hub can remain on the root port after the keyboard was unplugged. */
    while (d->parent) {
        int status = hub_status(d->parent, d->hub_port);
        if (status < 0 || (status & (HUB_CONNECTED | HUB_ENABLED)) != (HUB_CONNECTED | HUB_ENABLED))
            return false;
        d = d->parent;
    }
    if (h->type == UHCI)
        return (inw(h->base + 16 + 2 * d->port) & 5) == 5;
    if (h->type == EHCI)
        return (reg(h, 0x44 + 4 * d->port) & 5) == 5;
    return (reg(h, 0x54 + 4 * d->port) & 3) == 3;
}

static void time_repeat(u16 frame, u16 wait)
{
    repeat.frame = frame;
    repeat.wait = wait;
    repeat.bios_tick = bios_ticks();
}

void usb_set_typematic(void)
{
    /* INT 16h AX=0305h uses the AT keyboard's delay and rate encoding. */
    u8 rate = regs.b & 31;
    if ((regs.a & 0xff) == 0) {
        repeat_delay = DEFAULT_DELAY_MS;
        repeat_period = DEFAULT_PERIOD_MS;
    } else {
        repeat_delay = 250 * (1 + ((regs.b >> 8) & 3));
        unsigned units = (8 + (rate & 7)) << (rate >> 3);
        repeat_period = (1000 * units + 120) / 240;
    }
    if (repeat.device && repeat.device->h->ready)
        time_repeat(keyboard_frame(repeat.device->h), repeat_delay);
    trace_typematic(queued_count);
}

static void enqueue_key(u16 key)
{
    queued[(queue_head + queued_count) % COUNT(queued)] = key;
    queued_count++;
    trace_key_queued();
}

static void repeat_key(void)
{
    struct device *d = repeat.device;
    if (!d || queued_count)
        return;
    u16 frame = 0;
    if (d->h->ready) {
        frame = keyboard_frame(d->h);
        /* A client may go an entire 2048 ms frame cycle without polling.
           The BIOS tick disambiguates long gaps when IRQ0 is running. */
        if (((frame - repeat.frame) & 0x7ff) < repeat.wait && bios_ticks_since(bios_ticks(), repeat.bios_tick) < 38)
            return;
    }
    if (!keyboard_connected(d)) {
        repeat.device = NULL;
        memset(d->held, 0, sizeof d->held);
        d->modifiers = 0;
        return;
    }
    u16 key = hid_bios_key(repeat.usage, d->modifiers, locks);
    if (key) {
        trace_hid_event('*', repeat.usage);
        enqueue_key(key);
    }
    time_repeat(frame, repeat_period);
}

static void accept_keyboard_report(struct device *d, const u8 report[8])
{
    d->modifiers = report[0];
    const u8 *keys = report + 2;
    bool rollover = held(keys, 1) || held(keys, 2) || held(keys, 3);
    if (d == repeat.device && (rollover || !held(keys, repeat.usage)))
        repeat.device = NULL;
    if (rollover)
        return;
#ifdef SECTORZERO_FULL_TRACE
    for (unsigned j = 0; j < COUNT(d->held); j++)
        if (d->held[j] && !held(keys, d->held[j]))
            trace_hid_event('-', d->held[j]);
#endif
    if (held(keys, 0x39) && !held(d->held, 0x39))
        locks ^= 0x40; /* Caps Lock */
    if (held(keys, 0x53) && !held(d->held, 0x53))
        locks ^= 0x20; /* Num Lock */
    for (unsigned j = 0; j < COUNT(d->held); j++) {
        if (!keys[j] || held(d->held, keys[j]))
            continue;
        u8 usage = keys[j];
        if ((usage == 0x4c || usage == 0x63) && (report[0] & 0x11) && (report[0] & 0x44))
            reboot_to_firmware();
        u16 key = hid_bios_key(usage, report[0], locks);
        trace_hid_event('+', usage);
        if (key) {
            enqueue_key(key);
            repeat.device = d;
            repeat.usage = usage;
            time_repeat(keyboard_frame(d->h), repeat_delay);
        }
    }
    memcpy(d->held, keys, sizeof d->held);
}

static void poll_keyboards(void)
{
    static u32 next_poll;
    bool due = expired(next_poll);
    if (!due && !buffered_keyboards)
        return;
    if (due)
        next_poll = deadline(15);
    for (unsigned i = 0; i < nd; i++) {
        struct device *d = &devices[i];
        if (!d->keyboard || (!due && !d->key_queue))
            continue;
        unsigned limit = d->key_queue ? UHCI_KEY_REPORTS : 1;
        for (unsigned j = 0; j < limit; j++) {
            /* A single report can introduce up to six new keys. */
            if (COUNT(queued) - queued_count < COUNT(d->held))
                break;
            u8 report[8];
            int size = d->key_queue ? uhci_keyboard_report(d, report)
                                    : transfer(d, &d->key, IN, report, sizeof report, true, NULL);
            if (due || size >= 0)
                trace_hid_poll(d, report, size);
            if (size != sizeof report)
                break;
            accept_keyboard_report(d, report);
        }
    }
    /* Drain real transitions first, including any buffered release. */
    if (due || (repeat.device && repeat.device->key_queue))
        repeat_key();
    u8 mods = 0;
    for (unsigned i = 0; i < nd; i++)
        mods |= devices[i].modifiers;
    /* INT 16h AH=12h: low byte has combined Ctrl/Alt and individual
       Shift keys; high byte distinguishes left and right Ctrl/Alt. */
    usb_shift_flags = locks | (mods & 2) | ((mods >> 5) & 1) | ((mods & 0x11) ? 4 : 0) | ((mods & 0x44) ? 8 : 0) |
                      ((mods & 1) << 8) | ((mods & 4) << 7) | ((mods & 0x10) << 6) | ((mods & 0x40) << 5);
}

u16 usb_bios_key(bool consume)
{
    poll_keyboards();
    if (!queued_count) {
        trace_keyboard_call(0, 0);
        return 0;
    }
    u16 key = queued[queue_head];
    if (consume) {
        queue_head = (queue_head + 1) % COUNT(queued);
        queued_count--;
    }
    trace_keyboard_call(key, queued_count);
    return key;
}
