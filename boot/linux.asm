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
    jmp 0x1000:0
times 2560-($-$$) db 0
%ifndef CORE_FILE
%define CORE_FILE "build/sectorzero.bin"
%endif
body: incbin CORE_FILE
body_end:
align 16,db 0
