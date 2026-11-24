CC = gcc
LD = ld
NASM = nasm
CFLAGS = -m32 -march=i486 -Os -std=gnu11 -ffreestanding -fPIE -fvisibility=hidden -fno-stack-protector -fno-builtin -fno-asynchronous-unwind-tables -fno-jump-tables -fno-tree-switch-conversion -Wall -Wextra -Werror -Wno-array-bounds -MMD -MP
PCI_VENDOR ?= 0x1234
PCI_DEVICE ?= 0x1111
OBJECTS = $(patsubst src/%.c,build/%.o,$(wildcard src/*.c))

.PHONY: all test clean FORCE
all: build/sectorzero.lkrn build/sectorzero.pxe build/sectorzero.img build/sectorzero.iso build/sectorzero.rom

build:
	mkdir -p $@
build/%.o: src/%.c | build
	$(CC) $(CFLAGS) -c -o $@ $<
build/entry.o: src/entry.asm | build
	$(NASM) -f elf32 -o $@ $<
build/sectorzero.elf: build/entry.o $(OBJECTS) core.ld
	$(LD) -m elf_i386 -static --no-relax -z noexecstack -T core.ld -o $@ $(filter %.o,$^)
build/sectorzero.bin: build/sectorzero.elf
	objcopy -O binary $< $@
build/sectorzero.lkrn: boot/linux.asm build/sectorzero.bin
	$(NASM) -f bin -o $@ $<
build/sectorzero.img: boot/floppy.asm build/sectorzero.bin
	$(NASM) -f bin -o $@ $<
build/sectorzero.pxe: boot/pxe.asm | build
	$(NASM) -f bin -o $@ $<
build/cd/boot.img: boot/cd.asm build/sectorzero.bin
	mkdir -p $(@D)
	$(NASM) -f bin -o $@ $<
build/sectorzero.iso: build/cd/boot.img
	xorriso -as mkisofs -quiet -V SECTORZERO -b boot.img -no-emul-boot -boot-load-size $$(($$(stat -c %s $<) / 512)) -o $@ build/cd
build/sectorzero.rom: boot/rom.asm tools/rom.py build/sectorzero.bin FORCE
	$(NASM) -DPCI_VENDOR=$(PCI_VENDOR) -DPCI_DEVICE=$(PCI_DEVICE) -f bin -o $@ $<
	python3 tools/rom.py $@
test: all
	python3 tests/boot.py
clean:
	$(RM) -r build
-include $(OBJECTS:.o=.d)
