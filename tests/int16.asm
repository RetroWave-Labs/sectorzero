; Boot from a firmware disk with only the native USB keyboard resident.
bits 16
org 0x7c00
    xor ax,ax
    mov ds,ax
    cld
%ifdef BUFFERED
    ; Wait for the host to type on USB without calling any BIOS service.
    mov si,paused
    call print
    mov dx,0x3fd
.serial:
    in al,dx
    test al,1
    jz .serial
    mov dx,0x3f8
    in al,dx
    mov si,expected
.drain:
    mov ah,0x11
    int 0x16
    jz fail                    ; all four taps must already be available
    mov ah,0x10
    int 0x16
    cmp al,[si]
    jne fail
    inc si
    cmp byte [si],0
    jne .drain
    mov ah,0x11
    int 0x16
    jnz fail
    mov si,success
    jmp done
%endif
    mov ah,0x11
    int 0x16
    jnz fail
    mov si,ctrl
    call print
.ctrl:
    mov ah,0x02
    int 0x16
    test al,4
    jz .ctrl
    mov ah,0x12
    int 0x16
    and ax,0x0504             ; right Ctrl down, left Ctrl up
    cmp ax,0x0404
    jne fail
    mov si,release
    call print
.release:
    mov ah,0x02
    int 0x16
    test al,4
    jnz .release
    mov si,arrow
    call print
.wait:
    mov ah,0x11                ; enhanced peek returns AL = E0 for Down
    int 0x16
    jz .wait
    cmp ax,0x50e0
    jne fail
    mov ah,0x01                ; legacy peek sees the same unconsumed key
    int 0x16
    jz fail
    cmp ax,0x5000
    jne fail
    mov ah,0x10
    int 0x16
    cmp ax,0x50e0
    jne fail
    mov ah,0x01
    int 0x16
    jnz fail
    mov si,read
    call print
    xor ah,ah                  ; blocking read must continue polling USB
    int 0x16
    cmp ax,0x256b
    jne fail
    mov ah,0x05                ; insert a key into the original BIOS queue
    mov cx,0x2d78
    int 0x16
    test al,al
    jnz fail
    mov ah,0x11
    int 0x16
    jz fail
    cmp ax,0x2d78
    jne fail
    mov ah,0x10
    int 0x16
    cmp ax,0x2d78
    jne fail
    mov ax,0x0305              ; one-second delay, two repeats per second
    mov bx,0x031f
    int 0x16
    mov si,typematic
    call print
    mov cx,3
.typematic:
    mov ah,0x10
    int 0x16
    cmp ax,0x2f76             ; V held throughout
    jne fail
    mov si,repeat_key
    call print
    loop .typematic
    mov ax,0x0300              ; restore the default rate and delay
    int 0x16
    mov si,success
    jmp short done
fail:
    mov si,failure
done:
    call print
    cli
    hlt
print:
    lodsb
    test al,al
    jz .end
    mov bl,al
    mov dx,0x3fd
.wait:
    in al,dx
    test al,32
    jz .wait
    mov al,bl
    mov dx,0x3f8
    out dx,al
    jmp print
.end:
    ret
%ifdef BUFFERED
paused: db "INT16 PAUSED",13,10,0
expected: db "vvkv",0
%endif
typematic: db "INT16 HOLD V",13,10,0
repeat_key: db "INT16 V",13,10,0
arrow: db "INT16 ARROW",13,10,0
ctrl: db "INT16 CTRL",13,10,0
release: db "INT16 RELEASE",13,10,0
read: db "INT16 READ",13,10,0
success: db "INT16 OK",13,10,0
failure: db "INT16 FAILED",13,10,0
times 510-($-$$) db 0
dw 0xaa55
