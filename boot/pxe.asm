bits 16
org 0x7c00
jmp 0:start
start:
    cld
    xor ax,ax
    mov ds,ax
    cmp dword [es:bx],"PXEN"
    je .pxenv
    mov bp,sp
    les bx,[ss:bp+4]
    cmp dword [es:bx],"!PXE"
    jne .bios
    mov eax,[es:bx+16]
    jmp .found
.bios:
    mov ax,0x5650
    int 0x1a
    jc error
    cmp ax,0x564e
    jne error
.pxenv:
    cmp word [es:bx+4],"V+"
    jne error
    mov eax,[es:bx+10]           ; PXENV+ real-mode entry point
.found:
    mov [cs:api],eax
    xor ax,ax
    mov ds,ax
    mov di,cached
    mov bx,0x71
    call pxe
    jnz error
    les si,[cached+6]
    mov eax,[es:si+20]           ; BOOTP siaddr, next server
    mov [open+2],eax
    mov eax,[es:si+24]
    mov [open+6],eax
    mov di,open
    mov bx,0x20
    call pxe
    jnz error
    cmp word [open+140],512
    ja error
    cmp word [open+140],0
    je error
    mov di,read
    mov bx,0x22
.next:
    mov ax,[open+140]
    mov [read+4],ax
    call pxe
    jnz error
    mov ax,[read+4]
    cmp ax,[open+140]
    ja error
    mov di,[loaded]
    mov dx,di
    add dx,ax
    jc error
    mov dx,0x1000
    mov es,dx
    mov cx,ax
    mov si,buffer
    cld
    rep movsb
    mov [loaded],di
    mov di,read
    cmp ax,[open+140]
    jb .done
    jmp .next
.done:
    mov di,close
    mov bx,0x21
    call pxe
    mov ax,0x1000
    mov es,ax
    cmp dword [es:12],"SZ86"
    jne error
    movzx eax,word [loaded]
    cmp eax,[es:16]
    jne error
    xor dl,dl
    jmp 0x1000:0
pxe:
    pusha
    push ds
    pop es
    push es
    push di
    push bx
    call far [cs:api]
    add sp,6
    xor dx,dx
    mov ds,dx
    popa
    cmp word [di],0
    ret
error:
    mov dx,0x3fb
    mov al,0x80
    out dx,al
    mov dx,0x3f8
    mov al,1
    out dx,al
    inc dx
    xor al,al
    out dx,al
    mov dx,0x3fb
    mov al,3
    out dx,al
    mov si,message
.print:
    mov cx,0xffff
    mov dx,0x3fd
.ready:
    in al,dx
    test al,0x20
    loopz .ready
    mov dx,0x3f8
    cs lodsb
    test al,al
    jz .return
    out dx,al
    jmp .print
.return:
    retf
api: dd 0
cached: dw 0,3,0,0,0,0
open: dw 0
    dd 0,0
name: db "sectorzero.bin",0
    times 128-($-name) db 0
    dw 0x4500,512
read: dw 0,0,512,buffer,0
loaded: dw 0
close: dw 0
message: db "Sector Zero: PXE download failed",13,10,0
buffer: times 512 db 0
