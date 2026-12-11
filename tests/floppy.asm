; A physical floppy boot sector with a DOS-style drive byte at offset 24h.
; UNIT identifies the image, BOOT_DL the logical unit expected at handoff.
bits 16
org 0x7c00
    jmp short start
    times 0x24-($-$$) db 0
drive_byte: db BOOT_DL
start:
    xor ax,ax
    mov ds,ax
    mov ss,ax
    mov sp,0x7b00
    sti
    cmp dl,BOOT_DL
    jne fail
    call read_marker             ; use DL as supplied by the boot loader
    cmp al,'A'+UNIT
    jne fail
    mov dl,[drive_byte]          ; MS-DOS reloads its drive byte instead
    call read_marker
    cmp al,'A'+UNIT
    jne fail
    ; The images are write protected. Check BIOS status survives the swap.
    mov ax,0x0301
    int 0x13
    jnc fail
    cmp ah,3
    jne fail
    cmp dl,BOOT_DL
    jne fail
    mov ah,8
    int 0x13
    jc fail
    cmp dl,DRIVES                ; geometry returns a count, not a drive ID
    jne fail
    cmp bl,4-2*UNIT              ; A: 1.44 MB (4), B: 1.2 MB (2)
    jne fail
%if DRIVES == 2
    mov dl,BOOT_DL ^ 1
    call read_marker
    cmp al,'A'+(UNIT ^ 1)
    jne fail
%endif
    mov dl,0x80                  ; hard disk numbering stays with the BIOS
    call read_marker
    cmp al,'H'
    jne fail
    mov si,ok
    jmp print
read_marker:
    xor ax,ax
    mov es,ax
    mov ax,0x0201
    mov bx,0x7000
    mov cx,2
    xor dh,dh
    int 0x13
    jc fail
    mov al,[0x7000]
    ret
fail:
    mov si,error
print:
    lodsb
    test al,al
    jz .halt
    mov dx,0x3f8
    out dx,al
    jmp print
.halt:
    hlt
    jmp .halt
ok: db 'FLOPPY ', 'A'+UNIT, ' AS ', 'A'+BOOT_DL, ' OK',13,10,0
error: db 'FLOPPY TEST FAILED',13,10,0
    times 510-($-$$) db 0
%if UNIT == 1
    dw 0xaa55
%else
    dw 0                         ; old floppy sectors can be unsigned
%endif
    db 'A'+UNIT                  ; first byte of CHS 0/0/2
