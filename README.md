# Sector Zero

Sector Zero is a boot manager for older x86 PCs with a legacy BIOS. Its main use case is a PC that can start from PXE, floppy, or CD but cannot boot the USB device you want to use. Sector Zero will drive the USB controller, let you pick the device from a text menu, and keep it readable while its bootloader starts.

The menu is designed for both VGA and a two-way serial console on COM1 at 115200 8N1. A headless machine can use the serial path from startup through device selection. Output after the handoff depends on the selected bootloader and operating system.

**Project status:** design stage. The first end-to-end USB test will start Sector Zero from PXE, select a USB stick over serial, and verify that Syslinux loads an OpenWrt kernel from that stick.

## Planned boot support

Sector Zero will start from PXE (directly or through PXELINUX), a 1.44 MB floppy, or a bootable CD. A self-contained PCI option ROM is also planned for cards with enough ROM capacity and systems with compatible firmware.

From the menu, you can select one of the planned boot targets:

- A USB stick or hard disk with a bootable MBR or partition.
- A USB CD-ROM with an x86 El Torito no-emulation image.
- A local hard disk, or a local bootable CD if the BIOS can read the optical drive.

USB storage support will cover UHCI, OHCI, and EHCI controllers. The first release targets devices connected directly to the PC and exposes USB storage to the next bootloader as read-only.

See the [implementation and hardware test plan](ROADMAP.md) for the build order and acceptance criteria.
