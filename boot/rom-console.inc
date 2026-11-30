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
