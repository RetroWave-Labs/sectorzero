#include "debug.h"
#include "usb.h"

/* The resident service already owns the real/protected-mode trampoline.
   Calling BIOS video here would reuse the interrupted client's registers. */
enum { COLS = 80 };
static volatile u16 *page, *cell;
static unsigned reads;
static bool reading;
static u16 first_error[COLS];
static unsigned read_width, error_width;
static bool have_registers;
static u32 command, overlay, pci_state, async_list;
static u8 pci_latency;
static u16 frame_before, frame_after;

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

void trace_read(u8 fn, u64 lba, unsigned count, u32 dest)
{
    static bool announced;
    if (!announced) {
        serial("Sector Zero: first INT 13h read\n");
        announced = true;
    }
    u8 mode = *(volatile u8 *)0x449;
    u16 offset = *(volatile u16 *)0x44e;
    if ((mode != 2 && mode != 3 && mode != 7) || *(volatile u16 *)0x44a != COLS ||
        offset > 0x8000 - 4 * COLS * 2)
        return;
    page = (volatile u16 *)((mode == 7 ? 0xb0000u : 0xb8000u) + offset);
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

static void transfer_line(unsigned index, const char *phase, u8 ep, u32 bytes, u32 token,
                          u32 status)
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

void trace_ehci(const char *phase, const struct transfer *t, u32 token, bool failed,
                u16 first_frame, u32 overlay_token)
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
