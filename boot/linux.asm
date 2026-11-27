bits 16
org 0
; Linux 2.03 low-load zImage. The boot protocol loads the body at 0x10000.
times 0x1f1 db 0
db 4
dw 1
dd (body_end-body+15)/16
dw 0,0,0,0xaa55
jmp short setup
db "HdrS"
dw 0x0203
dd 0
dw 0,0
db 0,0
dw 0x8000
dd 0x10000,0,0,0
dw 0,0
dd 0,0x37ffffff
setup:
    mov ax,0x1000
    mov es,ax
%ifdef USB11_ONLY
    mov byte [es:2],1
%endif
    mov eax,[0x218]
    mov [es:4],eax
    mov eax,[0x21c]
    mov [es:8],eax
    ; Save the command line before the core relocates into loader memory.
    mov eax,[0x228]              ; Linux setup_header.cmd_line_ptr (linear)
    test eax,eax
    jz .boot
    mov ecx,0xa0000
    sub ecx,eax
    jbe .boot
    cmp ecx,255                  ; protocol 2.03 limit, excluding the NUL
    jbe .source
    mov ecx,255
.source:
    mov si,ax
    and si,15
    shr eax,4
    mov ds,ax
    mov di,[es:20]               ; offset of the core's command-line buffer
    cld
.copy:
    lodsb
    stosb
    test al,al
    jz .boot
    loop .copy
    mov byte [es:di],0
.boot:
    jmp 0x1000:0
times 2560-($-$$) db 0
%ifndef CORE_FILE
%define CORE_FILE "build/sectorzero.bin"
%endif
body: incbin CORE_FILE
body_end:
align 16,db 0
