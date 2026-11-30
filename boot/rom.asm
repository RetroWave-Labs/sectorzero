bits 16
org 0
db 0x55,0xaa,(rom_end-$$)/512
%ifdef ROM_HOTKEY
    jmp near hotkey_init
%else
retf                            ; POST entry, BEV is invoked at boot
%endif
times 0x18-($-$$) db 0
%ifdef ROM_HOTKEY
dw pcir,0                       ; legacy INIT, even on a PnP BIOS
%else
dw pcir,pnp
%endif
align 16,db 0
pcir:
    db "PCIR"
    dw PCI_VENDOR,PCI_DEVICE,0,24
%ifndef PCI_CLASS
%define PCI_CLASS 0x020000
%endif
    db 0,PCI_CLASS & 255,(PCI_CLASS >> 8) & 255,PCI_CLASS >> 16
    dw (rom_end-$$)/512,1
    db 0,0x80
    dw 0
%ifdef ROM_HOTKEY
%include "boot/rom-hotkey.inc"
%else
pnp:
    db "$PnP",1,2
    dw 0
    db 0,0                      ; PnP checksum patched at build time
    dd 0
    dw vendor,product
    db 2,0,0,0x14
    dw 0,0,bev,0
    dd 0
vendor: db "Sector Zero",0
product: db "Sector Zero Boot Loader",0
bev:
    mov ax,cs
    add ax,(core-$$)/16
    push ax
    push word 0
    retf
%endif
align 16,db 0
%ifndef CORE_FILE
%define CORE_FILE "build/sectorzero.bin"
%endif
core: incbin CORE_FILE
core_end:
db 0                            ; space for the whole-ROM checksum
align 512,db 0
%ifdef ROM_SLOT_BYTES
    times ROM_SLOT_BYTES-($-$$) db 0
%endif
rom_end:
