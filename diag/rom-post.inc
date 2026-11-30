; The same routine samples the guard from ROM at INIT and from RAM at INT 19h.
; ES points to the copied stub. Bit 0 of DX represents the lowest 1 KiB.
sample_guard:
    push ds
    mov ax,es
    add ax,(hook_kib-ebda_guard_kib)*64
    mov ds,ax
    xor si,si
    mov di,guard_hashes-boot_hook
    mov bx,1
    xor dx,dx
.page:
    mov eax,2166136261          ; FNV-1a over one KiB
    mov cx,1024
.byte:
    xor al,[si]
    inc si
    imul eax,eax,16777619
    loop .byte
    cmp eax,[es:di]
    mov [es:di],eax
    je .next
    or dx,bx
.next:
    add di,4
    shl bx,1
    jnz .page
    pop ds
    ret

report_post:
    pushad
    push ds
    push es
    push cs
    pop es
    cld
    call sample_guard
    mov ax,dx
    mov di,map_field-boot_hook
    call .hex
    mov ax,[cs:initial_ebda-boot_hook]
    mov di,old_field-boot_hook
    call .hex
    mov ax,[0x40e]
    mov di,new_field-boot_hook
    call .hex
    call open_com1
    mov si,post_line-boot_hook
    call put_string
    call close_com1
    pop es
    pop ds
    popad
    ret
.hex:
    mov bx,ax
    mov cx,4
.digit:
    rol bx,4
    mov al,bl
    and al,15
    cmp al,10
    jb .decimal
    add al,'a'-'0'-10
.decimal:
    add al,'0'
    stosb
    loop .digit
    ret

post_line:    db 13,10,"INT 19h: Guard map "
map_field:    db "0000  EBDA "
old_field:    db "0000>"
new_field:    db "0000",13,10,0
initial_ebda: dw 0
guard_hashes: times 16 dd 0
