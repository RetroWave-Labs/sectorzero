#include "core.h"

void *memset(void *to, int value, size_t size)
{
    u8 *p = to;
    while (size--)
        *p++ = value;
    return to;
}
void *memcpy(void *to, const void *from, size_t size)
{
    u8 *d = to;
    const u8 *s = from;
    while (size--)
        *d++ = *s++;
    return to;
}
void bios(u8 op)
{
    bios_op = op;
    firmware();
}

static bool uart, vga;
enum { UART_BASE_BAUD = 115200 };
static u16 uart_base = 0x3f8;
static unsigned uart_timeout_ms;
static bool menu_visible, drawing_menu;
static u8 menu_page;
static u16 menu_cursor, menu_columns, menu_left;
static u16 previous;
static u32 elapsed;
static u16 counter(void)
{
    outb(0x43, 0x80); /* latch channel 2 */
    u16 lo = inb(0x42);
    return lo | ((u16)inb(0x42) << 8);
}
void timer_init(void)
{
    outb(0x61, (inb(0x61) & ~2u) | 1);
    outb(0x43, 0xb4);
    outb(0x42, 0);
    outb(0x42, 0);
    previous = counter();
}
u32 ticks(void)
{
    u16 now = counter();
    elapsed += (u16)(previous - now);
    previous = now;
    return elapsed;
}
u32 deadline(unsigned ms)
{
    return ticks() + ms * 1194;
}
#ifndef SECTORZERO_FULL_TRACE
static bool spinning, scan_message;
static unsigned spin_frame;
static u32 next_frame;

/* Leave both cursors on the animation cell. Updating VGA memory directly
   avoids entering the BIOS while a controller transaction is outstanding. */
static void draw_frame(char c)
{
    char frame[] = {c, '\b', 0};
    serial(frame);
    if (!vga)
        return;
    u8 mode = *(volatile u8 *)0x449, page = *(volatile u8 *)0x462;
    u16 cols = *(volatile u16 *)0x44a;
    if ((mode > 3 && mode != 7) || page >= 8 || !cols)
        return;
    u16 cursor = *(volatile u16 *)(0x450 + 2 * page);
    unsigned col = cursor & 255, row = cursor >> 8;
    unsigned offset = *(volatile u16 *)0x44e + 2 * (row * cols + col);
    if (col < cols && offset < 0x8000)
        *(volatile u8 *)((mode == 7 ? 0xb0000u : 0xb8000u) + offset) = c;
}

static void animate_scan(u32 now)
{
    if (spinning && !scan_message && (int32_t)(now - next_frame) >= 0) {
        next_frame = now + 125 * 1194;
        draw_frame("|/-\\"[spin_frame++ % 4]);
    }
}

void scan_progress_begin(const char *label)
{
    say(label);
    spin_frame = 0;
    next_frame = ticks();
    scan_message = false;
    spinning = true;
    animate_scan(next_frame);
}

void scan_progress_end(void)
{
    spinning = false;
    draw_frame(' ');
    say("\n");
}
#endif

bool expired(u32 end)
{
    u32 now = ticks();
#ifndef SECTORZERO_FULL_TRACE
    animate_scan(now);
#endif
    return (int32_t)(now - end) >= 0;
}
void delay(unsigned ms)
{
    u32 end = deadline(ms);
    while (!expired(end)) {
    }
}

static volatile u8 a20_probe;
static bool a20_enabled(void)
{
    volatile u8 *high = (volatile u8 *)(phys(&a20_probe) + 0x100000);
    u8 original = a20_probe, upper = *high;
    a20_probe = (u8)~upper;
    bool enabled = *high == upper;
    a20_probe = original;
    return enabled;
}
static void bios_a20(bool enable)
{
    struct regs caller = regs;
    regs.a = 0x2400 + enable;
    bios(0x15);
    regs = caller;
}

enum a20_state enable_a20(void)
{
    if (a20_enabled())
        return A20_ENABLED;
    u8 gate = inb(0x92);
    if (gate != 0xff && !(gate & 2)) {
        outb(0x92, (gate & ~1u) | 2);
        if (a20_enabled())
            return A20_PORT92;
        outb(0x92, gate & ~1u);
    }
    bios_a20(true);
    return a20_enabled() ? A20_BIOS : A20_UNAVAILABLE;
}
void restore_a20(enum a20_state state)
{
    if (state == A20_PORT92)
        outb(0x92, inb(0x92) & ~3u);
    else if (state == A20_BIOS)
        bios_a20(false);
}
static void put_serial(char c)
{
    if (!uart)
        return;
    u32 end = deadline(uart_timeout_ms);
    while (!(inb(uart_base + 5) & 0x20))
        if ((int32_t)(ticks() - end) >= 0)
            return;
    outb(uart_base, c);
}
void serial(const char *s)
{
    while (*s) {
        if (*s == '\n')
            put_serial('\r');
        put_serial(*s++);
    }
}

/* The line below the menu is the origin for all in-place updates. Keep
   each menu entry on one physical line even on a narrow terminal. */
bool console_menu_begin(bool update, unsigned visible_rows)
{
    update = update && menu_visible;
    if (vga) {
        menu_page = *(volatile u8 *)0x462 & 7;
        menu_cursor = *(volatile u16 *)(0x450 + 2 * menu_page);
        menu_columns = *(volatile u16 *)0x44a;
        menu_left = menu_columns;
        if ((menu_cursor >> 8) < visible_rows + 1)
            update = false;
    }
    drawing_menu = true;
    serial("\033[?7l");
    if (update)
        serial("\0337");
    return update;
}

static void vga_position(u16 cursor)
{
    regs.a = 0x0200;
    regs.b = menu_page << 8;
    regs.d = cursor;
    bios(0x10);
}

void console_menu_row(unsigned above)
{
    /* At most one screenful of entries plus the help line. */
    char move[] = "\033[00A\r\033[K";
    move[2] = '0' + above / 10;
    move[3] = '0' + above % 10;
    serial("\0338");
    serial(move);
    if (vga) {
        vga_position(((menu_cursor >> 8) - above) << 8);
        regs.a = 0x0920; /* fill this row without moving the BIOS cursor */
        regs.b = (menu_page << 8) | 7;
        regs.c = menu_columns;
        bios(0x10);
        menu_left = menu_columns;
    }
}

void console_menu_end(bool update)
{
    if (update) {
        serial("\0338");
        if (vga)
            vga_position(menu_cursor);
    }
    serial("\033[?7h");
    drawing_menu = false;
    menu_visible = true;
}

static void console_write(const char *s)
{
    serial(s);
    if (!vga)
        return;
    while (*s) {
        char c = *s++;
        unsigned attr = drawing_menu ? (menu_page << 8) | 7 : 7;
        if (c == '\n') {
            regs.a = 0xe0d;
            regs.b = attr;
            bios(0x10);
            menu_left = menu_columns;
        } else if (drawing_menu) {
            /* BIOS teletype wraps as soon as it writes the last column. */
            if (menu_left <= 1)
                continue;
            menu_left--;
        }
        regs.a = 0xe00 | (u8)c;
        regs.b = attr;
        bios(0x10);
    }
}
void say(const char *s)
{
    menu_visible = false;
#ifndef SECTORZERO_FULL_TRACE
    if (spinning && *s) {
        if (!scan_message) {
            draw_frame(' ');
            console_write("\n");
        }
        const char *end = s;
        while (*end)
            end++;
        scan_message = end[-1] != '\n';
    }
#endif
    console_write(s);
}
void hex(u32 n, unsigned digits)
{
    char buf[9];
    if (digits > 8)
        digits = 8;
    buf[digits] = 0;
    while (digits) {
        buf[--digits] = "0123456789abcdef"[n & 15];
        n >>= 4;
    }
    say(buf);
}
_Noreturn void reboot_to_firmware(void)
{
    usb_shutdown();
    /* Firmware owns USB again after reset. Request a full POST so it
       can enumerate the keyboard before handing off to a PXE menu. */
    *(volatile u16 *)0x472 = 0;
    u32 end = deadline(50);
    u8 status;
    do {
        status = inb(0x64);
        if (status == 0xff)
            break;
        if (!(status & 2)) {
            outb(0x64, 0xfe); /* pulse the i8042 reset line */
            delay(50);
            break;
        }
    } while (!expired(end));

    /* PCs without an i8042 can reset on CPU shutdown (triple fault). */
    const struct {
        u16 limit;
        u32 base;
    } PACK empty_idt = {0, 0};
    __asm__ volatile("cli; lidt %0; int3" : : "m"(empty_idt) : "memory");
    for (;;)
        __asm__ volatile("hlt");
}

static void pci_select(u16 id, u8 off)
{
    outl(0xcf8, 0x80000000u | ((u32)id << 8) | (off & 0xfc));
}
u32 pci_read(u16 id, u8 off)
{
    pci_select(id, off);
    return inl(0xcfc);
}
void pci_write8(u16 id, u8 off, u8 v)
{
    pci_select(id, off);
    outb(0xcfc + (off & 3), v);
}
void pci_write(u16 id, u8 off, u32 v)
{
    pci_select(id, off);
    outl(0xcfc, v);
}
void pci_write16(u16 id, u8 off, u16 v)
{
    pci_select(id, off);
    outw(0xcfc + (off & 2), v);
}
/* Scan configured PCI buses. Visit each bus only once. */
static u8 buses[256];
void visit_pci(void (*visit)(u16, u32))
{
    memset(buses, 0, sizeof buses);
    buses[0] = 1;
    for (unsigned bus = 0; bus < 256; bus++)
        if (buses[bus])
            for (unsigned slot = 0; slot < 32; slot++) {
                u16 id = (bus << 8) | (slot << 3);
                if ((pci_read(id, 0) & 0xffff) == 0xffff)
                    continue;
                unsigned functions = (pci_read(id, 0xc) & 0x800000) ? 8 : 1;
                for (unsigned f = 0; f < functions; f++) {
                    if ((pci_read(id + f, 0) & 0xffff) == 0xffff)
                        continue;
                    u32 cls = pci_read(id + f, 8) >> 8;
                    if ((cls >> 8) == 0x0604)
                        buses[(pci_read(id + f, 0x18) >> 8) & 255] = 1;
                    visit(id + f, cls);
                }
            }
}
static void display(u16 id, u32 cls)
{
    (void)id;
    if ((cls >> 8) == 0x0300 || (cls >> 8) == 0x0001)
        vga = true;
}
/* A ttyS port alone uses the default baud. A zero divisor rejects the option. */
static u16 serial_divisor(const char *arg, const char *end)
{
    if (arg == end)
        return 1;
    if (*arg++ != ',')
        return 0;
    if (end - arg >= 2 && end[-2] == 'n' && end[-1] == '8')
        end -= 2;
    unsigned baud = 0;
    while (arg < end) {
        unsigned digit = *arg++ - '0';
        if (digit > 9)
            return 0;
        baud = baud * 10 + digit;
        if (baud > UART_BASE_BAUD)
            return 0;
    }
    if (!baud || UART_BASE_BAUD % baud || UART_BASE_BAUD / baud > 0xffff)
        return 0;
    return UART_BASE_BAUD / baud;
}

static void uart_init(void)
{
    extern const char boot_cmdline[];
    static const u16 ports[] = {0x3f8, 0x2f8, 0x3e8, 0x2e8};
    u16 divisor = 1;
    const char *arg = boot_cmdline;
    while (*arg) {
        while (*arg && (u8)*arg <= ' ')
            arg++;
        const char *end = arg;
        while ((u8)*end > ' ')
            end++;
        const char *prefix = "console=ttyS";
        while (*prefix && *arg == *prefix) {
            arg++;
            prefix++;
        }
        if (!*prefix && *arg >= '0' && *arg <= '3') {
            u16 value = serial_divisor(arg + 1, end);
            if (value) {
                uart_base = ports[*arg - '0'];
                divisor = value;
            }
        }
        arg = end;
    }
    /* Allow a full 8N1 character time even at a low baud rate. */
    uart_timeout_ms = 20 + 10000u * divisor / UART_BASE_BAUD;
    outb(uart_base + 3, 0x80);
    outb(uart_base, divisor & 0xff);
    outb(uart_base + 1, divisor >> 8);
    outb(uart_base + 3, 3);
    outb(uart_base + 1, 0);
    outb(uart_base + 2, 7);
    outb(uart_base + 4, 3);
    uart = inb(uart_base + 5) != 0xff;
}

void console_init(void)
{
    uart_init();
    /* ISA VGA adapters can provide a video option ROM without any PCI function. */
    const volatile u16 *vector = (volatile u16 *)(0x10 * 4);
    u32 video_entry = ((u32)vector[1] << 4) + vector[0];
    vga = video_entry >= 0xc0000 && video_entry < 0xe0000 && *(volatile u16 *)0xc0000 == 0xaa55;
    visit_pci(display);
}
static int menu_key(u16 key)
{
    u8 scan = key >> 8, ascii = key;
    if (scan == 72)
        return KEY_UP;
    if (scan == 80)
        return KEY_DOWN;
    return ascii == 0xe0 ? 0 : ascii;
}

#ifdef SECTORZERO_DEBUG
static void trace_menu_keyboard(bool native_usb)
{
    static int previous = -1;
    if (previous != native_usb) {
        say(native_usb ? "Menu keyboard: USB HID\n" : "Menu keyboard: BIOS INT 16h\n");
        previous = native_usb;
    }
}
#else
#define trace_menu_keyboard(native_usb) ((void)0)
#endif

int get_key(void)
{
    static unsigned state;
    static u32 end;
    if (uart && (inb(uart_base + 5) & 1)) {
        int c = inb(uart_base);
        if (state == 1 && (c == '[' || c == 'O')) {
            state = 2;
            end = deadline(80);
            return 0;
        }
        if (state == 2) {
            state = 0;
            return c == 'A' ? KEY_UP : c == 'B' ? KEY_DOWN : 0;
        }
        state = 0;
        if (c == 27) {
            state = 1;
            end = deadline(80);
            return 0;
        }
        return c;
    }
    if (state && expired(end))
        state = 0;
    int key = menu_key(usb_bios_key(true));
    if (key) {
        trace_menu_keyboard(true);
        return key;
    }
    if (vga) {
        regs.a = 0x0100;
        bios(0x16);
        if (!(regs.flags & 0x40)) {
            regs.a = 0;
            bios(0x16);
            key = menu_key(regs.a);
            if (key)
                trace_menu_keyboard(false);
            return key;
        }
    }
    return 0;
}
