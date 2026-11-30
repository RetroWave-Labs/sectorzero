; Simulate the end of POST with a private EBDA below SeaBIOS's own data.
bits 16
org 0
top_kib equ 576
    jmp test_post
%include "boot/rom-hotkey.inc"

core:
    cmp dword [cs:tail-core],"TAIL"
    jne failed
    mov ax,[0x413]
%ifdef KEEP_MEMORY_COUNT
    cmp ax,top_kib-1            ; release up to the new EBDA
%else
    cmp ax,top_kib-hook_kib-1   ; preserve a later POST reservation
%endif
    jne failed
    mov si,passed-core
    jmp print
failed:
    mov si,error-core
print:
    cs lodsb
    test al,al
    jz .stop
    mov bl,al
    mov dx,0x3fd
.wait:
    in al,dx
    test al,32
    jz .wait
    mov dx,0x3f8
    mov al,bl
    out dx,al
    jmp print
.stop:
    hlt
    jmp .stop
passed: db "POST EBDA OK",13,10,0
error:  db "POST EBDA FAILED",13,10,0
    times 1024-($-core) db 0
tail: dd "TAIL"
core_end:

test_post:
    xor ax,ax
    mov ds,ax
    mov word [0x413],top_kib
    push cs
    call hotkey_init            ; real INIT entry returns with RETF
    cli
    mov ax,(top_kib-1)*64
    mov [0x40e],ax
    mov es,ax
    xor di,di
    mov cx,512
    mov ax,0xa5a5
    cld
    rep stosw                   ; firmware writes the new 1 KiB of EBDA
%ifndef KEEP_MEMORY_COUNT
    dec word [0x413]            ; Award also debits the conventional RAM count
%endif
    int 0x19
