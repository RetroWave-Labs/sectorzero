OUTPUT_FORMAT(elf32-i386)
ENTRY(entry)
PHDRS {
  code PT_LOAD FLAGS(5);
  data PT_LOAD FLAGS(6);
}
SECTIONS {
  . = 0;
  .entry : { *(.entry) } :code
  .text : { *(.text*) }
  .rodata : { *(.rodata*) }
  .data : { *(.data*) *(.got*) } :data
  image_end = .;
  .rmstack (NOLOAD) : { *(.rmstack) } :data
  .bss (NOLOAD) : { *(.bss*) *(COMMON) }
  resident_end = ALIGN(., 1024);
  /DISCARD/ : { *(.comment*) *(.note*) *(.eh_frame*) *(.interp) *(.dynamic) *(.dyn*) *(.gnu*) *(.hash) }
  ASSERT(SIZEOF(.rel.dyn) == 0, "unexpected absolute pointer in core")
  ASSERT(rm_stack_top < 65536, "real-mode stack exceeds segment")
  ASSERT(image_end < 65520, "real-mode bootstrap copy exceeds 64 KiB")
  ASSERT(resident_end < 245760, "resident allocation exceeds 240 KiB")
}
