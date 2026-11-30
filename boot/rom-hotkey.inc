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
%ifdef SECTORZERO_DEBUG
    mov ax,[0x40e]
    mov [es:initial_ebda-boot_hook],ax
    call sample_guard
%endif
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

%ifndef SECTORZERO_DEBUG
%include "boot/rom-console.inc"
%endif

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
%ifdef SECTORZERO_DEBUG
    call report_post
%endif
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
%ifdef SECTORZERO_DEBUG
%include "diag/rom-post.inc"
; The INT 19h trace still needs the console after ROM shadow is reclaimed.
%include "boot/rom-console.inc"
%endif
hook_end:
hook_paragraphs equ (hook_end-boot_hook+15)/16
; Award can grow its EBDA down from the old address after option ROM INIT.
; Keep the top of our POST reservation empty until the INT 19h handoff.
ebda_guard_kib equ 16
hook_kib equ (16*hook_paragraphs+core_end-core+1023)/1024 + ebda_guard_kib
%ifdef SECTORZERO_DEBUG
%if ebda_guard_kib != 16
    %error "Update the 16-bit POST guard map to match the reserved guard"
%endif
%endif
