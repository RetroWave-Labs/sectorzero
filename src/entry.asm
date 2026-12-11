bits 16
section .entry progbits alloc exec write align=16
global entry, regs, bios_op, resident_base, firmware, jump_address, jump_si, boot_drive
extern menu, service, usb_bios_key, usb_set_typematic, image_end, resident_end
entry:
    jmp short bootstrap
global usb11_only
usb11_only: db 0                 ; core header offset 2, set by the USB 1.1 wrapper
    align 4,db 0
global ram_start, ram_bytes
ram_start: dd 0
ram_bytes: dd 0
db "SZ86"
dd image_end
dw boot_cmdline                  ; core header offset 20, used by the Linux wrapper
bootstrap:
    cli
    cld
    xor ax,ax
    mov ds,ax
    mov ax,[0x413]
    mov bp,ax
    shl ax,6
    ; Round down to a page so controller structures keep their DMA alignment.
    and ax,0xff00
    mov ebx,resident_end
    add ebx,4095
    shr ebx,12
    shl bx,8
    sub ax,bx
    jc .fail
    cmp ax,0x2000
    jb .fail
    mov es,ax
    shr ax,6
    mov [0x413],ax
    push cs
    pop ds
    xor si,si
    xor di,di
    mov cx,image_end
    rep movsb
    mov [es:old_conventional],bp
    push es
    push word relocated
    retf
.fail:
    sti
    int 0x18
    jmp $
relocated:
    mov ax,cs
    mov ds,ax
    mov ss,ax
    mov sp,rm_stack_top
    movzx eax,ax
    shl eax,4
    mov [resident_base],eax
    mov [gdt16+2],ax
    shr eax,16
    mov [gdt16+4],al
    mov eax,[resident_base]
    add eax,gdt
    mov [gdtr+2],eax
    mov eax,[resident_base]
    add eax,protected
    mov [pmjump],eax
    mov [rmjump+2],cs
    mov [boot_drive],dl
    o32 sgdt [original_gdt]
    jmp enter_pm

align 8
gdt: dq 0
    dq 0x00cf9a000000ffff       ; flat code and data
    dq 0x00cf92000000ffff
gdt16: dq 0x00009a000000ffff
    dq 0x000092000000ffff       ; 16-bit real-mode stack and data limits
gdtr: dw $-gdt-1
    dd 0
pmjump: dd 0
    dw 8
rmjump: dw real
    dw 0
enter_pm:
    cli
    mov ebx,[resident_base]
    lgdt [gdtr]
    mov eax,cr0
    or al,1
    mov cr0,eax
    jmp dword far [pmjump]
bits 32
protected:
    mov ax,16
    mov ds,ax
    mov es,ax
    mov ss,ax
    cld
    ; ESP still belongs to a segmented caller. Touch no stack until the
    ; correct flat stack has been selected.
    cmp byte [ebx+mode],1
    je .resume
    lea esp,[ebx+stack_top]
    cmp byte [ebx+mode],2
    je .service
    lea edi,[ebx+image_end]
    mov ecx,resident_end
    sub ecx,image_end
    xor eax,eax
    rep stosb
    call menu
    ud2
.resume:
    mov esp,[ebx+pm_stack]
    popad
    ret
.service:
    cmp byte [ebx+service_kind],2
    jne .disk
    cmp byte [ebx+regs+1],3
    jne .key
    call usb_set_typematic
    jmp short .return
.key:
    xor eax,eax
    test byte [ebx+regs+1],0x0f ; only AH=00/10 consumes the key
    setz al
    push eax
    call usb_bios_key
    add esp,4
    mov [ebx+bios_keycode],ax
    jmp short .return
.disk:
    call service
.return:
    mov byte [ebx+mode],3
    jmp leave_pm
firmware:
    pushad
    call .here
.here:
    pop ebx
    sub ebx,.here
    mov [ebx+pm_stack],esp
    mov byte [ebx+mode],1
leave_pm:
    jmp word 0x18:protected16
bits 16
protected16:
    mov ax,0x20
    mov ss,ax
    mov ds,ax
    mov es,ax
    mov eax,cr0
    and al,0xfe
    mov cr0,eax
    jmp far [cs:rmjump]
real:
    mov ax,cs
    mov ds,ax
    mov es,ax
    mov ss,ax
    mov sp,rm_stack_top
    cmp byte [mode],3
    je service_return
    mov al,[bios_op]
    cmp al,0xf0
    je install
    cmp al,0xf1
    je launch
    mov [interrupt+1],al
    call load_regs
    sti
interrupt: int 0x10
    pushf
    pop word [cs:regs+28]
    cli
    call save_regs
    push cs
    pop ds
    jmp enter_pm

save_regs:
    mov [cs:regs],eax
    mov [cs:regs+4],ebx
    mov [cs:regs+8],ecx
    mov [cs:regs+12],edx
    mov [cs:regs+16],esi
    mov [cs:regs+20],edi
    mov [cs:regs+24],ds
    mov [cs:regs+26],es
    ret
load_regs:
    mov eax,[cs:regs]
    mov ebx,[cs:regs+4]
    mov ecx,[cs:regs+8]
    mov edx,[cs:regs+12]
    mov esi,[cs:regs+16]
    mov edi,[cs:regs+20]
    mov ds,[cs:regs+24]
    mov es,[cs:regs+26]
    ret
install:
    xor ax,ax
    mov es,ax
    mov bx,floppy_swap_interrupt
    cmp byte [swap_floppies],0
    jne .disk
    mov bx,disk_interrupt
    cmp byte [floppy_count],0
    jne .disk
    cmp byte [virtual_id],0
    je .keyboard
.disk:
    mov eax,[es:0x13*4]
    mov [old13],eax
    mov [es:0x13*4],bx
    mov [es:0x13*4+2],cs
.keyboard:
    cmp byte [resident_keyboard],0
    je .memory
    mov eax,[es:0x16*4]
    mov [old16],eax
    mov word [es:0x16*4],keyboard_interrupt
    mov [es:0x16*4+2],cs
.memory:
    mov eax,[es:0x15*4]
    mov [old15],eax
    mov word [es:0x15*4],memory_interrupt
    mov [es:0x15*4+2],cs
    jmp enter_pm

; Both units are real BIOS floppies. Translate the unit number only.
floppy_swap_interrupt:
    cmp dl,1
    ja .chain
    cmp ah,8
    je .geometry
    push dx
    xor dl,1
    stc
    pushf
    call far [cs:old13]
    pop dx                       ; caller's logical drive, firmware's status
    jmp return_carry
.geometry:
    xor dl,1                     ; AH=08h returns the drive count in DL
.chain:
    jmp far [cs:old13]

disk_interrupt:
    cmp byte [cs:floppy_count],0
    je .check_disk
    cmp byte [cs:service_kind],0 ; an EDD read for the backing CD calls the firmware
    jne .chain
    test dl,dl
    jz .dispatch                 ; A: is the selected USB floppy or CD image
    cmp dl,1
    je .floppy
    cmp dl,0x7f                  ; El Torito status/termination wildcard
    jne .check_disk
    cmp byte [cs:virtual_id],0   ; a standalone USB floppy has no backing CD
    je .chain
    cmp ah,0x4b
    je .dispatch
    jmp short .chain
.floppy:
    ; The original A: is available as B:. Other drive IDs stay in place.
    cmp ah,8
    je .floppy_geometry
    dec dl
    pushf
    call far [cs:old13]
    inc dl
    jmp return_carry
.floppy_geometry:
    dec dl
    pushf
    call far [cs:old13]
    mov dl,[cs:floppy_count]
    jmp return_carry
.check_disk:
    cmp dl,[cs:virtual_id]
    je .ours
    cmp byte [cs:shift_bios_disks],0
    je .chain
    cmp dl,0x80
    jbe .chain
    cmp dl,0xe0
    jae .chain
    cmp ah,0x15                  ; DX returns the sector count, not a drive ID
    je .pass_decremented
    cmp ah,8
    je .geometry
    dec dl
    pushf
    call far [cs:old13]
    inc dl                      ; INC preserves CF
    jmp return_carry
.pass_decremented:
    dec dl
    jmp short .chain
.geometry:
    dec dl
    pushf
    call far [cs:old13]
    mov dl,[cs:disk_count]
    jmp return_carry
.chain:
    jmp far [cs:old13]
.ours:
    cmp byte [cs:local_cd],0
    je .dispatch
    cmp ax,0x4b01
    jne .chain
.dispatch:
    mov byte [cs:service_kind],1
service_dispatch:
    call save_regs
    mov [cs:user_ss],ss
    o32 sgdt [cs:guest_gdt]
    mov [cs:user_sp],esp
    mov [cs:user_bp],ebp
    push cs
    pop ds
    mov byte [mode],2
    jmp enter_pm
service_return:
    mov ss,[user_ss]
    o32 lgdt [guest_gdt]
    mov esp,[user_sp]
    cmp byte [service_kind],2
    je keyboard_return
    mov byte [service_kind],0
    mov bp,sp
    and word [ss:bp+4],0xfffe
    test byte [regs+28],1
    jz .restore
    or word [ss:bp+4],1
.restore:
    mov ebp,[user_bp]
    call load_regs
    iret

; BIOS character reads/checks 00/01 and 10/11. Preserve a key across
; checks until consumed. Other input devices still use the original BIOS.
keyboard_interrupt:
    cmp byte [cs:service_kind],0
    jne .chain
    cmp ax,0x0300
    je .poll
    cmp ax,0x0305
    je .poll
    cmp ah,2
    jbe .poll
    cmp ah,0x10
    jb .chain
    cmp ah,0x12
    ja .chain
.poll:
    mov byte [cs:service_kind],2
    jmp service_dispatch
.chain:
    jmp far [cs:old16]
keyboard_return:
    mov byte [service_kind],0
    mov ebp,[user_bp]
    call load_regs
    cmp ah,3
    je .return                   ; native USB repeat is already programmed
    cmp ah,2
    je .flags
    cmp ah,0x12
    je .extended_flags
    cmp word [cs:bios_keycode],0
    je .empty
    push bp
    mov bp,sp
    test ah,1
    jz .get
    and word [ss:bp+6],~0x40       ; ZF clear for a successful peek
.get:
    cmp ah,0x10
    mov ax,[cs:bios_keycode]
    jae .done
    cmp al,0xe0
    jne .done
    xor al,al
.done:
    pop bp
.return:
    iret
.empty:
    test ah,1
    jnz keyboard_interrupt.chain  ; let firmware satisfy a nonblocking check
    ; A blocking BIOS read would never poll USB again. Check firmware first
    ; and reopen an interrupt window for PS/2 events and the timer.
    pushad
    or ah,1
    sti
    pushf
    call far [cs:old16]
    cli
    popad
    jz keyboard_interrupt
    jmp keyboard_interrupt.chain
.flags:
    pushf
    call far [cs:old16]
    or al,[cs:usb_shift_flags]
    iret
.extended_flags:
    pushf
    call far [cs:old16]
    or ax,[cs:usb_shift_flags]
    iret

; Hide the top of conventional memory from E820 clients as well as INT 12h.
memory_interrupt:
    cmp eax,0xe820
    jne .chain
    cmp edx,0x534d4150
    jne .chain
    cmp ebx,0x535a524d
    jne .bios
    cmp byte [cs:tail_pending],0
    je .bios
    cmp ecx,20
    jb .error
    mov byte [cs:tail_pending],0
    mov eax,[cs:tail_base]
    mov [es:di],eax
    mov dword [es:di+4],0
    mov eax,[cs:tail_length]
    mov [es:di+8],eax
    mov eax,[cs:tail_length+4]
    mov [es:di+12],eax
    mov dword [es:di+16],1
    cmp ecx,24
    jb .short
    cmp byte [cs:tail_size],24
    jb .short
    mov eax,[cs:tail_attr]
    mov [es:di+20],eax
    mov ecx,24
    jmp short .tail_end
.short:
    mov ecx,20
.tail_end:
    mov eax,0x534d4150
    mov ebx,[cs:tail_next]
    jmp .done
.bios:
    pushf
    call far [cs:old15]
    jc .error
    cmp eax,0x534d4150
    jne .done
    cmp ecx,20
    jb .done
    cmp dword [es:di+16],1
    jne .done
    cmp dword [es:di+4],0
    jne .done
    pushad
    mov eax,[es:di]
    cmp eax,0xa0000
    jae .high
    mov ebp,[cs:resident_base]
    mov esi,0xa0000
    jmp short .overlap
.high:
    cmp dword [cs:ram_bytes],0
    je .pop
    mov ebp,[cs:ram_start]
    mov esi,ebp
    add esi,[cs:ram_bytes]
.overlap:
    ; Subtract [EBP,ESI) from this usable range. Keep memory beyond the
    ; initrd available even when the PXE loader puts it well below top of RAM.
    cmp eax,esi
    jae .pop
    mov edx,[es:di+12]
    mov ecx,[es:di+8]
    add ecx,eax
    adc edx,0
    test edx,edx
    jnz .intersection
    cmp ecx,ebp
    jbe .pop
.intersection:
    sub ecx,esi
    sbb edx,0
    jc .no_tail
    mov ebx,ecx
    or ebx,edx
    jz .no_tail
    cmp eax,ebp
    jb .split
    mov [es:di],esi
    mov [es:di+8],ecx
    mov [es:di+12],edx
    jmp short .pop
.split:
    mov [cs:tail_length],ecx
    mov [cs:tail_length+4],edx
    mov [cs:tail_base],esi
    popad
    mov [cs:tail_next],ebx
    mov [cs:tail_size],cl
    cmp ecx,24
    jb .save_tail
    push eax
    mov eax,[es:di+20]
    mov [cs:tail_attr],eax
    pop eax
.save_tail:
    mov ebx,0x535a524d
    mov byte [cs:tail_pending],1
    pushad
    mov eax,[es:di]
    mov ebp,[cs:ram_start]
    cmp eax,0xa0000
    jae .prefix
    mov ebp,[cs:resident_base]
    jmp short .prefix
.no_tail:
    cmp eax,ebp
    jb .prefix
    mov dword [es:di+16],2
    jmp short .pop
.prefix:
    sub ebp,eax
    mov [es:di+8],ebp
    mov dword [es:di+12],0
.pop:
    popad
.done:
    clc
    jmp return_carry
.error:
    stc
    jmp return_carry
.chain:
    jmp far [cs:old15]

return_carry:
    push bp
    mov bp,sp
    jc .set
    and word [ss:bp+6],0xfffe
    jmp short .done
.set:
    or word [ss:bp+6],1
.done:
    pop bp
    iret

launch:
    o32 lgdt [original_gdt]
    cmp byte [resident_keyboard],0
    jne .memory_ready
    cmp byte [virtual_id],0
    jne .memory_ready
    cmp byte [floppy_count],0
    jne .memory_ready
    cmp byte [swap_floppies],0
    jne .memory_ready
    xor ax,ax
    mov es,ax
    mov ax,[old_conventional]
    mov [es:0x413],ax
.memory_ready:
    mov eax,[jump_address]
    mov bx,ax
    and bx,15
    shr eax,4
    cmp dword [jump_address],0x7c00
    jne .target_ready
    xor ax,ax
    mov bx,0x7c00
.target_ready:
    mov dl,[boot_drive]
    mov si,[jump_si]
    xor edi,edi
    xor cx,cx
    mov ss,cx
    mov esp,0x7b00
    push ax
    push bx
    mov ds,cx
    mov es,cx
    xor dh,dh
    cld
    sti
    retf

align 4
regs: times 30 db 0
resident_base: dd 0
pm_stack: dd 0
jump_address: dd 0
old13: dd 0
old15: dd 0
old16: dd 0
bios_keycode: dw 0
global usb_shift_flags
usb_shift_flags: dw 0
service_kind: db 0              ; 1 disk, 2 keyboard, 0 outside native service
global resident_keyboard
resident_keyboard: db 0
user_bp: dd 0
user_sp: dd 0
guest_gdt: times 6 db 0
original_gdt: times 6 db 0
old_conventional: dw 0
tail_pending: db 0
tail_size: db 0
tail_next: dd 0
tail_attr: dd 0
tail_base: dd 0
tail_length: dq 0
user_ss: dw 0
jump_si: dw 0
boot_drive: db 0
global virtual_id
virtual_id: db 0
global local_cd
local_cd: db 0
global floppy_count
floppy_count: db 0
global swap_floppies
swap_floppies: db 0
global disk_count
disk_count: db 0
global shift_bios_disks
shift_bios_disks: db 0
bios_op: db 0
mode: db 0
global boot_cmdline
boot_cmdline: times 256 db 0     ; Linux boot protocol 2.03, including the NUL
; Used only after relocation. Reserve it in RAM within reach of 16-bit SP.
section .rmstack nobits alloc write align=16
resb 2048
global rm_stack_top
rm_stack_top:
section .bss
alignb 16
resb 8192
global stack_top
stack_top:
