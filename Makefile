CC = gcc
LD = ld
NASM = nasm
CFLAGS = -m32 -march=i486 -Os -std=gnu11 -ffreestanding -fPIE -fvisibility=hidden -fno-stack-protector -fno-builtin -fno-asynchronous-unwind-tables -fno-jump-tables -fno-tree-switch-conversion -Wall -Wextra -Werror -Wno-array-bounds -MMD -MP
PCI_VENDOR ?= 0x1234
PCI_DEVICE ?= 0x1111
PCI_CLASS ?= 0x020000
OBJECTS = $(patsubst src/%.c,build/%.o,$(wildcard src/*.c))
TRACE_OBJECTS = $(patsubst build/%.o,build/trace/%.o,$(OBJECTS)) build/trace/vga.o
MENU_TRACE_OBJECTS = $(patsubst build/%.o,build/menu-trace/%.o,$(OBJECTS)) build/menu-trace/vga.o

HOTKEY_SOURCES = boot/rom.asm boot/rom-hotkey.inc boot/rom-console.inc

.PHONY: all test size-report clean FORCE
all: build/sectorzero.lkrn build/sectorzero.pxe build/sectorzero.img build/sectorzero.iso build/sectorzero.rom

build:
	mkdir -p $@
build/VERSION: FORCE | build
	@version=$$(python3 tools/version.py) || exit 1; \
	if [ ! -f $@ ] || [ "$$version" != "$$(cat $@)" ]; then \
		printf '%s\n' "$$version" > $@; \
	fi
build/boot.o build/trace/boot.o build/menu-trace/boot.o: private override CPPFLAGS += -DSECTORZERO_VERSION='"$(file <build/VERSION)"'
build/boot.o build/trace/boot.o build/menu-trace/boot.o: build/VERSION
build/%.o: src/%.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<
build/entry.o: src/entry.asm | build
	$(NASM) -f elf32 -o $@ $<
build/sectorzero.elf: build/entry.o $(OBJECTS) core.ld
	$(LD) -m elf_i386 -static --no-relax -z noexecstack -T core.ld -o $@ $(filter %.o,$^)
build/sectorzero.bin: build/sectorzero.elf
	objcopy -O binary $< $@
build/sectorzero.lkrn: boot/linux.asm build/sectorzero.bin
	$(NASM) -f bin -o $@ $<
build/floppy-post.o: tests/floppy-post.c src/core.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Isrc -c -o $@ $<
build/floppy-post.lkrn: build/entry.o $(OBJECTS) build/floppy-post.o core.ld boot/linux.asm
	$(LD) -m elf_i386 -static --no-relax -z noexecstack -T core.ld --wrap=menu --wrap=usb_scan -o build/floppy-post.elf $(filter %.o,$^)
	objcopy -O binary build/floppy-post.elf build/floppy-post.bin
	$(NASM) -DCORE_FILE='"build/floppy-post.bin"' -f bin -o $@ boot/linux.asm
build/usb-transport.o build/usb-periodic.o: build/%.o: tests/%.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Isrc -c -o $@ $<
build/usb-transport.lkrn: build/entry.o $(filter-out build/usb.o build/ehci.o,$(OBJECTS)) build/usb-transport.o build/usb-periodic.o core.ld boot/linux.asm
	$(LD) -m elf_i386 -static --no-relax -z noexecstack -T core.ld --wrap=menu --wrap=uhci_transfer --wrap=ehci_transfer --wrap=reg_wait -o build/usb-transport.elf $(filter %.o,$^)
	objcopy -O binary build/usb-transport.elf build/usb-transport.bin
	$(NASM) -DCORE_FILE='"build/usb-transport.bin"' -f bin -o $@ boot/linux.asm
build/sectorzero-usb11.lkrn: boot/linux.asm build/sectorzero.bin
	$(NASM) -DUSB11_ONLY -f bin -o $@ $<
build/trace build/menu-trace:
	mkdir -p $@
# Use the compact i486 profile for the diagnostic ROM's fixed 32 KiB slot.
$(MENU_TRACE_OBJECTS): private override CFLAGS += -mpreferred-stack-boundary=2 -fomit-frame-pointer -fno-move-loop-invariants
$(MENU_TRACE_OBJECTS): Makefile
build/trace/%.o: src/%.c | build/trace
	$(CC) $(CPPFLAGS) $(CFLAGS) -DSECTORZERO_DEBUG -c -o $@ $<
build/menu-trace/%.o: src/%.c | build/menu-trace
	$(CC) $(CPPFLAGS) $(CFLAGS) -DSECTORZERO_DEBUG -DSECTORZERO_MENU_TRACE_ONLY -c -o $@ $<
build/trace/vga.o: diag/vga.c | build/trace
	$(CC) $(CPPFLAGS) $(CFLAGS) -DSECTORZERO_DEBUG -Isrc -c -o $@ $<
build/menu-trace/vga.o: diag/vga.c | build/menu-trace
	$(CC) $(CPPFLAGS) $(CFLAGS) -DSECTORZERO_DEBUG -DSECTORZERO_MENU_TRACE_ONLY -Isrc -c -o $@ $<
build/trace/sectorzero.elf: build/entry.o $(TRACE_OBJECTS) core.ld
	$(LD) -m elf_i386 -static --no-relax -z noexecstack -T core.ld -o $@ $(filter %.o,$^)
build/menu-trace/sectorzero.elf: build/entry.o $(MENU_TRACE_OBJECTS) core.ld
	$(LD) -m elf_i386 -static --no-relax -z noexecstack -T core.ld -o $@ $(filter %.o,$^)
build/%/sectorzero.bin: build/%/sectorzero.elf
	objcopy -O binary $< $@
build/sectorzero-trace.lkrn: boot/linux.asm build/trace/sectorzero.bin
	$(NASM) -DCORE_FILE='"build/trace/sectorzero.bin"' -f bin -o $@ $<
build/sectorzero.img: boot/floppy.asm build/sectorzero.bin
	$(NASM) -f bin -o $@ $<
build/sectorzero.pxe: boot/pxe.asm | build
	$(NASM) -f bin -o $@ $<
build/cd/boot.img: boot/cd.asm build/sectorzero.bin
	mkdir -p $(@D)
	$(NASM) -f bin -o $@ $<
build/sectorzero.iso: build/cd/boot.img
	xorriso -as mkisofs -quiet -V SECTORZERO -b boot.img -no-emul-boot \
		$(if $(SOURCE_DATE_EPOCH),--set_all_file_dates "=$$SOURCE_DATE_EPOCH") \
		-boot-load-size $$(($$(stat -c %s $<) / 512)) -o $@ build/cd
build/sectorzero.rom: boot/rom.asm tools/rom.py build/sectorzero.bin FORCE
	$(NASM) -DPCI_VENDOR=$(PCI_VENDOR) -DPCI_DEVICE=$(PCI_DEVICE) -DPCI_CLASS=$(PCI_CLASS) -f bin -o $@ $<
	python3 tools/rom.py $@
build/sectorzero-hotkey.rom: $(HOTKEY_SOURCES) tools/rom.py build/sectorzero.bin FORCE
	$(NASM) -DROM_HOTKEY -DPCI_VENDOR=$(PCI_VENDOR) -DPCI_DEVICE=$(PCI_DEVICE) -DPCI_CLASS=$(PCI_CLASS) -f bin -o $@ $<
	python3 tools/rom.py $@
build/sectorzero-hotkey-trace.rom: $(HOTKEY_SOURCES) diag/rom-post.inc tools/rom.py build/trace/sectorzero.bin FORCE
	$(NASM) -DROM_HOTKEY -DSECTORZERO_DEBUG -DCORE_FILE='"build/trace/sectorzero.bin"' -DPCI_VENDOR=$(PCI_VENDOR) -DPCI_DEVICE=$(PCI_DEVICE) -DPCI_CLASS=$(PCI_CLASS) -f bin -o $@ $<
	python3 tools/rom.py $@
build/sectorzero-hotkey-menu32.rom: $(HOTKEY_SOURCES) diag/rom-post.inc tools/rom.py build/menu-trace/sectorzero.bin FORCE
	$(NASM) -DROM_HOTKEY -DSECTORZERO_DEBUG -DROM_SLOT_BYTES=32768 -DCORE_FILE='"build/menu-trace/sectorzero.bin"' -DPCI_VENDOR=$(PCI_VENDOR) -DPCI_DEVICE=$(PCI_DEVICE) -DPCI_CLASS=$(PCI_CLASS) -f bin -o $@ $<
	python3 tools/rom.py $@
size-report: build/sectorzero.rom build/sectorzero-hotkey.rom
	python3 tools/size-report.py
test: all
	python3 tests/boot.py
clean:
	$(RM) -r build
-include $(OBJECTS:.o=.d) build/usb-transport.d build/usb-periodic.d $(wildcard build/trace/*.d build/menu-trace/*.d)
