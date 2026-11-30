#include "debug.h"
#include "usb.h"

/* The resident service already owns the real/protected-mode trampoline.
   Calling BIOS video here would reuse the interrupted client's registers. */
enum { COLS = 80 };
static volatile u16 *page, *cell;
extern u8 resident_keyboard;

#ifdef SECTORZERO_FULL_TRACE
static unsigned reads;
static bool reading;
static u16 first_error[COLS];
static unsigned read_width, error_width;
static bool have_registers;
static u32 command, overlay, pci_state, async_list;
static u8 pci_latency;
static u16 frame_before, frame_after;
#endif

static void row(unsigned index)
{
    cell = page + index * COLS;
}

static void text(const char *s)
{
    while (*s)
        *cell++ = 0x1f00 | (u8)*s++;
}

static void number(u32 value, unsigned digits)
{
    while (digits--)
        *cell++ = 0x1f00 | "0123456789abcdef"[(value >> (4 * digits)) & 15];
}

#ifdef SECTORZERO_FULL_TRACE
static void state(const char *s)
{
    volatile u16 *end = cell + 6;
    text(s);
    while (cell < end)
        *cell++ = 0x1f20;
}

static void show_registers(void)
{
    row(3);
    text("SZREG CMD=");
    number(command, 8);
    text(" FR=");
    number(frame_before, 4);
    text(">");
    number(frame_after, 4);
    text(" QH=");
    number(overlay, 8);
    text(" PCI=");
    number(pci_state, 8);
    text(" AS=");
    number(async_list, 8);
    text(" LT=");
    number(pci_latency, 2);
    while (cell < page + 4 * COLS)
        *cell++ = 0x1f20;
}

#endif

static bool text_page(unsigned rows)
{
    u8 mode = *(volatile u8 *)0x449;
    u16 offset = *(volatile u16 *)0x44e;
    if ((mode != 2 && mode != 3 && mode != 7) || *(volatile u16 *)0x44a != COLS || offset > 0x8000 - rows * COLS * 2)
        return false;
    page = (volatile u16 *)((mode == 7 ? 0xb0000u : 0xb8000u) + offset);
    return true;
}

#ifdef SECTORZERO_FULL_TRACE
void trace_read(u8 fn, u64 lba, unsigned count, u32 dest)
{
    static bool announced;
    if (!announced) {
        serial("Sector Zero: first INT 13h read\n");
        announced = true;
    }
    if (!text_page(4))
        return;
    reading = true;
    /* The loader may have scrolled the text page since the previous read. */
    for (unsigned i = 0; i < error_width; i++)
        page[2 * COLS + i] = first_error[i];
    if (have_registers)
        show_registers();
    row(0);
    text("SZ13 ");
    state("READ");
    text("#");
    number(++reads, 4);
    text(" AH=");
    number(fn, 2);
    text(" LBA=");
    number(lba >> 32, 8);
    number(lba, 8);
    text(" N=");
    number(count, 4);
    text(" DST=");
    number(dest, 8);
    read_width = cell - page;
}

static void remember_error(void)
{
    error_width = cell - (page + 2 * COLS);
    for (unsigned i = 0; i < error_width; i++)
        first_error[i] = page[2 * COLS + i];
}

void trace_result(const char *result, bool failed)
{
    if (!reading)
        return;
    cell = page + 5; /* state field on the INT 13h line */
    state(result);
    if (failed && !error_width) {
        row(2);
        text("SZERR ");
        for (unsigned i = 5; i < read_width; i++)
            *cell++ = page[i];
        remember_error();
    }
    reading = false;
}

static void transfer_line(unsigned index, const char *phase, u8 ep, u32 bytes, u32 token, u32 status)
{
    row(index);
    text(index == 1 ? "SZHC " : "SZERR ");
    state(phase);
    text("EP=");
    number(ep, 2);
    text(" LEN=");
    number(bytes, 4);
    text(" TOKEN=");
    number(token, 8);
    text(" STS=");
    number(status, 8);
}

void trace_ehci(const char *phase, const struct transfer *t, u32 token, bool failed, u16 first_frame, u32 overlay_token)
{
    if (!reading || t->periodic)
        return;
    u8 ep = t->p->ep | (t->token == IN ? 0x80 : 0);
    u32 status = reg(t->d->h, 4);
    if (failed && !error_width) {
        command = reg(t->d->h, 0);
        frame_before = first_frame;
        frame_after = reg(t->d->h, 0x0c);
        overlay = overlay_token;
        pci_state = pci_read(t->d->h->pci, 4);
        async_list = reg(t->d->h, 0x18);
        pci_latency = pci_read(t->d->h->pci, 0x0c) >> 8;
        have_registers = true;
        show_registers();
    }
    transfer_line(1, phase, ep, t->len, token, status);
    if (failed && !error_width) {
        transfer_line(2, phase, ep, t->len, token, status);
        text(" #");
        number(reads, 4);
        remember_error();
    }
}

#endif

/* The menu can lose input before the resident INT 16h service is installed. */
static struct {
    unsigned polls, reports;
    u8 last_usage;
    u32 next_draw;
} menu_hid;

void trace_menu_scan(unsigned keyboards)
{
    memset(&menu_hid, 0, sizeof menu_hid);
    say("Menu HID keyboards: ");
    hex(keyboards, 2);
    say("\n");
}

static void trace_menu_poll(const struct device *d, const u8 *report, int size)
{
    menu_hid.polls++;
    if (size == 8) {
        menu_hid.reports++;
        for (unsigned i = 2; i < 8; i++)
            if (report[i] > 3)
                menu_hid.last_usage = report[i];
    }
    if (menu_hid.polls != 1 && size != 8 && !expired(menu_hid.next_draw))
        return;
    menu_hid.next_draw = deadline(200);
    if (!text_page(1))
        return;
    row(0);
    text("SZMENU ");
    text(d->h->type == OHCI ? "OHCI" : d->h->type == EHCI ? "EHCI" : "UHCI");
    text(" P=");
    number(d->port + 1, 2);
    text(" POLL=");
    number(menu_hid.polls, 4);
    text(" OK=");
    number(menu_hid.reports, 4);
    text(" KEY=");
    number(menu_hid.last_usage, 2);
    text(d->h->ready ? " RUN " : " STOP");
}

#ifdef SECTORZERO_FULL_TRACE
/* Resident keyboard counters start at handoff. Keep a short history so a release
   report and the caller's next empty peek cannot hide a missed press. */
static struct {
    const struct device *source;
    u32 polls, reports, invalid, late, errors, last_error;
    u32 poll_tick, gap, max_gap, draw_tick;
    u32 calls, puts, peeks, gets;
    u8 raw[8], down[8];
    u16 read[6], typematic;
    struct {
        char kind;
        u8 usage;
    } events[12];
    u32 repeats;
    u8 last_repeat;
    bool changed;
} keyboard;

void trace_hid_poll(const struct device *d, const u8 *report, int size)
{
    if (!resident_keyboard) {
        trace_menu_poll(d, report, size);
        return;
    }
    u32 now = bios_ticks();
    if (keyboard.polls) {
        keyboard.gap = bios_ticks_since(now, keyboard.poll_tick);
        if (keyboard.gap > keyboard.max_gap)
            keyboard.max_gap = keyboard.gap;
    }
    keyboard.poll_tick = now;
    keyboard.polls++;
    if (!keyboard.source) {
        keyboard.source = d;
        keyboard.changed = true;
    }
    if (size == sizeof keyboard.raw) {
        keyboard.source = d;
        keyboard.reports++;
        memcpy(keyboard.raw, report, sizeof keyboard.raw);
        keyboard.changed = true;
        for (unsigned i = 2; i < sizeof keyboard.raw; i++)
            if (report[i] && report[i] <= 3) {
                keyboard.invalid++;
                break;
            }
    } else if (size >= 0)
        keyboard.invalid++;
}

void trace_hid_result(bool completed_late, u32 error)
{
    if (!resident_keyboard)
        return;
    if (completed_late)
        keyboard.late++;
    if (error) {
        keyboard.errors++;
        keyboard.last_error = error;
    }
}

void trace_hid_event(char kind, u8 usage)
{
    if (!resident_keyboard)
        return;
    if (kind == '+') {
        for (unsigned i = 1; i < COUNT(keyboard.down); i++)
            keyboard.down[i - 1] = keyboard.down[i];
        keyboard.down[COUNT(keyboard.down) - 1] = usage;
    } else if (kind == '*') {
        keyboard.repeats++;
        keyboard.last_repeat = usage;
    }
    for (unsigned i = 1; i < COUNT(keyboard.events); i++)
        keyboard.events[i - 1] = keyboard.events[i];
    keyboard.events[COUNT(keyboard.events) - 1].kind = kind;
    keyboard.events[COUNT(keyboard.events) - 1].usage = usage;
    keyboard.changed = true;
}

void trace_key_queued(void)
{
    if (resident_keyboard)
        keyboard.puts++;
}

static void field(const char *label, u32 value, unsigned digits)
{
    text(label);
    number(value, digits);
}

static void draw_keyboard(unsigned queued)
{
    if (!keyboard.source || !text_page(12))
        return;
    unsigned active = *(volatile u8 *)0x462 & 7;
    unsigned cursor = *(volatile u8 *)(0x451 + active * 2);
    unsigned top = cursor >= 4 && cursor <= 7 ? 8 : 4;
    const struct device *d = keyboard.source;
    row(top);
    text("SZKBD ");
    text(d->h->type == EHCI ? "EHCI" : d->h->type == OHCI ? "OHCI" : "UHCI");
    field(" P=", d->port + 1, 2);
    field(" EP=", 0x80 | d->key.ep, 2);
    field(" POLL=", keyboard.polls, 4);
    field(" OK=", keyboard.reports, 4);
    field(" GAP=", keyboard.gap, 4);
    field(" MAX=", keyboard.max_gap, 4);
    field(" LATE=", keyboard.late, 4);
    field(" ERR=", keyboard.errors, 4);

    row(top + 1);
    text("SZHID RAW=");
    for (unsigned i = 0; i < COUNT(keyboard.raw); i++)
        number(keyboard.raw[i], 2);
    text(" DOWN=");
    for (unsigned i = 0; i < COUNT(keyboard.down); i++)
        number(keyboard.down[i], 2);
    field(" BAD=", keyboard.invalid, 4);
    field(" EC=", keyboard.last_error, 8);
    field(" CALL=", keyboard.calls, 4);

    row(top + 2);
    field("SZ16 PUT=", keyboard.puts, 4);
    field(" PEEK=", keyboard.peeks, 4);
    field(" GET=", keyboard.gets, 4);
    field(" Q=", queued, 2);
    text(" READ=");
    for (unsigned i = 0; i < COUNT(keyboard.read); i++)
        field(i ? " " : "", keyboard.read[i], 4);
    field(" TM=", keyboard.typematic, 4);

    row(top + 3);
    field("SZKEY RPT=", keyboard.repeats, 4);
    field(" LAST=", keyboard.last_repeat, 2);
    text(" EVT=");
    for (unsigned i = 0; i < COUNT(keyboard.events); i++) {
        char kind = keyboard.events[i].kind;
        if (kind) {
            *cell++ = 0x1f00 | kind;
            number(keyboard.events[i].usage, 2);
            text(" ");
        } else
            text("    ");
    }
}

void trace_typematic(unsigned queued)
{
    keyboard.typematic = regs.a;
    draw_keyboard(queued);
}

void trace_keyboard_call(u16 key, unsigned queued)
{
    if (!resident_keyboard)
        return;
    u8 fn = regs.a >> 8;
    keyboard.calls++;
    if (key && (fn == 0 || fn == 0x10)) {
        keyboard.gets++;
        for (unsigned i = 1; i < COUNT(keyboard.read); i++)
            keyboard.read[i - 1] = keyboard.read[i];
        keyboard.read[COUNT(keyboard.read) - 1] = key;
        keyboard.changed = true;
    } else if (key && (fn == 1 || fn == 0x11))
        keyboard.peeks++;

    /* Write directly to the text page on input and periodically while idle.
       No BIOS calls or synchronous serial messages from the keyboard hook. */
    u32 now = bios_ticks();
    if (keyboard.changed || bios_ticks_since(now, keyboard.draw_tick) >= 4) {
        keyboard.draw_tick = now;
        keyboard.changed = false;
        draw_keyboard(queued);
    }
}

#else
void trace_hid_poll(const struct device *d, const u8 *report, int size)
{
    if (!resident_keyboard)
        trace_menu_poll(d, report, size);
}
#endif
