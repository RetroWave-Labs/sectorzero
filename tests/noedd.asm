; Test firmware: drive 80h is CHS only, other disks retain SeaBIOS EDD.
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
    cmp ah,0x25
    je .identify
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
.identify:
    cmp dl,0x80
    jb .chain
    cmp dl,0x82
    je .success                 ; firmware reports success but supplies no data
    ja .chain
    push si
    push di
    push cx
    mov si,.first_model-handler
    cmp dl,0x80
    je .copy
    mov si,.second_model-handler
.copy:
    lea di,[bx+2*27]
    mov cx,20
    cld
.word:
    cs lodsw
    xchg al,ah
    stosw
    loop .word
    pop cx
    pop di
    pop si
.success:
    xor ah,ah
    push bp
    mov bp,sp
    and word [ss:bp+6],~1
    pop bp
    iret
.first_model:  db '  Fixture CF'
    times 40-($-.first_model) db ' '
.second_model: db 'Fixture IDE 81'
    times 40-($-.second_model) db 0
original: dd 0
end:
align 16,db 0
core: incbin "build/sectorzero.bin"
