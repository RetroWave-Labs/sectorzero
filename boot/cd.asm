bits 16
org 0
; Use the default El Torito load address, then normalize CS before relocation.
jmp 0x7c1:0
times 16-($-$$) db 0
incbin "build/sectorzero.bin"
align 512,db 0
