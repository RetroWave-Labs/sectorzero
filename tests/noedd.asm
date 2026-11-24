; Test fixture: a BIOS that supports CHS on drive 80h but has no EDD.
bits 16
org 0
    cli
    xor ax,ax
    mov ds,ax
    dec word [0x413]
    mov ax,[0x413]
    shl ax,6
    mov es,ax
    mov eax,[0x4c]
    mov [cs:original],eax
    mov word [0x4c],0
    mov [0x4e],es
    push cs
    pop ds
    mov si,handler
    xor di,di
    mov cx,end-handler
    cld
    rep movsb
    mov ax,cs
    add ax,(core-$$)/16
    push ax
    push word 0
    retf
handler:
    cmp dl,0x80
    jne .chain
    cmp ah,0x41
    jb .chain
    mov ah,1
    push bp
    mov bp,sp
    or word [ss:bp+6],1
    pop bp
    iret
.chain:
    jmp far [cs:original-handler]
original: dd 0
end:
align 16,db 0
core: incbin "build/sectorzero.bin"
