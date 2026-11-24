bits 16
org 0x7c00
jmp 0:start
start:
    cli
    xor ax,ax
    mov ds,ax
    mov ss,ax
    mov sp,0x7c00
    sti
    mov [drive],dl
    mov ax,0x1000
    mov es,ax
    xor bx,bx
    mov si,1
.next:
    mov di,3
.retry:
    mov ax,si
    xor dx,dx
    mov cx,18
    div cx
    mov cl,dl
    inc cl
    mov dh,al
    and dh,1
    shr ax,1
    mov ch,al
    mov dl,[drive]
    mov ax,0x0201
    int 0x13
    jnc .ok
    xor ah,ah
    int 0x13
    dec di
    jnz .retry
    int 0x18
.ok:
    add bx,512
    inc si
    cmp si,1+((core_end-core+511)/512)
    jb .next
    mov dl,[drive]
    jmp 0x1000:0
drive: db 0
times 510-($-$$) db 0
dw 0xaa55
%ifndef CORE_FILE
%define CORE_FILE "build/sectorzero.bin"
%endif
core: incbin CORE_FILE
core_end:
times 1474560-($-$$) db 0
