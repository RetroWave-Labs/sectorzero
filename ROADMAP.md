# Implementation and hardware test plan

## 1. Start the core and reach the menu

Use one freestanding 32-bit x86 C core with small 16-bit assembly entry points and BIOS call wrappers. Start with the existing PXELINUX workflow. On a PC with VGA, offer a text menu and BIOS keyboard input. On a headless PC, bring up COM1 at 115200 8N1 early enough to show startup diagnostics and accept input. The serial path must work with VGA and the i8042 absent.

Support arrow keys for selection, Enter to boot, and P to cycle partitions. Use the PIT for bounded driver waits so timing works on machines with an unreliable TSC. The first QEMU test boots over PXE and selects a local BIOS disk through the serial menu.

## 2. Prove the handoff before adding USB

Start a BIOS disk from its MBR or a selected partition boot sector. Use BIOS Enhanced Disk Drive (EDD) reads where available and fall back to CHS within its addressable range. Pass the expected BIOS drive number to the next stage.

Use a RAM-backed disk to develop the resident INT 13h service. Present the selected disk as drive `0x80`, preserve access to existing BIOS disks, and reserve the handler's code and buffers in the memory map seen by the next loader. Implement the read, geometry, status, and EDD calls that the next loader uses. Return write-protect status for writes to the virtual disk.

The test passes when Syslinux reads its next stage from the RAM disk through INT 13h. Record separate serial diagnostics for finding the device, reading the boot sector, and servicing the first read after handoff.

## 3. Boot from USB storage

Discover PCI controllers by class and implement EHCI, OHCI, and UHCI. Handle EHCI companion routing for full- and low-speed devices. Use polling with deadlines, so enumeration and transfers also work on shared interrupt lines. Provide a menu rescan for devices that become ready late.

Keep USB Mass Storage Bulk-Only Transport separate from the controller drivers. Connect its SCSI read path to the resident disk service. Implement USB HID boot keyboards for the menu so a directly attached keyboard remains usable after native controller takeover.

The first end-to-end disk test is PXE → Sector Zero → USB stick → Syslinux → OpenWrt. The kernel must print to `ttyS0` at 115200 8N1. A menu entry for the stick or a message printed before the jump is only an intermediate result.

## 4. Add optical media and package the entry points

For USB CD-ROM, read 2048-byte logical blocks, validate the El Torito catalog, and load an x86 no-emulation boot image. Keep optical reads and El Torito boot status available to ISOLINUX after handoff. Reuse this path for local optical media when BIOS EDD can read the drive. Test with an ISO that loads a payload after ISOLINUX starts.

Ship a PXELINUX-compatible `LINUX` image, a direct PXE network bootstrap program that fetches the core using firmware TFTP, a 1.44 MB floppy image, and an El Torito bootable ISO. For a PCI option ROM, package the core with a Plug and Play Bootstrap Entry Vector (BEV). Verify the ROM checksum, the firmware boot menu entry, and the size against the selected card before a hardware test.

## TODO

- [x] Show a rotating indicator on COM1 and VGA during startup and manual USB rescans in the normal build.
- [x] Enumerate USB 1.x/2.0 hubs and their children. On QEMU OHCI and UHCI, verify rescan and typing at the chainloaded Syslinux prompt behind cascaded hubs.
- [x] Verify a high-speed disk and a low-speed keyboard on a physical high-speed hub. The Linutop 2 test exercised EHCI split transactions through two cascaded hubs.
- [x] Report El Torito failures with their stage and CD LBA in the release build. Report USB storage readiness failures with the controller and port path.
- [ ] Add optional USB autoboot for PXELINUX. Select the first native USB boot device even when the BIOS also lists it as a disk or multiple USB devices are present. Allow time for late detection and open the menu if no USB device is found.
- [ ] Add xHCI as a future build-time option, disabled by default for size-constrained BIOS ROMs.
- [ ] If a board's ROM budget requires it, offer a build without native BIOS floppy selection. Measure the
      packed board image and retain floppy support in the standard build.

The hub build still fits the 32 KiB standalone hotkey ROM. With the PCM-5825F
combined-ROM recipe and GCC 16.2.0, the added hub code exceeded the flash budget
by 157 bytes. Adding `-fomit-frame-pointer -fno-move-loop-invariants` when
compiling and linking the Sector Zero core left 116 bytes free in a UniBIOS trial
image with the same iPXE payload. With the release storage diagnostics and the
RAM-only real-mode stack, that same compact profile produced a 17,852-byte
packed core. UniBIOS dry-run measured 211,455 bytes of compressed records
against the 210,981-byte PCM budget (474 bytes over). The previously tested
PCM BIOS with iPXE, before hub support, has 349 bytes free.

With the same GCC 16.2.0 toolchain, BIOS floppy selection and A:/B: swapping
increased the release core from 28,956 to 29,564 bytes and the PXELINUX image
from 31,520 to 32,128 bytes. The standalone hotkey ROM stayed at 32 KiB,
with 2,531 bytes free before its checksum. In the compact PCM profile, the
NRV-packed core grew from 17,852 to 18,119 bytes. These figures measure the
Sector Zero payload before Award packs the combined BIOS image.

Adding UFI/CBI USB floppy boot and preserving A20 during resident disk reads
brought the release core to 30,620 bytes and the PXELINUX image to 33,184 bytes.
The standalone 32 KiB hotkey ROM has 1,475 bytes free before its checksum.
The BIOS B: alias filter adds 128 bytes to the release core, leaving 1,347 bytes in that ROM.

After the USB transfer fixes, the GCC 16.2.0 release core occupies 31,516 bytes (+768).
The 32 KiB hotkey ROM has 579 bytes free, and the 32 KiB menu diagnostic ROM has 639 bytes free.
Both include native BIOS floppy selection, UFI/CBI USB floppy boot and El Torito floppy emulation.
These measurements apply to the standalone option ROMs.

## USB stack review

The comparison with Tendril `ee8e575` identified the following issues in Sector Zero `14b3a5f`.
The QEMU `usb-transport` regression case runs the production transfer code with scripted endpoint replies
and controller completions. Its enumeration check uses two keyboards on QEMU's UHCI controller.

- **UHCI bulk reads.** With 8- or 16-byte maximum packets, a 4096-byte request used to exceed the pool of
  128 transfer descriptors. The driver now splits the data phase while retaining the same SCSI command.
  Tests verify every byte in 2048- and 4096-byte reads with both packet sizes. [Tendril UHCI queue](https://github.com/Mintsuki/Tendril/blob/ee8e5757b8686db9f441638702056004e60fa032/src/hcd/uhci.c#L549-L609)
- **Bulk-Only Transport stalls.** After a data STALL, the driver preserves the transferred bytes, clears the halt
  and requests the command status wrapper (CSW). A first CSW STALL clears Bulk-IN and retries once. A second
  failure triggers reset recovery. A new command waits until the reset and endpoint clears succeed. Tests also
  check that a failed clear preserves the data toggle and that an incomplete disk sector fails the read.
  [USB-IF BOT 1.0, sections 5.3 and 6.7](https://www.usb.org/sites/default/files/usbmassbulk_10.pdf#page=15) · [Tendril transport states](https://github.com/Mintsuki/Tendril/blob/ee8e5757b8686db9f441638702056004e60fa032/src/class/msc.c#L2007-L2055)
- **EHCI interrupt completion.** A keyboard report that arrived during periodic schedule shutdown used to be lost.
  The driver reads the final qTD after the controller acknowledges the stop. Tests exercise completion before
  and during shutdown, a timeout and a halted endpoint. [Tendril EHCI completion after unlink](https://github.com/Mintsuki/Tendril/blob/ee8e5757b8686db9f441638702056004e60fa032/src/hcd/ehci.c#L1188-L1202)
- **Port enumeration.** After a failed enumeration at address zero, the driver disables the affected port
  and checks that it is isolated before resetting another device on that controller. The test rejects the first
  keyboard's descriptor request and checks the port's enable bit while addressing the second keyboard.
  [Tendril enumeration failure](https://github.com/Mintsuki/Tendril/blob/ee8e5757b8686db9f441638702056004e60fa032/src/core/port.c#L994-L1013)
- **UFI/CBI status.** The USB floppy driver checks both ASC and ASCQ in the completion interrupt.
  INQUIRY and REQUEST SENSE can return sense information from the preceding command. The regression test
  exercises a nonzero ASCQ with zero ASC. This combination has not been observed on the physical TEAC.
  [Tendril CBI status](https://github.com/Mintsuki/Tendril/blob/ee8e5757b8686db9f441638702056004e60fa032/src/class/msc.c#L1916-L1930) · [USB-IF UFI 1.0, table 51](https://www.usb.org/sites/default/files/usbmass-ufi10.pdf#page=51)
- **EHCI split transfers.** After cancelling a failed split control or bulk transaction, the driver asks the upstream
  high-speed hub to clear the affected translator buffer. The test checks the recipient, address, endpoint and
  directions across a full-speed hub. Observing recovery from an interrupted split on physical hardware is pending.
  [Tendril split-transfer recovery](https://github.com/Mintsuki/Tendril/blob/ee8e5757b8686db9f441638702056004e60fa032/src/core/transfer.c#L549-L567)

## Test matrix

| Platform | What to verify |
| --- | --- |
| ECS K7S5A V3.1, native and USB floppies | The operator booted from the native 1.44 MB A: drive and the TEAC USB reader. With B: set to None in setup, the old menu also listed BIOS B: after a cold start. A warm restart showed only A: and the TEAC. The operator confirmed that build `14b3a5f` also shows only A: and the TEAC after a cold start. A physical B: drive and cable are pending. |
| TEAC FD-05PUB (`0644:0000`), physical USB reader in QEMU | The same 1.44 MB DOS diskette reached the A: prompt through the emulated floppy controller backed by the host block device and through USB passthrough to OHCI and UHCI. On both USB controllers, `VER` printed `MS-DOS Version 6.22`. The reader exposes UFI/CBI (`08/04/00`). A separate QEMU payload disables A20 before a BIOS disk read on OHCI and verifies both the returned data and the caller's A20 state. |
| QEMU with SeaBIOS and an ISA floppy controller | Tested zero, one and two configured drives. The menu and USB rescan performed zero floppy reads. An empty drive booted after inserting a diskette and pressing Enter again. Distinct test sectors verified A:, B: as A:, native B:, BIOS geometry and write-protect status. With A: empty, FreeDOS kernel 2043 booted from a 2.88 MB image in B:, read a file and reached the `A:\>` prompt. |
| QEMU with cascaded USB hubs | On OHCI and UHCI, the Syslinux disk moved from port `1.4.1` to `1.4.3` on rescan. A keyboard behind the hub typed the boot label and the payload ran. A separate OHCI run loaded the OpenWrt Geode kernel from the disk through both hubs and reached preinit. |
| QEMU with SeaBIOS | Test a non-Geode CPU, each USB controller family, headless serial with i8042 disabled, and VGA with a USB keyboard. Attach the test disk and optical drive to the emulated USB bus. Exercise PXE, floppy, CD, and option ROM entry, a late device, a missing device, and a recoverable read error. |
| 86Box, ASUS P5A with Award BIOS 1011.005 | The floppy image reached the serial menu on 86Box 6.0. On a 7.0 development build, Award ran the 32 KiB hotkey ROM mapped at `0xD0000` on a Generic ISA ROM Board. With the floppy drive disabled, pressing `0` on COM1 selected the menu and it opened after POST. With the boot floppy inserted, letting the ROM count down through `0` allowed normal floppy boot. |
| 86Box `757b9f2f5`, ASUS P5A with VIA VT83C572 | In the Media menu, USB port 4 (PCI card) corresponds to UHCI port 1 in Sector Zero. The test disk booted both as a USB flash drive and as a SCSI disk behind the USB Mass Storage bridge on that port. After floppy startup and selection over COM1, both payload runs read LBA 1 through INT 13h and printed `PAYLOAD READ OK`. |
| 86Box `757b9f2f5`, ASUS P5A with OPTi 82C861 FireLink (`1045:c861`) | USB port 4 (PCI card) appeared as OHCI port 1. The operator booted the USB flash drive using the BIOS keyboard. Separate runs over COM1 booted both the flash drive and a SCSI disk behind the USB Mass Storage bridge. All three runs read LBA 1 through INT 13h and printed `PAYLOAD READ OK`. |
| QEMU with USBODE Circle passthrough | RenkuOS x86 gcc2h build 00105 (2026-11-29) booted its 2.88 MB El Torito floppy image from the physical USB CD-ROM (`04da:0d01`) on EHCI port 1. The kernel mounted `/dev/disk/usb/0/0/0`. The same ISO also mounted its boot partition from emulated USB and ATAPI CD-ROMs. |
| PC Engines ALIX 2D3 | **Passed on hardware, 2026-11-25.** After PXE startup, the operator selected the Kingston stick on EHCI port 1 over serial. Sector Zero reported the first resident INT 13h read, then Syslinux 6.04 EDD loaded `/openwrt.bin`. SSH confirmed OpenWrt SNAPSHOT running Linux 6.18.64 with `BOOT_IMAGE=/openwrt.bin console=ttyS0,115200n8`. The operator also confirmed that X reboots the board and a USB keyboard works. On one startup the Kingston appeared after pressing R. On 2026-11-26 the operator confirmed that build `170ed44` triggered the rescan automatically on the ALIX. With build `559f823`, the menu displayed `USB disk EHCI port 1 (Kingston DataTraveler 3.0)`. With build `9f179f3`, the operator confirmed that the arrow keys moved the selection in place on the serial console. Build `a0f864f` identified the CompactFlash as `BIOS: SanDisk SDCFH-004G [0x80]` at startup. After a USB rescan, the menu also listed `USB : Kingston DataTraveler 3.0 [EHCI port 1]`. |
| Advantech PCM-5825F | **Passed on hardware, 2026-11-25.** Build `c64147c` booted OpenWrt from the 242221056-sector Kingston on ZFMicro OHCI port 2 (`00:13.0`, `0e11:a0f8`). The operator traced a subsequent detection failure to the USB connector cable coming loose from the motherboard. Reconnecting it restored operation. |
| Advantech PCM-5825F (PCI option ROM) | **Confirmed on hardware, 2026-11-30.** Sector Zero and iPXE share the onboard RTL8139 option ROM. With `Boot From LAN First` enabled in Award Setup, POST runs the ROM and offers the `0` hotkey. With the option disabled, POST skips this ROM and the prompt never appears. |
| Advantech PCM-5825F (powered VIA Labs hub) | **USB boot confirmed on hardware, 2026-11-30.** Sector Zero booted OpenWrt from the Kingston through the externally powered VIA Labs hub (`2109:2817`). OpenWrt 6.18.64 identified the stick as `sda` on path `1-2.1`, at 12 Mb/s on OHCI `00:13.0`. A second hub (Terminus `1a40:0101`) on `1-2.4` served an empty card reader and a Realtek Ethernet adapter. The operator reported a long Sector Zero scan; its duration was not measured. |
| Linutop 2 (VIA Labs hub on EHCI) | **Confirmed on hardware, 2026-11-30.** Sector Zero accepted input from the Dell keyboard through the hub. The board BIOS did not recognize the keyboard there. OpenWrt 6.18.64 showed the Kingston (`sda`, `1-1.1`) and USBODE (`sr0`, `1-1.2`) at 480 Mb/s on the VIA Labs hub. The Dell HID boot keyboard (`413c:2005`, `1-1.4.2`) ran at 1.5 Mb/s on port 2 of the downstream Terminus hub (`1a40:0101`). All three devices used EHCI `00:0f.5`. |
| Linutop 2 (FIC ION603) | **Passed on hardware, 2026-11-25.** The operator used the Dell USB keyboard in the Sector Zero menu and booted OpenWrt from the Kingston. SSH confirmed the running kernel command line included `BOOT_IMAGE=/openwrt.bin console=tty1 console=ttyS0,115200n8`. A separate PXE-booted OpenWrt session identified the DataTraveler 3.0 (`0951:1666`) on EHCI port 1 at 480 Mb/s and the keyboard (`413c:2005`) on OHCI port 4. Keyboard lag in the menu could not be reproduced. With build `006690a`, the operator also confirmed that the Dell USB keyboard could type at the Syslinux `boot:` prompt after handoff. |
| ECS K7S5A V3.1 | **EHCI and UHCI boot passed on hardware, 2026-11-25.** Build `b4145cb` booted the Kingston through the VIA EHCI controller (`00:13.2`, `1106:3104`, revision `0x51`). The diagnostic menu identified the keyboard as native USB HID. On UHCI port 2, ten separate taps of V produced eight BIOS keys with build `a3f5aaf`. Syslinux consumed all eight. The trace also recorded one full report completing after the driver had rejected the transfer. With build `96226e9` all ten taps appeared at the prompt on the board, with occasional delayed echo in both the normal and diagnostic images. The operator observed a pause every six to eight taps through Sector Zero while the same stick and keyboard gave smooth input at the firmware-booted Syslinux prompt. With build `17dd7b1`, the operator reported smooth typing at the same prompt. With build `8ece1dc`, both typematic repeat and Ctrl+Alt+Delete worked. After rebooting at the USB stick's Syslinux prompt, the next lPXELINUX menu ignored the USB keyboard until OpenWrt booted and rebooted. The PXE-booted OpenWrt 6.18.64 session reported reboot mode `cold` and type `acpi`. Its 116-byte FADT has no ACPI reset register. With build `2a2687c` requesting a full POST, the next lPXELINUX menu still ignored the keyboard. On that run OpenWrt subsequently enumerated the keyboard successfully and accepted input. With build `672478c`, the operator could navigate the next lPXELINUX menu after Ctrl+Alt+Delete at the Kingston Syslinux prompt. The USB and PS/2 keyboards also worked with both connected. Build `24d04c3` previously booted the stick on UHCI port 2 in USB 1.1 mode. OpenWrt enumerated the Kingston DataTraveler 3.0 (`0951:1666`) on EHCI at 480 Mb/s. The firmware alone reached the Syslinux prompt and failed to load the kernel. PXE on the 3C905CX-TX-M required an updated iPXE with the 3Com fixes. |
| ASUS Pundit-R (P4R8L) | **Native EHCI confirmed on hardware, 2026-11-27.** Sector Zero detected the Kingston DataTraveler 3.0 on EHCI port 6 of the ATI SB200 (`00:13.2`, `1002:4345`, revision 01) and read its capacity. OpenWrt had reported 480 Mb/s on that port. Before the fix, Sector Zero used OHCI port 3 for the Kingston and OHCI port 2 for the front USBODE CD-ROM. Loading `generic.krn` from the Kingston took about 23 seconds through OHCI. With the fix, Sector Zero loaded it in about 3 seconds through EHCI, matching the board BIOS. Before native USB initialization, BIOS drive `0x80` returned MBR disk signature `57414c58`, matching the Kingston. After initialization, selecting the BIOS entry failed to read sector 0 with EDD status `AH=80h`. With build `a409e7d`, the operator selected `BIOS: Disk [0x80]` and successfully booted OpenWrt from the Kingston. |
| ASUS Pundit-R (PCI option ROM) | **OpenWrt boot confirmed on hardware, 2026-11-27.** The operator selected Sector Zero from the AMI F8 boot menu and booted OpenWrt from the Kingston USB stick. The option ROM is associated with the ATI SB200 EHCI controller (`1002:4345`). The BIOS image retains iPXE for the 3Com NIC (`10b7:9202`). |
| Linutop 2 (PCI option ROM) | **OpenWrt boot confirmed on hardware, 2026-11-27.** The operator used the `0` startup hotkey to enter Sector Zero and booted OpenWrt from the Kingston USB stick. Award Setup showed no separate Sector Zero boot item. The Linutop has no exposed COM port, so the serial hotkey was untested on this board. The operator also confirmed the updated Award BIOS image with the two-second countdown from build `00f7687`. |
| ECS K7S5A V3.1 (PCI option ROM) | **Confirmed on hardware, 2026-11-27.** The AMI BIOS ran Sector Zero in the 3Com NIC's option ROM slot (`10b7:9200`) in place of iPXE. Pressing `0` during POST selected Sector Zero, and the menu appeared after POST. |
| ECS K7S5A V3.1 (NEC PCI USB card) | **USB boot confirmed on hardware, 2026-11-27.** The operator booted the Kingston on EHCI port 2 after a scan of about ten seconds. OpenWrt identified the DataTraveler 3.0 (`0951:1666`) at 480 Mb/s on port 2 of the NEC EHCI function (`00:0b.2`, `1033:00e0`, rev 04). The Dell keyboard used the VIA UHCI function at `00:13.1`. The two SiS and two NEC OHCI root hubs had no attached devices in OpenWrt. |

### USBODE Circle and kernel loading on physical hardware

On 2026-11-27 the operator booted the emulated USB CD-ROM through Sector Zero on the ALIX 2D3 with Classic MacOS disabled. Optical boot and USB keyboard input also worked on the Advantech PCM-5825F, Linutop 2 and ECS K7S5A (Athlon XP). On the PCM-5825F, direct USB CD-ROM boot through the board's BIOS required Classic MacOS to be enabled.

On 2026-11-30 the operator booted FreeDOS on the Linutop 2 from the USBODE Circle through Sector Zero (`97df94c`). The `SZ_FD288` ISO uses El Torito 2.88 MB floppy emulation and reads its success message from the last cylinder. RenkuOS build 00105 reached its own bootloader on the same board and reported a page fault.

On the same board, Award printed `Have Option ROM can not be invoke` for `1022:2095` with iPXE and the 64 KiB Sector Zero trace ROM installed. Removing iPXE let POST advance with the identical trace ROM. The display then stayed on the PCI device table and DMI message with part of the volume label repeatedly redrawn. In the unpacked `ADA07LT.BIN`, offset `0xb064` rounds the option ROM header size up to 4 KiB pages. The allocator at `0xbc18` searches for contiguous shadow pages. Its carry return takes the branch at `0xb985` to the warning before the BIOS calls the ROM initialization entry. The release ROM occupies 32 KiB both before and after the floppy emulation change.

The operator also reproduced the hang on the Linutop 2 with the 32 KiB release ROM from `97df94c`, iPXE removed, and only the USB keyboard connected. Replacing just the Sector Zero module with its parent `707b9ab` restored operation on the board. The parent also worked with 780 bytes of padding, matching the newer ROM's 29 KiB POST allocation and 128 KiB resident allocation.

The `97df94c` option ROM still hung with the real-mode stack pointer set back to `0x0fd0` at both sites. Compared with the failing release, only the two immediate operands and the option ROM checksum changed.

With the VGA stage probe, the operator saw a brief blue indication and then the Award PCI listing and `Verifying DMI Pool Data`. Ctrl+Alt+Delete rebooted the machine. The operator reported that the monitor went black during the display transition, obscuring the marker. The stage letter and the timeout with no key pressed have not been observed on the board.

With the two-pause probe, the Linutop showed `SZ:P` and waited for `1` after accepting `0`. The operator saw `Boot menu selected!` before the DMI screen. Pressing `2` there produced no visible response. The second pause is in the tail of the staged RAM image, so this observation leaves entry into the INT 19h stub unconfirmed.

In this Award BIOS, the DMI callbacks precede the call at `E000:8602` that can grow the EBDA. The routine at `1000:2820` chooses its copy destination from the old EBDA segment in `0040:000E`. Sector Zero reserves its POST copy by reducing the conventional memory count in `0040:0013`. The later boot interrupt is at `F000:325C`.

With a 16 KiB gap above the staged image, the Linutop reached the INT 19h pause and printed `Guard map 8000   EBDA 9e80>9e40`. Award moved its EBDA from physical address `0x9e800` to `0x9e400`. Only the highest 1 KiB of the gap changed. Pressing `2` started Sector Zero and passed the staged image's CRC check.

The operator confirmed both release images on the Linutop, first `linutop2-sectorzero-ebda-noipxe.rom` and then `linutop2-ipxe-sectorzero-ebda.rom` with iPXE for the RTL8139. Both use the same Sector Zero module with the 16 KiB gap and the normal single-key POST prompt.

On the Linutop 2, before the keyboard repeat fix, the operator timed `geode.krn` (11,502,080 bytes) from Syslinux's loading message to the start of kernel decompression.

| Boot path | Kingston USB stick | USBODE Circle CD-ROM |
| --- | ---: | ---: |
| Sector Zero, normal build | 86 s | 85–86 s |
| Board BIOS | 19 s | 23 s |

With Sector Zero, Syslinux printed `ok` within about 1–2 seconds. The operator unplugged the Kingston immediately after `ok` and the kernel still started after the usual pause. With direct BIOS boot from the Kingston, the roughly 20-second wait preceded `ok`. Starting via PXE and selecting `LOCALBOOT` reproduced the direct BIOS behavior.

On the Linutop, a separate Syslinux probe of the BIOS floppy reset (INT 13h, AH=00h, DL=00h) returned within about a second. Both timestamps showed BIOS tick 913686, and the result was AH=80h with CF clear. During a subsequent boot from the Kingston through Sector Zero, Syslinux reached all three VGA markers (`CLEANUP`, `MOVE`, `LINUX`). Linux printed `early console in setup code` almost immediately. On the instrumented Geode kernel, the VGA marker stayed at `keyboard repeat INT16/0305` during the pause. Linux subsequently reached `early console in extract_kernel` and started decompressing. The operator also saw two or three extra P characters while typing `setupprobe` at the Syslinux prompt and a brief delay when retyping. This occurred before Linux issued its typematic request. Once the kernel was running, Linux reported no PNP PS/2 controller and timed out reading the i8042 control register after roughly 0.9 seconds.

After Sector Zero handled the USB repeat request locally, the operator booted `setupprobe` from the Kingston on EHCI port 1 with the USB keyboard on OHCI port 4. Linux reached `Decompressing Linux...` without the previous 85-second pause. No extra characters appeared while typing the label. At the photographed Syslinux prompt, the keyboard trace showed `RPT=0000`, `LATE=0000` and `ERR=0000`.

Record emulator and physical results separately. The ECS board adds an Athlon XP to the three Geode platforms. Native UHCI boot has been verified in QEMU and on the ECS board.

On the ECS K7S5A V3.1, the operator found that Plop 6 did not recognize the USB keyboard in its menu. Plop 5 accepted USB keyboard input in its menu. After booting through Plop 5, Syslinux accepted input only from the PS/2 keyboard at the `boot:` prompt.

## References

Plop 5 and the standard and serial builds of Plop 6 informed the initial feature and hardware comparison. GRUB's USB drivers separate controller scheduling from mass storage. Syslinux MEMDISK and ISOLINUX provide examples of the real-mode disk interface and consumers to boot in tests. RetroLoader provides a comparison for BIOS disk access and switching between real and protected mode. [RetroLoader source reviewed](https://github.com/ages2001/RetroLoader/tree/c2456cb0b9055311020a921e11a6082b59cf0194)
