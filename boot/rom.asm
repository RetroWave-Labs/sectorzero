bits 16
org 0
db 0x55,0xaa,(rom_end-$$)/512
retf                            ; POST entry, BEV is invoked at boot
times 0x18-($-$$) db 0
dw pcir,pnp
align 16,db 0
pcir:
    db "PCIR"
    dw PCI_VENDOR,PCI_DEVICE,0,24
    db 0,0,0,2
    dw (rom_end-$$)/512,1
    db 0,0x80
    dw 0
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
align 16,db 0
core: incbin "build/sectorzero.bin"
db 0                            ; space for the whole-ROM checksum
align 512,db 0
rom_end:
