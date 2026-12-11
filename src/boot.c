#include "core.h"
#include "debug.h"

#define BANNER "Sector Zero " SECTORZERO_VERSION

struct drive drives[32];
unsigned drive_count;
extern u8 virtual_id, local_cd, disk_count, shift_bios_disks, resident_keyboard, resident_end[];
extern u8 floppy_count, swap_floppies;
static bool boot_b_as_b;
static struct drive selected;
static u8 last_status;
struct dap {
    u8 size, pad;
    u16 count, off, seg;
    u64 lba;
} PACK;
struct parameters {
    u16 len, flags;
    u32 cyl, heads, spt;
    u64 blocks;
    u16 size;
} PACK;
struct partition {
    u8 active, first[3], type, last[3];
    u32 start, length;
} PACK;
struct cdstatus {
    u8 size, media, drive, controller;
    u32 lba;
    u16 device, buffer, segment, count;
    u8 last_cylinder, sectors_per_track, last_head;
} PACK;
static struct cdstatus cd;
/* El Torito media types 1..3 all have 80 cylinders and two heads. */
static const u8 floppy_spt[] = {0, 15, 18, 36, 9};
static const u8 floppy_bios_type[] = {0, 2, 4, 5, 3};
static u8 diskette_format;
static u8 floppy_params[] = {0xaf, 2, 37, 2, 0, 0x1b, 0xff, 0x54, 0xf6, 15, 8};
static u8 saved_floppy_equipment;
static u8 sector[2048] ALIGN(16);
static u8 local_buffer[2048] ALIGN(16);
enum { ATA_MODEL_BYTES = 40 };
static char bios_models[8][ATA_MODEL_BYTES + 1];        /* indexed by DL - 80h */
static char bios_cd_labels[4][ISO_VOLUME_ID_BYTES + 1]; /* indexed by DL - E0h */
enum { ISO_FIRST_DESCRIPTOR = 16, ISO_DESCRIPTOR_LIMIT = 64 };

static void *farptr(u16 seg, u16 off)
{
    return (void *)(((u32)seg << 4) + off);
}
static bool disk_bios(u8 id, unsigned fn)
{
    regs.a = fn << 8;
    regs.d = id;
    bios(0x13);
    return !(regs.flags & 1);
}
static void read_bios_model(u8 id)
{
    memset(local_buffer, 0, 512);
    regs = (struct regs){.es = phys(local_buffer) >> 4, .b = phys(local_buffer) & 15};
    if (!disk_bios(id, 0x25) || (regs.a & 0xff00))
        return;

    /* ATA IDENTIFY words 27..46 store the first character in the high byte. */
    char *model = bios_models[id - 0x80];
    unsigned len = 0;
    for (unsigned i = 0; i < ATA_MODEL_BYTES; i++) {
        u8 c = local_buffer[2 * 27 + (i ^ 1)];
        if (!c)
            break;
        if (c < ' ' || c > '~') {
            len = 0;
            break;
        }
        if (len || c != ' ')
            model[len++] = c;
    }
    while (len && model[len - 1] == ' ')
        len--;
    model[len] = 0;
}
static bool edd(u8 id)
{
    regs.b = 0x55aa;
    return disk_bios(id, 0x41) && (u16)regs.b == 0xaa55 && (regs.c & 1);
}
static void find_bios(u8 id, bool optical)
{
    struct parameters p = {.len = sizeof p};
    bool ext = edd(id);
    u32 heads, spt, cyl;
    if (ext) {
        regs.ds = phys(&p) >> 4;
        regs.si = phys(&p) & 15;
        if (disk_bios(id, 0x48) && p.len >= sizeof p) {
            if (p.size != (optical ? 2048 : 512) || !p.blocks)
                return;
            struct drive found = {optical ? BIOS_CD : BIOS_DISK, id, p.size, p.blocks, true};
            if (!optical || probe_cd_volume(&found, bios_cd_labels[id - 0xe0]))
                drives[drive_count++] = found;
            return;
        }
    }
    if (optical || !disk_bios(id, 8))
        return;
    heads = ((regs.d >> 8) & 255) + 1;
    spt = regs.c & 63;
    cyl = ((regs.c >> 8) & 255) + ((regs.c & 0xc0) << 2) + 1;
    if (spt)
        drives[drive_count++] = (struct drive){BIOS_DISK, id, 512, cyl * heads * spt, false};
}
static bool read_edd_sector(u8 id, u32 lba)
{
    struct dap packet = {16, 0, 1, phys(local_buffer) & 15, phys(local_buffer) >> 4, lba};
    regs.ds = phys(&packet) >> 4;
    regs.si = phys(&packet) & 15;
    return disk_bios(id, 0x42);
}
static bool read_chs_sector(u8 id, u16 cx, u8 head, void *dest)
{
    regs.a = 0x0201;
    regs.c = cx;
    regs.d = (head << 8) | id;
    regs.es = phys(dest) >> 4;
    regs.b = phys(dest) & 15;
    bios(0x13);
    return !(regs.flags & 1);
}
static struct {
    bool ok;
    u8 status;
    u32 signature;
    u8 data[512];
} bios_mbr[COUNT(bios_models)];
static void probe_bios_mbr(const struct drive *d)
{
    unsigned slot = d->id - 0x80;
    bios_mbr[slot].ok = d->edd ? read_edd_sector(d->id, 0) : read_chs_sector(d->id, 1, 0, local_buffer);
    bios_mbr[slot].status = regs.a >> 8;
    if (bios_mbr[slot].ok) {
        memcpy(&bios_mbr[slot].signature, local_buffer + 440, sizeof(u32));
        memcpy(bios_mbr[slot].data, local_buffer, 512);
    }
}
#ifdef SECTORZERO_FULL_TRACE
static void show_bios_mbr(const struct drive *d)
{
    unsigned slot = d->id - 0x80;
    say("BIOS pre-USB DL=");
    hex(d->id, 2);
    say(d->edd ? " EDD" : " CHS");
    if (bios_mbr[slot].ok)
        debug_field(" MBR ID ", bios_mbr[slot].signature);
    else {
        say(" LBA0 failed AH=");
        hex(bios_mbr[slot].status, 2);
    }
    say("\n");
}
#endif
static bool local_read(const struct drive *d, u32 lba, void *out)
{
    if (d->edd) {
        for (int i = 0; i < 2; i++) {
            if (read_edd_sector(d->id, lba)) {
                memcpy(out, local_buffer, d->block);
                return true;
            }
            if (!lba && !i) {
                debug_field("BIOS EDD LBA0 failed AH=", (u8)(regs.a >> 8));
                debug_puts("\n");
            }
            disk_bios(d->id, 0);
        }
    }
    if (d->kind == BIOS_CD || !disk_bios(d->id, 8))
        return false;
    unsigned spt = regs.c & 63, heads = ((regs.d >> 8) & 255) + 1;
    if (!spt)
        return false;
    unsigned track = lba / spt, cyl = track / heads;
    if (cyl > 1023)
        return false;
    for (unsigned i = 0; i < 2; i++) {
        u16 cx = ((cyl & 255) << 8) | ((cyl >> 2) & 0xc0) | (lba % spt + 1);
        if (read_chs_sector(d->id, cx, track % heads, local_buffer)) {
            memcpy(out, local_buffer, 512);
            return true;
        }
        if (!lba && !i) {
            debug_field("BIOS CHS LBA0 failed AH=", (u8)(regs.a >> 8));
            debug_puts("\n");
        }
        disk_bios(d->id, 0);
    }
    return false;
}
bool read_blocks(const struct drive *d, u32 lba, unsigned n, void *out)
{
    if (!n || (u64)lba + n > d->blocks)
        return false;
    if (d->kind == RAM_DISK) {
        memcpy(out, (void *)(ram_start + 512 * lba), 512 * n);
        return true;
    }
    if (usb_drive(d->kind))
        return usb_read(d->id, lba, n, out);
    for (unsigned i = 0; i < n; i++)
        if (!local_read(d, lba + i, (u8 *)out + i * d->block))
            return false;
    return true;
}

static bool same_mbr(const u8 *a, const u8 *b)
{
    for (unsigned i = 0; i < 512; i++)
        if (a[i] != b[i])
            return false;
    return true;
}

/* USB takeover can invalidate the firmware's INT 13h mapping. Use the
   pre-takeover sector only to identify a unique, currently readable disk. */
static const struct drive *find_usb_alias(const struct drive *bios_disk)
{
    unsigned slot = bios_disk->id - 0x80;
    const u8 *mbr = bios_mbr[slot].data;
    if (!bios_mbr[slot].signature || bios_mbr[slot].signature == ~0u || mbr[510] != 0x55 || mbr[511] != 0xaa)
        return NULL;

    const struct drive *match = NULL;
    for (unsigned i = 0; i < drive_count; i++) {
        const struct drive *d = &drives[i];
        if (d->blocks != bios_disk->blocks || d->block != bios_disk->block)
            continue;
        if (d->kind == BIOS_DISK && d->id != bios_disk->id) {
            unsigned other = d->id - 0x80;
            if (bios_mbr[other].ok && same_mbr(mbr, bios_mbr[other].data))
                return NULL;
        }
        if (d->kind != USB_DISK)
            continue;
        if (!read_blocks(d, 0, 1, local_buffer))
            return NULL;
        if (same_mbr(mbr, local_buffer)) {
            if (match)
                return NULL;
            match = d;
            memcpy(sector, local_buffer, 512);
        }
    }
    return match;
}

static bool read_boot_mbr(const struct drive *d)
{
    if (d->kind == BIOS_DISK && d->edd && bios_mbr[d->id - 0x80].ok) {
        if (read_edd_sector(d->id, 0)) {
            memcpy(sector, local_buffer, 512);
            return true;
        }
        /* Try the USB disk before a BIOS retry or reset touches the controller. */
        const struct drive *usb = find_usb_alias(d);
        if (usb) {
            selected = *usb;
            debug_puts("BIOS disk recovered through native USB\n");
            return true;
        }
    }
    return read_blocks(d, 0, 1, sector);
}

static u32 cylinders(void)
{
    u64 n = selected.blocks;
    u32 c = n > 1024u * 255 * 63 ? 1024 : ((u32)n / (255 * 63));
    return c ? c : 1;
}
static bool read_floppy(u32 lba, unsigned n, u8 *dest)
{
    u32 blocks = 80u * 2 * cd.sectors_per_track;
    if (lba >= blocks || n > blocks - lba)
        return false;
    while (n) {
        unsigned offset = lba % 4, count = 4 - offset;
        if (count > n)
            count = n;
        if (!read_blocks(&selected, cd.lba + lba / 4, 1, sector))
            return false;
        memcpy(dest, sector + offset * 512, count * 512);
        dest += count * 512;
        lba += count;
        n -= count;
    }
    return true;
}
static bool resident_read(u64 lba, unsigned n, void *p, bool floppy)
{
    trace_read(regs.a >> 8, lba, n, phys(p));
    if (!n || n > 127 || lba > 0xffffffffu) {
        trace_result("RANGE", true);
        return false;
    }
    u64 end = (u64)phys(p) + n * (floppy ? 512 : selected.block);
    if (end > 0x100000000ull || (phys(p) < phys(resident_end) && end > resident_base)) {
        trace_result("RANGE", true);
        return false;
    }
    /* DOS can disable A20 between reads. Native USB may need MMIO with
       address bit 20 set, and RAM images may live above conventional memory. */
    enum a20_state gate = selected.kind == BIOS_CD ? A20_ENABLED : enable_a20();
    bool ok;
    if (gate == A20_UNAVAILABLE)
        ok = false;
    else if (floppy && selected.kind != USB_FLOPPY) {
        /* A local CD uses the shared BIOS register frame for its EDD reads. */
        struct regs caller = regs;
        ok = read_floppy(lba, n, p);
        regs = caller;
    } else {
        ok = read_blocks(&selected, lba, n, p);
    }
    restore_a20(gate);
    trace_result(ok ? "DONE" : "ERROR", !ok);
    return ok;
}
void service(void)
{
    u8 fn = regs.a >> 8, status = 0;
    bool floppy = floppy_count && (u8)regs.d == 0;
    void *ds_si = farptr(regs.ds, regs.si);
    u8 *buf = farptr(regs.es, regs.b);
    unsigned cyl = floppy ? 79 : cylinders() - 1;
    unsigned heads = floppy ? 2 : 255, spt = floppy ? floppy_spt[diskette_format] : 63;
    switch (fn) {
    case 0:
    case 0x10:
        break;
    case 1:
        status = last_status;
        break;
    case 2: {
        unsigned s = regs.c & 63, h = (regs.d >> 8) & 255, c = ((regs.c >> 8) & 255) | ((regs.c & 0xc0) << 2);
        if (!s || s > spt || h >= heads || !resident_read((c * heads + h) * spt + s - 1, (u8)regs.a, buf, floppy))
            status = 4;
        break;
    }
    case 3:
    case 5:
    case 0x43:
        status = 3;
        break;
    case 8:
        regs.c = ((cyl & 255) << 8) | ((cyl >> 2) & 0xc0) | spt;
        regs.d = ((heads - 1) << 8) | (floppy ? floppy_count : *(volatile u8 *)0x475);
        if (floppy) {
            regs.b = floppy_bios_type[diskette_format];
            regs.es = phys(floppy_params) >> 4;
            regs.di = phys(floppy_params) & 15;
        }
        break;
    case 0x15:
        if (floppy) {
            regs.a = 0x0100;
            regs.flags = 0;
            return;
        }
        regs.c = (u32)selected.blocks >> 16;
        regs.d = (u16)selected.blocks;
        regs.a = 0x0300;
        regs.flags = 0;
        return;
    case 0x41:
        if (floppy || (u16)regs.b != 0x55aa) {
            status = 1;
            break;
        }
        regs.b = 0xaa55;
        regs.c = 5;
        regs.a = 0x3000;
        regs.flags = 0;
        return;
    case 0x42: {
        if (floppy) {
            status = 1;
            break;
        }
        struct dap *p = ds_si;
        void *dest = farptr(p->seg, p->off);
        if (p->size >= 24 && p->seg == 0xffff && p->off == 0xffff) {
            u64 flat;
            memcpy(&flat, (u8 *)p + 16, sizeof flat);
            if (flat > 0xffffffffu) {
                p->count = 0;
                status = 4;
                break;
            }
            dest = (void *)(u32)flat;
        }
        if (p->size < 16 || p->pad || !resident_read(p->lba, p->count, dest, false)) {
            p->count = 0;
            status = 4;
        }
        break;
    }
    case 0x48: {
        struct parameters *p = ds_si;
        if (floppy || p->len < 26) {
            status = 1;
            break;
        }
        *p = (struct parameters){26, 2, cyl + 1, 255, 63, selected.blocks, selected.block};
        break;
    }
    case 0x4b:
        if ((selected.kind == USB_CD || selected.kind == BIOS_CD) && (u8)regs.a == 1) {
            memcpy(ds_si, &cd, sizeof cd);
        } else if (floppy_count && selected.kind != USB_FLOPPY && (u8)regs.a == 0) {
            memcpy(ds_si, &cd, sizeof cd);
            volatile u8 *equipment = (void *)0x410;
            *equipment = (*equipment & ~0xc1) | saved_floppy_equipment;
            floppy_count = 0;
            cd.media = 0;
            cd.drive = virtual_id;
        } else
            status = 1;
        break;
    default:
        status = 1;
    }
    regs.a = (regs.a & 0xffff00ffu) | (status << 8);
    regs.flags = status ? 1 : 0;
    last_status = status;
}
static bool iso_descriptor(void)
{
    return sector[1] == 'C' && sector[2] == 'D' && sector[3] == '0' && sector[4] == '0' && sector[5] == '1';
}

/* A readable first sector still identifies media when no ISO label is available.
   Keep the caller's fallback name unless the primary descriptor supplies one. */
bool probe_cd_volume(const struct drive *d, char *name)
{
    for (unsigned lba = ISO_FIRST_DESCRIPTOR; lba < ISO_DESCRIPTOR_LIMIT; lba++) {
        if (!read_blocks(d, lba, 1, sector))
            return lba != ISO_FIRST_DESCRIPTOR;
        if (!iso_descriptor() || sector[0] == 255)
            break;
        if (sector[0] != 1 || sector[6] != 1)
            continue;

        const u8 *id = sector + 40;
        unsigned len = ISO_VOLUME_ID_BYTES;
        while (len && (id[len - 1] == ' ' || id[len - 1] == 0))
            len--;
        for (unsigned i = 0; i < len; i++)
            if (id[i] < ' ' || id[i] > '~')
                return true;
        if (len) {
            memcpy(name, id, len);
            name[len] = 0;
        }
        break;
    }
    return true;
}

struct boot_error {
    bool has_lba;
    u32 lba;
};
static const char *optical_boot(const struct drive *d, struct boot_error *error)
{
    error->has_lba = true;
    u32 catalog = 0;
    for (unsigned i = ISO_FIRST_DESCRIPTOR; i < ISO_DESCRIPTOR_LIMIT; i++) {
        error->lba = i;
        if (!read_blocks(d, i, 1, sector))
            return "cannot read ISO descriptor";
        if (!iso_descriptor() || sector[0] == 255)
            break;
        const char *id = "EL TORITO SPECIFICATION";
        unsigned j = 0;
        while (id[j] && sector[7 + j] == id[j])
            j++;
        if (!sector[0] && !id[j]) {
            memcpy(&catalog, sector + 71, 4);
            if (!catalog)
                return "invalid El Torito catalog address";
            break;
        }
    }
    if (!catalog)
        return "no El Torito boot record";
    error->lba = catalog;
    if (!read_blocks(d, catalog, 1, sector))
        return "cannot read El Torito catalog";
    u16 sum = 0;
    for (unsigned i = 0; i < 32; i += 2)
        sum += sector[i] | (sector[i + 1] << 8);
    if (sum || sector[0] != 1 || sector[30] != 0x55 || sector[31] != 0xaa)
        return "invalid El Torito catalog";
    const char *reason = "no bootable x86 catalog entry";
    bool x86 = sector[1] == 0;
    for (unsigned i = 32; i + 32 <= sizeof sector; i += 32) {
        u8 *e = sector + i;
        if (e[0] == 0x90 || e[0] == 0x91) {
            x86 = e[1] == 0;
            continue;
        }
        if (!x86 || e[0] != 0x88)
            continue;
        if (e[1] > 3) {
            reason = e[1] == 4 ? "hard disk emulation unsupported" : "unsupported El Torito media type";
            continue;
        }
        u8 media = e[1], spt = floppy_spt[media];
        u16 seg = e[2] | (e[3] << 8), count = e[6] | (e[7] << 8);
        if (!seg)
            seg = 0x7c0;
        u32 lba;
        memcpy(&lba, e + 8, 4);
        u32 target = (u32)seg << 4, bytes = (u32)count * 512;
        if (!bytes || target < 0x500 || target + bytes > resident_base)
            return "invalid boot image load range";
        unsigned floppy_sectors = 80u * 2 * spt;
        if (spt && count > floppy_sectors)
            return "invalid floppy image load count";
        error->lba = lba;
        unsigned blocks = spt ? floppy_sectors / 4 : (bytes + 2047) / 2048;
        if ((u64)lba + blocks > d->blocks || lba + (blocks - 1) < lba)
            return "boot image exceeds disc";
        cd = (struct cdstatus){.size = sizeof cd, .media = media, .lba = lba, .segment = seg, .count = count};
        if (spt) {
            cd.last_cylinder = 79;
            cd.sectors_per_track = spt;
            cd.last_head = 1;
        }
        jump_address = target;
        for (unsigned j = 0; j < bytes; j += 2048) {
            error->lba = lba + j / 2048;
            if (!read_blocks(d, error->lba, 1, sector))
                return "cannot read boot image";
            memcpy((void *)(target + j), sector, bytes - j < 2048 ? bytes - j : 2048);
        }
        error->has_lba = false;
        return NULL;
    }
    return reason;
}
static const char *boot(unsigned index, int part, struct boot_error *error)
{
    selected = drives[index];
    jump_si = 0;
    bool optical = selected.kind == USB_CD || selected.kind == BIOS_CD;
    diskette_format = 0;
    if (optical) {
        const char *reason = optical_boot(&selected, error);
        if (reason)
            return reason;
        diskette_format = cd.media;
    } else if (selected.kind == USB_FLOPPY) {
        for (unsigned i = 1; i < COUNT(floppy_spt); i++)
            if (selected.blocks == 160u * floppy_spt[i])
                diskette_format = i;
        if (!diskette_format)
            return "unsupported USB floppy geometry.";
        jump_address = 0x7c00;
        if (!read_blocks(&selected, 0, 1, (void *)jump_address))
            return "could not read USB floppy boot sector.";
    } else if (selected.kind == BIOS_FLOPPY) {
        /* A floppy bootstrap needs only C/H/S 0/0/1. Read directly into a
           DMA-safe buffer and allow old diskettes without an MBR signature. */
        jump_address = 0x7c00;
        if (!read_chs_sector(selected.id, 1, 0, (void *)jump_address)) {
            disk_bios(selected.id, 0);
            if (!read_chs_sector(selected.id, 1, 0, (void *)jump_address))
                return "could not read floppy boot sector.";
        }
    } else {
        if (!read_boot_mbr(&drives[index])) {
            if (selected.kind == USB_DISK)
                usb_report_read_error();
            return "could not read disk sector 0.";
        }
        if (part >= 0) {
            memcpy((void *)0x600, sector, 512);
            struct partition *p = (void *)(0x600 + 446 + part * 16);
            if (!p->type || !p->length)
                return "selected partition slot is empty.";
            if (p->start >= selected.blocks)
                return "partition starts beyond the end of the disk.";
            if (!read_blocks(&selected, p->start, 1, sector)) {
                if (selected.kind == USB_DISK)
                    usb_report_read_error();
                return "could not read partition boot sector.";
            }
            jump_si = phys(p);
        }
        if (sector[510] != 0x55 || sector[511] != 0xaa) {
            debug_field("Signature bytes at offset 510: ", (sector[510] << 8) | sector[511]);
            debug_puts("\n");
            return part >= 0 ? "partition boot sector has no 55AA signature." : "disk sector 0 has no 55AA signature.";
        }
        jump_address = 0x7c00;
        memcpy((void *)jump_address, sector, 512);
    }
    say("Boot image read. Starting bootloader.\n");
    resident_keyboard = usb_finish(usb_drive(selected.kind) ? selected.id : -1);
    if (selected.kind == USB_DISK || selected.kind == USB_CD || selected.kind == RAM_DISK) {
        bool replace = drives[index].kind == BIOS_DISK;
        virtual_id = boot_drive = replace ? drives[index].id : (optical ? 0xe0 : 0x80);
        shift_bios_disks = !optical && !replace;
        if (shift_bios_disks && *(volatile u8 *)0x475 < 127)
            ++*(volatile u8 *)0x475;
        disk_count = *(volatile u8 *)0x475;
    } else {
        boot_drive = selected.id;
        if (selected.kind == BIOS_FLOPPY && selected.id == 1 && !boot_b_as_b) {
            boot_drive = 0;
            swap_floppies = 1;
        }
        if (optical) {
            local_cd = 1;
            virtual_id = boot_drive;
        }
    }
    if (diskette_format) {
        volatile u8 *equipment = (void *)0x410;
        saved_floppy_equipment = *equipment & 0xc1;
        /* Bits 7:6 hold the floppy count minus one when bit 0 is set. */
        floppy_count = 1;
        if (saved_floppy_equipment & 1) {
            floppy_count = (saved_floppy_equipment >> 6) + 1;
            if (floppy_count == 1)
                floppy_count = 2;
        }
        *equipment = (*equipment & ~0xc1) | ((floppy_count - 1) << 6) | 1;
        floppy_params[4] = floppy_spt[diskette_format];
        boot_drive = 0;
    }
    if (optical)
        cd.drive = boot_drive;
    if (virtual_id || floppy_count || resident_keyboard || swap_floppies)
        bios(0xf0);
    bios(0xf1);
    return "bootloader handoff returned.";
}
void show_cd_name(const char *name)
{
    say("CD-ROM");
    if (*name) {
        say(" ");
        say(name);
    }
}

static void show_drive(unsigned i, bool selected, int part)
{
    say(selected ? " > " : "   ");
    const struct drive *d = drives + i;
    switch (d->kind) {
    case USB_DISK:
    case USB_CD:
    case USB_FLOPPY:
        say("USB : ");
        if (d->kind == USB_FLOPPY)
            say("Floppy ");
        usb_menu_label(d->id, d->kind == USB_CD);
        break;
    case RAM_DISK:
        say("RAM : Disk");
        break;
    case BIOS_FLOPPY:
        say("BIOS: Floppy ");
        if (!d->id)
            say("A:");
        else {
            say(boot_b_as_b ? "B: [boot as B:]" : "B: [boot as A:]");
            if (selected)
                say("  S toggle");
        }
        break;
    case BIOS_DISK:
    case BIOS_CD:
        say("BIOS: ");
        if (d->kind == BIOS_CD)
            show_cd_name(bios_cd_labels[d->id - 0xe0]);
        else {
            const char *model = bios_models[d->id - 0x80];
            say(*model ? model : "Disk");
        }
        say(" [0x");
        hex(d->id, 2);
        say("]");
        break;
    }
    if (selected && part >= 0) {
        char name[] = "  partition 1";
        name[12] += (char)part;
        say(name);
    }
}

/* Leave room for the heading, help and cursor on an 80x24 terminal. */
enum { MENU_ROWS = 20 };

static unsigned first_menu_drive(unsigned pos, unsigned rows)
{
    unsigned first = (pos / MENU_ROWS) * MENU_ROWS;
    return first + rows <= drive_count ? first : drive_count - rows;
}

static void show(unsigned pos, int part, unsigned previous)
{
    unsigned rows = drive_count < MENU_ROWS ? drive_count : MENU_ROWS;
    unsigned first = first_menu_drive(pos, rows);
    bool update = console_menu_begin(previous < drive_count, rows);
    if (!update)
        say("\n" BANNER "\n");
    bool same_page = update && first_menu_drive(previous, rows) == first;
    for (unsigned i = first; i < first + rows; i++) {
        if (same_page && i != previous && i != pos)
            continue;
        if (update)
            console_menu_row(first + rows - i + 1);
        show_drive(i, i == pos, part);
        if (!update)
            say("\n");
    }
    if (!update)
        say("Up/Down select, Enter boot, P partition, R rescan, X reboot\n");
    console_menu_end(update);
}
static void scan_menu_drives(unsigned local_count, bool bios_b, bool extended, bool watch_late)
{
    drive_count = local_count;
    if (bios_b)
        drives[drive_count++] = (struct drive){.kind = BIOS_FLOPPY, .id = 1};
    if (!extended)
        return;
    usb_scan(watch_late);
    if (!bios_b)
        return;

    unsigned floppy = drive_count;
    for (unsigned i = local_count + 1; i < drive_count; i++) {
        if (drives[i].kind != USB_FLOPPY)
            continue;
        if (floppy != drive_count)
            return;
        floppy = i;
    }
    if (floppy == drive_count)
        return;

    /* A legacy USB floppy can appear in POST's count. AT CMOS register 10h
       identifies the configured A: and B: drives in separate nibbles. */
    outb(0x70, 0x10);
    u8 types = inb(0x71);
    debug_field("BIOS floppy CMOS types ", types);
    debug_puts("\n");
    if ((types & 15) || types < 0x10 || types > 0x50)
        return;

    /* Keep a late rescan's selection on the disk that replaces B:. */
    drives[local_count] = drives[floppy];
    for (unsigned i = floppy + 1; i < drive_count; i++)
        drives[i - 1] = drives[i];
    drive_count--;
}

void menu(void)
{
    /* Sample the POST inventory before any disk or USB probes. */
    u8 equipment = *(volatile u8 *)0x410;
    timer_init();
    console_init();
    say("\n" BANNER " starting\n");
    debug_puts("VGA disk trace enabled\n");
    scan_progress_begin("Scanning devices ");
    bool extended = enable_a20();
    if (extended && ram_start >= 0x100000 && ram_bytes >= 512 && ram_start + ram_bytes >= ram_start)
        drives[drive_count++] = (struct drive){RAM_DISK, 0, 512, ram_bytes / 512, false};
    unsigned count = *(volatile u8 *)0x475;
    if (count > COUNT(bios_models))
        count = COUNT(bios_models);
    for (unsigned i = 0; i < count; i++)
        find_bios(0x80 + i, false);
    for (unsigned i = 0; i < drive_count; i++)
        if (drives[i].kind == BIOS_DISK) {
            read_bios_model(drives[i].id);
            probe_bios_mbr(&drives[i]);
        }
    for (unsigned i = 0; i < COUNT(bios_cd_labels); i++)
        find_bios(0xe0 + i, true);
    /* POST's equipment byte describes configured drives even with no disk
       inserted. Do not query or reset the floppy controller during scans. */
    bool bios_b = (equipment & 1) && (equipment & 0xc0);
    if (equipment & 1)
        drives[drive_count++] = (struct drive){.kind = BIOS_FLOPPY};
    unsigned local_count = drive_count;
    scan_menu_drives(local_count, bios_b, extended, true);
    if (!extended)
        say("A20 unavailable. BIOS drives only.\n");
    scan_progress_end();
#ifdef SECTORZERO_FULL_TRACE
    debug_field("BIOS floppy equipment ", equipment);
    debug_puts("\n");
    for (unsigned i = 0; i < drive_count; i++)
        if (drives[i].kind == BIOS_DISK)
            show_bios_mbr(&drives[i]);
#endif
    unsigned pos = 0;
    int part = -1;
    show(pos, part, drive_count);
    for (;;) {
        unsigned previous = pos;
        int c = get_key();
        bool late = !c && usb_late_attach();
        if (!c && !late)
            continue;
        if (c == 'x' || c == 'X') {
            say("Rebooting...\n");
            reboot_to_firmware();
        }
        if (late || c == 'r' || c == 'R') {
            if (extended) {
                scan_progress_begin("Rescanning USB ");
                scan_menu_drives(local_count, bios_b, true, !late);
                scan_progress_end();
            }
            previous = drive_count;
            if (!late) {
                pos = 0;
                part = -1;
            }
        } else if (!drive_count)
            continue;
        else if (c == KEY_UP) {
            pos = (pos + drive_count - 1) % drive_count;
            part = -1;
        } else if (c == KEY_DOWN) {
            pos = (pos + 1) % drive_count;
            part = -1;
        } else if (c >= '1' && c <= '9' && (unsigned)(c - '1') < drive_count) {
            pos = c - '1';
            part = -1;
        } else if ((c == 's' || c == 'S') && drives[pos].kind == BIOS_FLOPPY && drives[pos].id == 1)
            boot_b_as_b = !boot_b_as_b;
        else if ((c == 'p' || c == 'P') && drives[pos].block == 512 && drives[pos].kind != USB_FLOPPY)
            part = part == 3 ? -1 : part + 1;
        else if (c == '\r' || c == '\n') {
            struct boot_error error = {0};
            const char *reason = boot(pos, part, &error);
            previous = drive_count;
            say("Boot failed: ");
            say(reason);
            if (error.has_lba) {
                say(" at CD LBA 0x");
                hex(error.lba, 8);
            }
            say("\n");
        } else
            continue;
        show(pos, part, previous);
    }
}
