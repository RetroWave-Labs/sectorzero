bits 16
org 0x7c00
    xor ax,ax
    mov ds,ax
    mov es,ax
    mov ss,ax
    mov sp,0x7b00
    sti
%ifdef OPTICAL
    mov si,cd_success
    jmp print
cd_success: db "ISOLINUX PAYLOAD OK",13,10,0
%endif
    mov [drive],dl
%ifdef A20_TEST
    mov ax,0x2400                ; DOS may return to BIOS services with A20 off
    int 0x15
    jc fail
    call check_a20_off
    mov dl,[drive]
%endif
%ifdef ALIAS_DRIVE
    cmp dl,ALIAS_DRIVE
    jne fail
    cmp byte [0x475],ALIAS_DRIVE-0x80+1
    jne fail
%endif
%ifdef FLOPPY_SPT
    test dl,dl
    jnz fail
    mov ah,8
    int 0x13
    jc fail
    cmp cx,(79 << 8) | FLOPPY_SPT
    jne fail
    cmp dh,1
    jne fail
    xor dx,dx
    mov ax,0x4b01
    mov si,0x600
    int 0x13
    jc fail
    cmp word [si+1],FLOPPY_MEDIA ; media type and boot drive 00h
    jne fail
    cmp word [si+14],1          ; catalog requested one 512-byte sector
    jne fail
    xor ax,ax
    mov es,ax
    mov bx,0x7000
    mov ax,0x0202               ; cross a 2048-byte optical block boundary
    mov cx,4
    int 0x13
    jc fail
    cmp dword [0x7200],"NEXT"
    jne fail
%elifdef CHS_TEST
    mov ax,0x201
    mov cx,2
    xor dh,dh
    mov bx,0x7000
    int 0x13
    jc fail
%else
    mov ah,0x41
    mov bx,0x55aa
    int 0x13
    jc fail
    cmp bx,0xaa55
    jne fail
%ifdef RETRY_TEST
    mov dword [packet+8],37
%endif
    mov si,packet
    mov dl,[drive]
    mov ah,0x42
    int 0x13
    jc fail
%endif
%ifdef A20_TEST
    call check_a20_off
%endif
    cmp dword [0x7000],"DATA"
    jne fail
%ifdef FLOPPY_SPT
    ; The firmware's original A: is B: while the image is active.
    mov dx,1
    mov ax,0x0201
    mov cx,1
    int 0x13
    jc fail
    cmp dword [0x7000],"ORIG"
    jne fail
    mov dx,0x7f
    mov ax,0x4b00
    mov si,0x600
    int 0x13
    jc fail
    ; Termination restores the original drive number.
    xor dx,dx
    mov ax,0x0201
    mov cx,1
    mov bx,0x7000
    int 0x13
    jc fail
    cmp dword [0x7000],"ORIG"
    jne fail
%endif
%ifdef ALIAS_DRIVE
%if ALIAS_DRIVE == 0x81
    mov dl,0x80                 ; the firmware still serves the original IDE disk
    mov ah,0x42
    mov si,packet
    int 0x13
    jc fail
    cmp dword [0x7000],"BIOS"
    jne fail
%endif
%endif
%ifdef RESIDENT_TEST
    mov dl,[drive]
    mov ax,0x4300                ; extended write must report write protection
    mov si,packet
    int 0x13
    jnc fail
    cmp ah,3
    jne fail
    mov dword [packet+8],0x100000
    mov ah,0x42                  ; out-of-range read
    int 0x13
    jnc fail
    cmp word [packet+2],0
    jne fail
    mov word [packet+2],1
    mov dword [packet+8],1
    mov dl,[drive]
    mov ah,0x42
    int 0x13
    jc fail
    mov dl,0x81                  ; preexisting disk is still available
    mov ah,0x42
    int 0x13
    jc fail
    cmp dword [0x7000],"BIOS"
    jne fail
%endif
    mov si,success
    jmp print
fail: mov si,failure
print:
    lodsb
    test al,al
    jz .halt
    mov bl,al
    mov dx,0x3fd
.wait:
    in al,dx
    test al,32
    jz .wait
    mov al,bl
    mov dx,0x3f8
    out dx,al
    jmp print
.halt: hlt
    jmp .halt
%ifdef A20_TEST
check_a20_off:
    push es
    mov ax,0xffff
    mov es,ax
    mov ax,[0x600]
    mov cx,[es:0x610]
    not cx
    mov [0x600],cx
    cmp [es:0x610],cx
    mov [0x600],ax
    pop es
    jne fail
    ret
%endif
success: db "PAYLOAD READ OK",13,10,0
failure: db "PAYLOAD READ FAILED",13,10,0
drive: db 0
align 4
packet: db 16,0
    dw 1,0x7000,0
    dq 1
times 510-($-$$) db 0
dw 0xaa55
db "DATA"
%ifdef FLOPPY_SPT
times 3*512-($-$$) db 0
db "DATA"
times 4*512-($-$$) db 0
db "NEXT"
%else
times 1024-($-$$) db 0
%endif
