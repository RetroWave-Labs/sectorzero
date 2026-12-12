# Working on Sector Zero

Sector Zero boots older x86 PCs with a legacy BIOS. Keep the freestanding core compatible with i486 and the
default COM1 console usable at 115200 8N1 on machines without VGA or an i8042. Use English for code, messages
and documentation.

## Source map

- `boot/` contains the NASM entry points for the Linux boot protocol, PXE, floppy, El Torito CD and PCI option ROM.
- `src/entry.asm` relocates the core, switches between real and protected mode, and installs the resident interrupt
  handlers. Preserve the register layout shared with `src/core.h`, the DMA alignment and the size limits in `core.ld`.
- `src/boot.c` handles the menu, boot media and resident disk service. Chainloaded BIOS programs can still call
  INT 13h to read the selected disk and INT 16h to use a USB keyboard. Keep the resident disk interface read-only.
- `src/platform.c` handles BIOS calls, VGA and serial I/O. `src/usb.c` handles enumeration and mass storage,
  and `src/keyboard.c` handles HID input. Each host controller has its own driver in `src/`.
- Keep diagnostic output behind `SECTORZERO_DEBUG`. The trace helpers live in `src/debug.h` and `diag/vga.c`.
- `tools/version.py` resolves the exact tag or short Git ID for both banners and their tests. The release
  job passes `SECTORZERO_TAG`. Keep the `VERSION` export placeholder in sync with the Git log format.

## Build and verify

Run commands from the repository root. The [README](README.md) lists build dependencies, boot examples and trace fields.

```sh
make
make build/sectorzero-trace.lkrn
make test
```

To test the menu after building, run `python3 tests/boot.py --case serial-menu --log-dir build/test-logs`.
The suite runs QEMU with disposable media. Use `--openwrt /path/to/initramfs-kernel.bin` to also boot a real kernel
through PXE, a USB disk and Syslinux. For a physical PXELINUX test, give the operator the path to
`build/sectorzero.lkrn`, or `build/sectorzero-trace.lkrn` for diagnostics. Record confirmed hardware results in the
[test matrix](ROADMAP.md#test-matrix).

## Before committing

Run `clang-format -i` on every changed C source and header before committing. The repository style uses four spaces
and a 120-column limit. Run these checks from the repository root.

```sh
clang-format --dry-run --Werror src/*.c src/*.h diag/*.c
git diff --check
```

Format NASM by hand, using the surrounding labels, directives and four-space instruction indentation. For
assembly-only formatting, rebuild the affected boot images and compare their payloads byte for byte.
