# Sector Zero

Sector Zero is a text-mode boot manager for older x86 PCs with a legacy BIOS. Start it from PXE, floppy, CD, or a PCI option ROM. Its native USB drivers can then boot a stick, hard disk, or CD-ROM even when the firmware cannot boot that device itself.

The same image supports VGA and a two-way serial console. The default is COM1 at 115200 8N1. VGA is optional. The serial path works without an i8042. After handoff, configure the next loader and OS for serial output too.

A USB boot keyboard, either directly attached or connected through a hub, remains available to BIOS programs through INT 16h after selecting a drive. This lets you type a label or edit kernel arguments at the Syslinux `boot:` prompt, including when the keyboard and disk use different USB controllers. Sector Zero translates USB keys using the US layout. Hold a key to repeat it after a 500 ms delay, at about 11 characters per second. With a native USB keyboard, Sector Zero handles INT 16h AX=0305h (set delay and rate) and AX=0300h (restore defaults) locally. A PS/2 keyboard used alongside it keeps its firmware repeat settings. With only a firmware keyboard, the BIOS handles these calls. In the menu and while a BIOS client reads the keyboard, Ctrl+Alt+Delete reboots the PC and requests a full BIOS POST so the firmware can initialize its USB keyboard support again. Either Ctrl and Alt key works, with Delete or keypad Delete.

## Build and run

Build on Linux with GNU Make, GCC with 32-bit code generation, GNU binutils, NASM, Python 3, and xorriso.
To try USB boot in QEMU, assemble the included two-sector test disk and attach it to an emulated EHCI controller:

```sh
make
nasm -f bin tests/record.asm -o build/test-stick.img
truncate -s 2M build/test-stick.img
qemu-system-i386 -machine pc,i8042=off -vga none -display none \
  -monitor none -serial stdio -kernel build/sectorzero.lkrn \
  -device usb-ehci,id=hc \
  -drive if=none,id=stick,format=raw,file=build/test-stick.img,readonly=on \
  -device usb-storage,bus=hc.0,port=1,drive=stick
```

Select the USB disk and press Enter. Its boot sector reads the second sector through INT 13h and prints `PAYLOAD READ OK` on COM1. To try your own bootable image, change the `file=` argument.

Arrow keys move the selection in place on VGA and ANSI serial terminals such as GNU Screen. Enter boots the selected drive. Menus with more than 20 drives show them in groups as you navigate. Digits 1–9 select the corresponding menu row. On a disk, P cycles through the four primary MBR partition slots and back to the whole disk. R rescans USB ports and media. If a scan finds no USB boot drive, the menu watches eligible EHCI ports for three seconds. A device detected on two consecutive polls triggers one automatic rescan and preserves the current selection. Press X in the menu to reboot immediately from either console.

Pushing a Git tag runs the [release workflow](.github/workflows/release.yml). It boots the images in QEMU and
publishes the files below as individual GitHub Release assets with `SHA256SUMS`. Both option ROMs use the
default development PCI IDs.

The startup and menu banners show the tag on the current commit (for example `1.0` or `1.0.1`).
Untagged commits show their short Git ID. Git source archives carry the version information in `VERSION`.
Use `make SECTORZERO_TAG=1.0` to set the label explicitly. The build records the result in `build/VERSION`.

| Build output | How to use it |
| --- | --- |
| `sectorzero.lkrn` | Load it with a PXELINUX `LINUX` entry. It also works with QEMU's `-kernel`. |
| `sectorzero.pxe` and `sectorzero.bin` | Put both files in the TFTP root and set the DHCP boot filename to `sectorzero.pxe`. The NBP downloads the core using the firmware's PXE API. |
| `sectorzero.img` | A 1.44 MB BIOS floppy image. |
| `sectorzero.iso` | A bootable El Torito CD image. |
| `sectorzero.rom` | A self-contained PCI option ROM with a PnP boot entry. The default PCI IDs are for development. Build for a particular card with `make PCI_VENDOR=0xNNNN PCI_DEVICE=0xNNNN` using its actual IDs. Check its ROM capacity and firmware support. |
| `sectorzero-hotkey.rom` | Optional legacy ROM for firmware without a selectable boot entry. Build with `make build/sectorzero-hotkey.rom PCI_VENDOR=0xNNNN PCI_DEVICE=0xNNNN`. Set `PCI_CLASS` to the carrier's 24-bit class code if it differs from Ethernet. |

The legacy ROM displays a two-second countdown when the BIOS initializes it. Press **0** on a BIOS keyboard or on
COM1 at 115200 8N1. The ROM replaces the countdown digit with `Boot menu selected!`. The menu opens
when the firmware invokes INT 19h. If the countdown expires, the BIOS follows its usual boot order.
A USB keyboard at this prompt requires firmware keyboard support.

Example PXELINUX entry with both loaders using COM2 at 57600 baud:

```text
SERIAL 1 57600
LABEL sectorzero
    LINUX ::sectorzero.lkrn
    APPEND console=ttyS1,57600n8
```

`SERIAL` configures PXELINUX. The `.lkrn` image reads `console=` from `APPEND`, or from `-append` with QEMU.
`ttyS0` through `ttyS3` select COM1 through COM4 at their standard PC I/O addresses. A port alone uses 115200.
With a baud rate, the `n8` suffix is optional. Use a rate that the UART can generate with an exact 16-bit divisor
of 115200, such as 9600, 19200, 38400 or 57600. The last valid serial option wins. Standalone PXE, floppy, CD
and ROM entries use COM1 at 115200.

## Boot targets

BIOS disks show the model returned by INT 13h AH=25h and the hexadecimal drive number, for example `BIOS: SanDisk SDCFH-004G [0x80]`. If the firmware does not supply a model, the entry reads `BIOS: Disk [0x80]`. USB entries show the vendor and product name when available, followed by the controller and port in brackets.

Some BIOSes list a USB stick as a hard disk and lose access when Sector Zero takes over its USB controller.
If the BIOS can no longer read sector 0, Sector Zero can use native USB for that BIOS entry. It requires a unique
match for the EDD disk capacity and the entire boot sector captured before USB initialization, including a valid
MBR disk signature. The bootloader keeps the BIOS drive number and the other disks keep their original numbers.

- **USB disk.** USB Mass Storage Bulk-Only devices with 512-byte sectors. Sector Zero boots an MBR or a primary partition boot sector and serves the selected disk at BIOS drive `0x80`. Existing BIOS hard disks move up one drive number. Writes through the resident service return write-protect status.
- **USB CD-ROM.** 2048-byte logical blocks and x86 El Torito boot images. Sector Zero supplies the boot status and subsequent sector reads required by ISOLINUX.
- **Local disk or CD.** Disks use BIOS EDD with a CHS fallback. A local CD needs firmware support for EDD optical reads.
- **BIOS floppy.** The menu lists the drives reported by POST. Some firmware also counts a USB floppy as B:. When AT CMOS configures only A: and Sector Zero detects one USB floppy with media, the menu shows that reader under USB and omits B:. A configured B: remains available even with a USB reader attached. Sector Zero first reads a BIOS diskette when you press Enter. If the drive is empty, insert a diskette and press Enter again.
- **USB floppy.** UFI readers using Control/Bulk/Interrupt transport appear as `USB : Floppy`, followed by the reader name and USB port. Choose this entry to boot the diskette as A: through Sector Zero. It serves read-only BIOS sectors for standard 720 KiB, 1.2 MB, 1.44 MB and 2.88 MB media. After inserting a diskette in an empty reader, press R.
- **RAM disk.** An optional raw disk image passed as a Linux-protocol initrd can be chainloaded through the same read-only BIOS service. This also exercises the handoff independently of USB.

When you boot from B:, Sector Zero presents it as A: by swapping the two drive numbers for BIOS INT 13h calls. This lets a DOS boot sector that always reads from A: continue loading from the selected diskette. The firmware handles the actual reads and writes. The swap leaves the boot sector on disk intact. To pass B: to the boot sector under its original drive number, highlight B: and press S before Enter.

Both BIOS and USB CD-ROMs support no-emulation boot images and 1.2, 1.44 and 2.88 MB floppy images. A floppy image boots as drive `0x00` with read-only 512-byte sectors. The original BIOS drive A: is accessible as B: while emulation is active.

When an optical boot fails, the release menu reports the failing stage and the CD LBA in 2048-byte blocks.
For example, an invalid catalog points to the catalog sector, and an image read error points to the sector that failed.
After the usual readiness retries, a USB reader can report `no medium` or `drive not ready` together with its
controller and port path. Insert the medium and press R to scan again.

For both BIOS and USB CD-ROMs, the menu shows the ISO 9660 volume label when available, for example `USB : CD-ROM RESCUE903 [EHCI port 1]`.

The EHCI, OHCI and UHCI drivers scan USB 1.x and USB 2.0 hubs, including hubs in series. A path such as `[OHCI port 1.4.3]` identifies root port 1, then ports 4 and 3 on successive hubs. Press R after attaching a drive or changing ports. A disk and a HID boot keyboard can share a hub, including while Syslinux uses the resident disk and keyboard services.

xHCI, UEFI, El Torito hard-disk emulation, and disks that require SCSI READ CAPACITY(16) are outside this version. The read-only setting applies while using Sector Zero's BIOS interface. An OS with its own disk driver controls subsequent access.

## Diagnostic build

If an EHCI controller stops during boot, run `make build/sectorzero-usb11.lkrn` and select that image in PXELINUX. It releases switchable EHCI ports to their USB 1.1 companions before scanning. A stick on the same connector can appear as a UHCI or OHCI disk with a different port number. This requires a companion controller and a device that supports full speed.

Build the diagnostic image with `make build/sectorzero-trace.lkrn`. Load it through the same PXELINUX entry. It enables `SECTORZERO_DEBUG` and reports USB enumeration and transfer errors on COM1 and VGA. On a menu keypress, `Menu keyboard: USB HID` identifies input read by the native driver. `Menu keyboard: BIOS INT 16h` identifies input supplied by the firmware, including any USB legacy emulation. The source is printed on the first keyboard event and when it changes.

For a POST hotkey trace, build `build/sectorzero-hotkey-trace.rom` with the same `PCI_VENDOR`, `PCI_DEVICE` and `PCI_CLASS` as the board's normal hotkey ROM. Each scan prints `Menu HID keyboards`, the number of configured keyboards on active controllers. During native polling, the VGA row `SZMENU` shows the controller and root port, polling attempts (`POLL`), complete eight-byte reports (`OK`), and the last nonzero key usage (`KEY`). Tap A once: `KEY=04` remains visible after release. `STOP` means the host driver has marked the controller unavailable. A rescan resets the menu counters.

For a 32 KiB option ROM slot, build `build/sectorzero-hotkey-menu32.rom` with the same PCI settings. It retains the HID count, keyboard source and `SZMENU` row during menu input. The build fails if these diagnostics grow beyond the slot.

Both diagnostic hotkey ROMs print the guard map and the initial and final EBDA segments on VGA and COM1 when POST reaches INT 19h. Each set bit marks a 1 KiB block whose contents changed after the ROM was selected. For example, `Guard map 8000  EBDA 9e80>9e40` means the highest block changed and the BIOS moved the EBDA down by 1 KiB.

The full trace prints `BIOS floppy equipment`, the byte captured from the BIOS Data Area before disk discovery.
Mask it with `0xc1` to compare POST inventories: `0x01` means one floppy and `0x41` means two.
When checking a possible USB alias for B:, `BIOS floppy CMOS types` gives the configured drive types.
For example, `0x40` means a 1.44 MB A: drive and an unconfigured B:.

In 80-column BIOS text mode the full trace writes the current resident disk read to the top of the active video page. `SZ13` shows the request number, BIOS function, LBA, sector count and destination. `READ` means the read has started, and `DONE` means the sectors were copied to the caller. `SZHC` shows the EHCI transfer phase, endpoint, length, qTD token and controller status. `SZERR` retains the first transfer or read failure across retries. For an EHCI failure, `SZREG` records USBCMD, the frame index at submission and failure, and the queue head overlay token. It also saves the PCI status and command register pair (`PCI`), the asynchronous list address (`AS`), and the PCI latency timer (`LT`) before driver recovery. All numbers are hexadecimal.

When a BIOS client polls the native USB keyboard after handoff, four more VGA rows follow the input through INT 16h. For a missed tap at the Syslinux prompt, type `abcdef` with half a second between taps. Stop and photograph the rows and the prompt as soon as a character is missing. The histories survive the release of the key.

| Row | What to look for |
| --- | --- |
| `SZKBD` | Controller, root port and endpoint of the last keyboard to supply a report. `POLL` counts interrupt-IN attempts and `OK` counts full reports. Idle keyboards commonly return no report. `GAP` and `MAX` give the latest and longest intervals between completed attempts in BIOS ticks (about 55 ms each). `LATE` counts full reports that completed between the timeout check and the controller stopping. For normal UHCI boot keyboards, the controller continuously collects reports at the interrupt endpoint interval (rounded down to a power of two). `POLL` samples the completed-report queue while idle and counts reports when received. `LATE` applies to synchronous transfers. `ERR` counts sampled controller errors. |
| `SZHID` | `RAW` holds the last eight report bytes. A release can leave all eight at zero. `DOWN` retains the last eight new HID usages, oldest first (`04` through `09` for A through F). `BAD` counts short or error-usage reports. `EC` retains the last controller error code or status bits. `CALL` counts entries into the resident keyboard service. |
| `SZ16` | `PUT` counts BIOS keycodes enqueued. `PEEK` counts successful checks, including repeated checks of the same key. `GET` counts native keys returned by a read. `Q` is the remaining queue depth. `READ` retains the last six returned BIOS AX values, oldest first. `TM` shows the last typematic request handled by Sector Zero (0300h or 0305h), or zero before the first request. For lowercase `abcdef`, expect `1e61 3062 2e63 2064 1265 2166`. |
| `SZKEY` | `EVT` retains the last twelve events, oldest first. For P (HID usage 13h), `+13` is a press observed in a HID report, `*13` is a repeat generated by Sector Zero, and `-13` is a release observed in a HID report. `RPT` counts generated repeats and `LAST` retains the usage of the last repeat even after more typing. |

Counters cover all native keyboards from handoff and are displayed in hexadecimal. The keyboard trace uses VGA memory directly to avoid delaying polling with serial output.

### Delayed echo at the Syslinux prompt

If every tap reaches the prompt but characters sometimes appear late, check the `NOHALT` line in the USB disk's `syslinux.cfg`. The Syslinux 6.04 parser tested here starts reading the number eight characters after the start of `NOHALT`. With one space it skips the digit and leaves processor halting enabled. The following line has two spaces before the digit.

```text
NOHALT  1
```

This makes Syslinux poll while idle. With the same Sector Zero image and USB keyboard in QEMU, the median time from injecting a tap to its echo on the serial console fell from 80 ms to 3.4 ms across 20 taps per configuration.

## Measuring ROM space

Run `make size-report` to build the release ROMs and rank their largest objects and linked symbols.
The report shows the flat core size, the ROM wrapper and the bytes still available in each slot.
It lists RAM-only sections separately. For example, the UHCI frame lists use 32 KiB of RAM and
occupy zero bytes in the ROM.

Save a snapshot before changing the code or compiler flags, then rebuild and compare:

```sh
make size-report
python3 tools/size-report.py --save build/before.json
# After editing and rebuilding the same targets:
python3 tools/size-report.py --compare build/before.json --top 15
```

All sizes are in bytes. In a comparison, the second column gives the change from the snapshot.
Object sizes are measured before the linker merges sections. With GCC LTO, the linker generates
the C code and the linked-symbol ranking shows its size. Inlined code counts toward its caller.
The assembly entry is included in the section and object totals.

For a board build, pass the packed core and the finished BIOS from that build to measure both
compression stages. The optional BIOS report uses `unibios inspect` to read the stored module
sizes and the board's remaining space. Use `--unibios /path/to/unibios` if needed.

```sh
python3 tools/size-report.py --build-dir path/to/compact/build \
    --packed-core path/to/pack/core.packed --bios path/to/board.bin
```

When a candidate exceeds the flash budget, `unibios apply --dry-run original.bin recipe.json`
reports the required and available bytes before writing an image.

## Verification

`make test` runs the QEMU/SeaBIOS suite with disposable media. The tests also need QEMU for x86, mtools, and the BIOS files from the Debian Syslinux, PXELINUX, and ISOLINUX packages. To boot an actual OpenWrt kernel through PXE → USB → MBR → Syslinux, run:

```sh
python3 tests/boot.py --case openwrt --openwrt /path/to/openwrt-x86-geode-generic-initramfs-kernel.bin
```

The OpenWrt test defaults to EHCI. Use `--openwrt-controller ohci` or `--openwrt-controller uhci` to select a USB 1.1 controller. Add `--log-dir build/test-logs` to keep the serial transcripts.

The harness sends menu input, checks the first resident INT 13h read in the diagnostic image, and waits for OpenWrt preinit on COM1. The `syslinux-usb-keyboard` case selects an EHCI disk with an OHCI keyboard, edits a label at the Syslinux prompt, and boots it. The `uhci-buffered-int16` case pauses the BIOS client, types four keys over USB, and unplugs the keyboard. When the client resumes it must read all four keys exactly once from resident memory. The `lpxelinux-reboot` case uses the USB keyboard to start Sector Zero from a network menu, reach the Syslinux prompt on a USB disk, reboot with Ctrl+Alt+Delete, and make the same selections again. The optical tests boot a second payload through ISOLINUX. Other cases exercise each entry image, BIOS CHS fallback, keyboard input, EHCI companion routing, disk remapping, write protection, and failed reads. The [hardware test matrix](ROADMAP.md#test-matrix) covers the ALIX 2D3, Advantech PCM-5825F, Linutop 2, and ECS K7S5A.
