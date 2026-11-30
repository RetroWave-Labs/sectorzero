; Legacy option ROM. Only an explicit request arms INT 19h. Return to POST
; even then, so later option ROMs and BIOS disk enumeration can finish.
hotkey_init:
    pushfd
    pushad
    push ds
    push es
    xor ax,ax
    mov ds,ax
    cld
    cli
    call open_com1
    sti
    push bx
    push cx
    mov si,prompt
    call put_string
    mov bl,'2'
    mov si,[0x46c]
.second:
    mov al,bl
    call put_char
    cmp bl,'0'
    je .newline
    mov di,18                   ; BIOS ticks per second, approximately
    mov ecx,0x100000            ; bounded even if POST has masked IRQ0
.poll:
    cmp word [0x16*4+2],0
    je .serial
    pushad
    xor ax,ax                   ; an empty IRET stub leaves ZF set
    mov ah,1
    int 0x16
    jz .empty
    cmp al,'0'
    jne .other_key              ; leave it available to the next BIOS client
    xor ah,ah
    int 0x16
    popad
    jmp .arm
.other_key:
    popad
    jmp .newline
.empty:
    popad
.serial:
    test bp,bp
    jz .tick
    mov dx,0x3fd
    in al,dx
    test al,1
    jz .tick
    mov dx,0x3f8
    in al,dx
    cmp al,'0'
    je .arm
    jmp .newline
.tick:
    mov ax,[0x46c]
    cmp ax,si
    je .spin
    mov si,ax
    dec di
    jz .next_second
.spin:
    dec ecx
    jnz .poll
.next_second:
    dec bl
    mov al,8                    ; overwrite the digit on VGA and serial
    call put_char
    jmp .second
.arm:
    cli
    mov ax,[0x413]              ; POST can reuse the option ROM shadow after INIT
    cmp ax,128+hook_kib
    jb .unavailable
    cmp ax,640
    ja .unavailable
    sub ax,hook_kib
    mov [0x413],ax
    shl ax,6
    mov es,ax
    xor di,di
    mov si,boot_hook
    mov cx,hook_end-boot_hook
    cs rep movsb
    mov eax,[0x19*4]
    mov [es:previous_hook-boot_hook],eax
    mov ax,es
    add ax,hook_paragraphs
    mov [es:core_seg-boot_hook],ax
    push es
    mov es,ax
    xor di,di
    mov si,core
    mov cx,core_end-core
    cs rep movsb
    pop es
    mov word [0x19*4],0
    mov [0x19*4+2],es
    mov si,selected
    jmp .report
.unavailable:
    mov si,unavailable
.report:
    sti
    call put_string
.newline:
    mov al,13
    call put_char
    mov al,10
    call put_char
    cli
    pop cx
    pop bx
    call close_com1
    pop es
    pop ds
    popad
    popfd
    retf

; Save LCR, IER and divisor in BH, BL and CX. Leave FIFOs and modem lines
; as configured by the firmware. BP is zero if the port is absent.
open_com1:
    xor bp,bp
    mov dx,0x3fd
    in al,dx
    cmp al,0xff
    je .done
    inc bp
    mov dl,0xfb
    in al,dx
    mov bh,al
    mov al,3
    out dx,al
    mov dl,0xf9
    in al,dx
    mov bl,al
    xor al,al
    out dx,al
    mov dl,0xfb
    mov al,0x83
    out dx,al
    mov dl,0xf8
    in al,dx
    mov cl,al
    mov al,1
    out dx,al
    inc dx
    in al,dx
    mov ch,al
    xor al,al
    out dx,al
    mov dl,0xfb
    mov al,3
    out dx,al
.done:
    ret

close_com1:
    test bp,bp
    jz .done
    push cx
    mov dx,0x3fd
    mov cx,0x1000               ; finish sending before restoring the divisor
.drain:
    in al,dx
    test al,0x40
    loopz .drain
    pop cx
    mov dx,0x3fb
    mov al,0x83
    out dx,al
    mov dl,0xf8
    mov al,cl
    out dx,al
    inc dx
    mov al,ch
    out dx,al
    mov dl,0xfb
    mov al,3
    out dx,al
    mov dl,0xf9
    mov al,bl
    out dx,al
    mov dl,0xfb
    mov al,bh
    out dx,al
.done:
    ret

put_string:
    cs lodsb
    test al,al
    jz .done
    call put_char
    jmp put_string
.done:
    ret

put_char:
    pusha
    mov bl,al
    test bp,bp
    jz .video
    mov dx,0x3fd
    mov cx,0x1000
.tx:
    in al,dx
    test al,0x20
    loopz .tx
    jz .video
    mov dl,0xf8
    mov al,bl
    out dx,al
.video:
    cmp word [0x44a],0          ; VGA text columns initialized by POST
    je .done
    cmp word [0x10*4+2],0
    je .done
    mov al,bl
    mov ah,0x0e
    mov bh,[0x462]
    mov bl,7
    int 0x10
.done:
    popa
    ret

prompt:      db 13,10,"Sector Zero Boot Loader - Press 0 for boot menu: ",0
selected:    db 8,"Boot menu selected!",0
unavailable: db 8,"Sector Zero unavailable.",0

; This stub executes from offset zero in conventional RAM. The ROM may be
; read-only. On first use leave a far jump to the previous hook in case a
; later ROM chained to us, and return our memory if we still own the top.
boot_hook:
    jmp short .run
    times 3 db 0
previous_hook: dd 0
core_seg: dw 0
boot_hook.run:
    cli
    xor ax,ax
    mov ds,ax
    mov eax,[cs:previous_hook-boot_hook]
    mov [cs:1],eax
    mov byte [cs:0],0xea
    mov bx,cs
    cmp [0x19*4+2],bx
    jne .enter
    cmp word [0x19*4],0
    jne .enter
    mov [0x19*4],eax
    shr bx,6
    cmp [0x413],bx
    jne .enter
    ; A BIOS can also move the EBDA without adjusting the memory count.
    ; Reclaim only the part of our reservation still below its new start.
    mov ax,[0x40e]
    shr ax,6
    sub ax,bx
    cmp ax,hook_kib
    jbe .reclaim
    mov ax,hook_kib
.reclaim:
    add [0x413],ax
.enter:
    push word [cs:core_seg-boot_hook]
    push word 0
    retf
hook_end:
hook_paragraphs equ (hook_end-boot_hook+15)/16
; Award can grow its EBDA down from the old address after option ROM INIT.
; Keep the top of our POST reservation empty until the INT 19h handoff.
ebda_guard_kib equ 16
hook_kib equ (16*hook_paragraphs+core_end-core+1023)/1024 + ebda_guard_kib
