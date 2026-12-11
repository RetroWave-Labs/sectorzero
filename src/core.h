#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#pragma GCC visibility push(hidden)
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#define PACK __attribute__((packed))
#define ALIGN(n) __attribute__((aligned(n)))
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
static inline void outb(u16 p, u8 v)
{
    __asm__ volatile("outb %0,%1" ::"a"(v), "Nd"(p));
}
static inline void outw(u16 p, u16 v)
{
    __asm__ volatile("outw %0,%1" ::"a"(v), "Nd"(p));
}
static inline void outl(u16 p, u32 v)
{
    __asm__ volatile("outl %0,%1" ::"a"(v), "Nd"(p));
}
static inline u8 inb(u16 p)
{
    u8 v;
    __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p));
    return v;
}
static inline u16 inw(u16 p)
{
    u16 v;
    __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p));
    return v;
}
static inline u32 inl(u16 p)
{
    u32 v;
    __asm__ volatile("inl %1,%0" : "=a"(v) : "Nd"(p));
    return v;
}
static inline void barrier(void)
{
    __asm__ volatile("" ::: "memory");
}
static inline u32 phys(const volatile void *p)
{
    return (u32)(uintptr_t)p;
}
void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);
struct regs {
    u32 a, b, c, d, si, di;
    u16 ds, es, flags;
} PACK;
extern struct regs regs;
extern u8 bios_op, boot_drive;
extern u32 resident_base, jump_address;
extern u16 jump_si;
void firmware(void);
void bios(u8 op);
void say(const char *);
void hex(u32 value, unsigned digits);
void serial(const char *);
static inline u32 bios_ticks(void)
{
    return *(volatile u32 *)0x46c;
}

static inline u32 bios_ticks_since(u32 now, u32 previous)
{
    /* The BIOS tick count resets at midnight. */
    return now >= previous ? now - previous : now + 0x1800b0 - previous;
}

/* Small POST ROMs can enable just the menu keyboard trace. */
#if defined(SECTORZERO_DEBUG) && !defined(SECTORZERO_MENU_TRACE_ONLY)
#define SECTORZERO_FULL_TRACE
#endif

#ifdef SECTORZERO_FULL_TRACE
#define scan_progress_begin(label) ((void)0)
#define scan_progress_end() ((void)0)
#else
void scan_progress_begin(const char *label);
void scan_progress_end(void);
#endif
void timer_init(void);
u32 ticks(void);
bool expired(u32);
u32 deadline(unsigned ms);
void delay(unsigned ms);
_Noreturn void reboot_to_firmware(void);
u32 pci_read(u16 id, u8 off);
void pci_write8(u16 id, u8 off, u8);
void pci_write(u16 id, u8 off, u32);
void pci_write16(u16 id, u8 off, u16);
void usb_scan(bool watch_late);
bool usb_late_attach(void);
void usb_shutdown(void);
bool usb_finish(int keep_device);
void usb_menu_label(unsigned id, bool optical);
u16 usb_bios_key(bool consume);
enum { KEY_UP = 0x100, KEY_DOWN };
enum { BIOS_DISK, USB_DISK, USB_CD, USB_FLOPPY, BIOS_CD, RAM_DISK, BIOS_FLOPPY };
static inline bool usb_drive(unsigned kind)
{
    return kind >= USB_DISK && kind <= USB_FLOPPY;
}
enum { ISO_VOLUME_ID_BYTES = 32 };
extern u32 ram_start, ram_bytes;
struct drive {
    u8 kind, id;
    u16 block;
    u64 blocks;
    bool edd;
};
extern struct drive drives[32];
extern unsigned drive_count;
bool read_blocks(const struct drive *, u32 lba, unsigned count, void *);
bool probe_cd_volume(const struct drive *, char *name);
void show_cd_name(const char *name);
bool usb_read(unsigned dev, u32 lba, unsigned count, void *);
void console_init(void);
bool console_menu_begin(bool update, unsigned visible_rows);
void console_menu_row(unsigned above);
void console_menu_end(bool update);
enum a20_state { A20_UNAVAILABLE, A20_ENABLED, A20_PORT92, A20_BIOS };
enum a20_state enable_a20(void);
void restore_a20(enum a20_state state);
int get_key(void);
void menu(void);
void service(void);
