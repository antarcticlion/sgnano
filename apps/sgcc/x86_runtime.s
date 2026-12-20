.code16
.intel_syntax noprefix
.arch i8086
.text

# ---- 内部: DL の 1 文字を出す。AX 以外は保つ前提（DOS AH=02h）----
.Lputc:
    mov ah, 0x02
    int 0x21
    ret

# ---- 内部: BX の NUL 終端文字列 ----
.Lputs_ptr:
    push bx
.Lputs_loop:
    mov dl, [bx]
    or dl, dl
    jz .Lputs_done
    call .Lputc
    inc bx
    jmp .Lputs_loop
.Lputs_done:
    pop bx
    ret

# ---- 内部: 32 ビット符号なしを base=BL、大文字=CH で出す。DX:AX ----
.Lput_u32:
    push bp
    mov bp, sp
    push si
    push di
    push cx
    sub sp, 4
    mov [bp-10], ax
    mov [bp-8], dx
    xor di, di
.Lu32_loop:
    xor dx, dx
    mov ax, [bp-8]
    div bx
    mov si, ax
    mov ax, [bp-10]
    div bx
    mov [bp-10], ax
    mov [bp-8], si
    cmp dl, 10
    jb .Lu32_digit
    add dl, 55
    cmp ch, 0
    jne .Lu32_push
    add dl, 32
    jmp .Lu32_push
.Lu32_digit:
    add dl, 48
.Lu32_push:
    push dx
    inc di
    mov ax, [bp-10]
    or ax, [bp-8]
    jnz .Lu32_loop
.Lu32_out:
    pop dx
    call .Lputc
    dec di
    jnz .Lu32_out
    add sp, 4
    pop cx
    pop di
    pop si
    pop bp
    ret

# ---- 内部: 32 ビット符号付きを 10 進で出す。DX:AX ----
.Lput_s32:
    push bp
    mov bp, sp
    push ax
    push dx
    test dx, dx
    jns .Ls32_pos
    mov dl, 45
    call .Lputc
    pop dx
    pop ax
    not ax
    not dx
    add ax, 1
    adc dx, 0
    jmp .Ls32_go
.Ls32_pos:
    pop dx
    pop ax
.Ls32_go:
    mov bx, 10
    xor ch, ch
    call .Lput_u32
    pop bp
    ret

# ---- 公開: putchar(int c) ----
putchar:
    push bp
    mov bp, sp
    mov dx, [bp+4]
    call .Lputc
    mov ax, [bp+4]
    pop bp
    ret

# ---- 公開: puts(const char *s) ----
puts:
    push bp
    mov bp, sp
    push bx
    mov bx, [bp+4]
    call .Lputs_ptr
    mov dl, 13
    call .Lputc
    mov dl, 10
    call .Lputc
    xor ax, ax
    pop bx
    pop bp
    ret

# ---- 公開: putint(int v) ----
putint:
    push bp
    mov bp, sp
    mov ax, [bp+4]
    cwd
    call .Lput_s32
    pop bp
    ret

# ---- 公開: exit(int code) ----
exit:
    push bp
    mov bp, sp
    mov ax, [bp+4]
    mov ah, 0x4C
    int 0x21
    pop bp
    ret

# ---- 公開: abort(void) ----
abort:
    mov ax, 0x4C03
    int 0x21
    ret

# ---- 公開: strlen ----
strlen:
    push bp
    mov bp, sp
    push si
    mov si, [bp+4]
    xor ax, ax
.Lstrlen_l:
    cmp byte ptr [si], 0
    je .Lstrlen_d
    inc si
    inc ax
    jmp .Lstrlen_l
.Lstrlen_d:
    pop si
    pop bp
    ret

# ---- 公開: strcmp ----
strcmp:
    push bp
    mov bp, sp
    push si
    push di
    mov si, [bp+4]
    mov di, [bp+6]
.Lstrcmp_l:
    mov al, [si]
    mov bl, [di]
    cmp al, bl
    jne .Lstrcmp_diff
    or al, al
    je .Lstrcmp_eq
    inc si
    inc di
    jmp .Lstrcmp_l
.Lstrcmp_diff:
    xor ah, ah
    xor bh, bh
    sub ax, bx
    jmp .Lstrcmp_d
.Lstrcmp_eq:
    xor ax, ax
.Lstrcmp_d:
    pop di
    pop si
    pop bp
    ret

# ---- 公開: strcpy ----
strcpy:
    push bp
    mov bp, sp
    push si
    push di
    mov di, [bp+4]
    mov si, [bp+6]
    mov ax, di
.Lstrcpy_l:
    mov dl, [si]
    mov [di], dl
    inc si
    inc di
    or dl, dl
    jnz .Lstrcpy_l
    pop di
    pop si
    pop bp
    ret

# ---- 公開: strncpy ----
strncpy:
    push bp
    mov bp, sp
    push si
    push di
    push cx
    push bx
    mov di, [bp+4]
    mov si, [bp+6]
    mov cx, [bp+8]
    mov bx, di
.Lstrncpy_c:
    jcxz .Lstrncpy_d
    mov al, [si]
    mov [di], al
    inc si
    inc di
    dec cx
    or al, al
    jnz .Lstrncpy_c
.Lstrncpy_p:
    jcxz .Lstrncpy_d
    mov byte ptr [di], 0
    inc di
    dec cx
    jmp .Lstrncpy_p
.Lstrncpy_d:
    mov ax, bx
    pop bx
    pop cx
    pop di
    pop si
    pop bp
    ret

# ---- 公開: memcpy ----
memcpy:
    push bp
    mov bp, sp
    push si
    push di
    push cx
    push es
    push ds
    pop es
    mov bx, [bp+4]
    mov si, [bp+6]
    mov cx, [bp+8]
    mov di, bx
    cld
    rep movsb
    pop es
    mov ax, bx
    pop cx
    pop di
    pop si
    pop bp
    ret

# ---- 公開: memset ----
memset:
    push bp
    mov bp, sp
    push di
    push cx
    push es
    push ds
    pop es
    mov bx, [bp+4]
    mov al, [bp+6]
    mov cx, [bp+8]
    mov di, bx
    cld
    rep stosb
    pop es
    mov ax, bx
    pop cx
    pop di
    pop bp
    ret

# ---- 公開: memcmp ----
memcmp:
    push bp
    mov bp, sp
    push si
    push di
    push cx
    mov si, [bp+4]
    mov di, [bp+6]
    mov cx, [bp+8]
.Lmemcmp_l:
    jcxz .Lmemcmp_eq
    mov al, [si]
    mov bl, [di]
    cmp al, bl
    jne .Lmemcmp_diff
    inc si
    inc di
    dec cx
    jmp .Lmemcmp_l
.Lmemcmp_diff:
    xor ah, ah
    xor bh, bh
    sub ax, bx
    jmp .Lmemcmp_d
.Lmemcmp_eq:
    xor ax, ax
.Lmemcmp_d:
    pop cx
    pop di
    pop si
    pop bp
    ret

# ---- 公開: printf(const char *fmt, ...) ----
printf:
    push bp
    mov bp, sp
    push si
    push di
    push bx
    push cx
    push dx
    mov si, [bp+4]
    lea di, [bp+6]
.Lpf_loop:
    mov al, [si]
    inc si
    or al, al
    jz .Lpf_done
    cmp al, 37
    jne .Lpf_lit
    # flags / width / precision を読み飛ばす
.Lpf_flags:
    mov al, [si]
    cmp al, 45
    je .Lpf_skip1
    cmp al, 43
    je .Lpf_skip1
    cmp al, 32
    je .Lpf_skip1
    cmp al, 35
    je .Lpf_skip1
    cmp al, 48
    je .Lpf_skip1
    cmp al, 48
    jb .Lpf_conv
    cmp al, 57
    ja .Lpf_conv
    jmp .Lpf_skip1
.Lpf_skip1:
    inc si
    jmp .Lpf_flags
.Lpf_conv:
    xor bl, bl              # bl = 1 なら long
    mov al, [si]
    inc si
    cmp al, 108             # 'l'
    jne .Lpf_have
    mov bl, 1
    mov al, [si]
    inc si
    cmp al, 108             # 'll' も 32 ビットとして扱う
    jne .Lpf_have
    mov al, [si]
    inc si
.Lpf_have:
    cmp al, 37
    je .Lpf_pct
    cmp al, 99
    je .Lpf_c
    cmp al, 115
    je .Lpf_s
    cmp al, 100
    je .Lpf_d
    cmp al, 105
    je .Lpf_d
    cmp al, 117
    je .Lpf_u
    cmp al, 120
    je .Lpf_x
    cmp al, 88
    je .Lpf_xu
    cmp al, 111
    je .Lpf_o
    # 知らない変換はそのまま出す
    mov dl, al
    call .Lputc
    jmp .Lpf_loop
.Lpf_pct:
    mov dl, 37
    call .Lputc
    jmp .Lpf_loop
.Lpf_lit:
    mov dl, al
    call .Lputc
    jmp .Lpf_loop
.Lpf_c:
    mov ax, [di]
    add di, 2
    mov dl, al
    call .Lputc
    jmp .Lpf_loop
.Lpf_s:
    mov bx, [di]
    add di, 2
    call .Lputs_ptr
    jmp .Lpf_loop
.Lpf_d:
    test bl, bl
    jnz .Lpf_ld
    mov ax, [di]
    add di, 2
    cwd
    call .Lput_s32
    jmp .Lpf_loop
.Lpf_ld:
    mov ax, [di]
    mov dx, [di+2]
    add di, 4
    call .Lput_s32
    jmp .Lpf_loop
.Lpf_u:
    test bl, bl
    jnz .Lpf_lu
    mov ax, [di]
    add di, 2
    xor dx, dx
    mov bx, 10
    xor ch, ch
    call .Lput_u32
    jmp .Lpf_loop
.Lpf_lu:
    mov ax, [di]
    mov dx, [di+2]
    add di, 4
    mov bx, 10
    xor ch, ch
    call .Lput_u32
    jmp .Lpf_loop
.Lpf_x:
    test bl, bl
    jnz .Lpf_lx
    mov ax, [di]
    add di, 2
    xor dx, dx
    mov bx, 16
    xor ch, ch
    call .Lput_u32
    jmp .Lpf_loop
.Lpf_lx:
    mov ax, [di]
    mov dx, [di+2]
    add di, 4
    mov bx, 16
    xor ch, ch
    call .Lput_u32
    jmp .Lpf_loop
.Lpf_xu:
    test bl, bl
    jnz .Lpf_lxu
    mov ax, [di]
    add di, 2
    xor dx, dx
    mov bx, 16
    mov ch, 1
    call .Lput_u32
    jmp .Lpf_loop
.Lpf_lxu:
    mov ax, [di]
    mov dx, [di+2]
    add di, 4
    mov bx, 16
    mov ch, 1
    call .Lput_u32
    jmp .Lpf_loop
.Lpf_o:
    test bl, bl
    jnz .Lpf_lo
    mov ax, [di]
    add di, 2
    xor dx, dx
    mov bx, 8
    xor ch, ch
    call .Lput_u32
    jmp .Lpf_loop
.Lpf_lo:
    mov ax, [di]
    mov dx, [di+2]
    add di, 4
    mov bx, 8
    xor ch, ch
    call .Lput_u32
    jmp .Lpf_loop
.Lpf_done:
    xor ax, ax
    pop dx
    pop cx
    pop bx
    pop di
    pop si
    pop bp
    ret

# ---- 未対応の外部関数の受け皿 ----
rt_zero:
    xor ax, ax
    ret
rt_err:
    mov ax, 0xFFFF
    ret
rt_noop:
    ret

# ---- 公開: 32 ビット符号なし除算（商 DX:AX、余り CX:BX）。引数: 被除数低 [bp+4]、高 [bp+6]、除数低 [bp+8]、高 [bp+10] ----
udiv32:
    push bp
    mov bp, sp
    sub sp, 12
    mov word ptr [bp-12], 0
    mov word ptr [bp-10], 0
    mov word ptr [bp-8], 0
    mov word ptr [bp-6], 0
    mov word ptr [bp-2], 32
    mov ax, [bp+4]
    mov dx, [bp+6]
.Lud32_loop:
    shl ax, 1
    rcl dx, 1
    mov word ptr [bp-4], 0
    rcl word ptr [bp-8], 1
    rcl word ptr [bp-6], 1
    adc word ptr [bp-4], 0
    shl word ptr [bp-12], 1
    rcl word ptr [bp-10], 1
    cmp word ptr [bp-4], 0
    jne .Lud32_take
    mov si, [bp-6]
    cmp si, [bp+10]
    jb .Lud32_skip
    ja .Lud32_take
    mov si, [bp-8]
    cmp si, [bp+8]
    jb .Lud32_skip
.Lud32_take:
    mov si, [bp-8]
    sub si, [bp+8]
    mov di, [bp-6]
    sbb di, [bp+10]
    mov [bp-8], si
    mov [bp-6], di
    or word ptr [bp-12], 1
.Lud32_skip:
    dec word ptr [bp-2]
    jnz .Lud32_loop
    mov ax, [bp-12]
    mov dx, [bp-10]
    mov bx, [bp-8]
    mov cx, [bp-6]
    add sp, 12
    pop bp
    ret

# ---- 公開: 32 ビット符号付き除算（商 DX:AX、余り CX:BX）----
sdiv32:
    push bp
    mov bp, sp
    sub sp, 4
    mov ax, [bp+6]
    and ax, 0x8000
    mov [bp-4], ax
    mov ax, [bp+10]
    and ax, 0x8000
    mov [bp-2], ax
    cmp word ptr [bp-4], 0
    je .Ls32_n
    not word ptr [bp+4]
    not word ptr [bp+6]
    add word ptr [bp+4], 1
    adc word ptr [bp+6], 0
.Ls32_n:
    cmp word ptr [bp-2], 0
    je .Ls32_d
    not word ptr [bp+8]
    not word ptr [bp+10]
    add word ptr [bp+8], 1
    adc word ptr [bp+10], 0
.Ls32_d:
    push word ptr [bp+10]
    push word ptr [bp+8]
    push word ptr [bp+6]
    push word ptr [bp+4]
    call udiv32
    add sp, 8
    mov si, [bp-4]
    xor si, [bp-2]
    jz .Ls32_q
    not ax
    not dx
    add ax, 1
    adc dx, 0
.Ls32_q:
    cmp word ptr [bp-4], 0
    je .Ls32_r
    not bx
    not cx
    add bx, 1
    adc cx, 0
.Ls32_r:
    add sp, 4
    pop bp
    ret

# ---- 公開: 32 ビットシフト。引数: 回数 [bp+4]、値の低 [bp+6]、高 [bp+8] ----
shl32:
    push bp
    mov bp, sp
    mov cx, [bp+4]
    mov ax, [bp+6]
    mov dx, [bp+8]
    cmp cx, 32
    jae .Lshl_zero
.Lshl_loop:
    jcxz .Lshl_done
    shl ax, 1
    rcl dx, 1
    dec cx
    jmp .Lshl_loop
.Lshl_zero:
    xor ax, ax
    xor dx, dx
.Lshl_done:
    pop bp
    ret

lsr32:
    push bp
    mov bp, sp
    mov cx, [bp+4]
    mov ax, [bp+6]
    mov dx, [bp+8]
    cmp cx, 32
    jae .Llsr_zero
.Llsr_loop:
    jcxz .Llsr_done
    shr dx, 1
    rcr ax, 1
    dec cx
    jmp .Llsr_loop
.Llsr_zero:
    xor ax, ax
    xor dx, dx
.Llsr_done:
    pop bp
    ret

asr32:
    push bp
    mov bp, sp
    mov cx, [bp+4]
    mov ax, [bp+6]
    mov dx, [bp+8]
    cmp cx, 32
    jae .Lasr_sat
.Lasr_loop:
    jcxz .Lasr_done
    sar dx, 1
    rcr ax, 1
    dec cx
    jmp .Lasr_loop
.Lasr_sat:
    mov ax, [bp+8]
    mov cx, 15
    sar ax, cl
    mov dx, ax
.Lasr_done:
    pop bp
    ret

# ---- グラフィックブリッジ（sgnano 専用、2026-12-16）----
# AH = 0x60 + 操作番号、BX = [bp+4] の引数並び（INT 21h の未使用機能番号）
gfx_open:
    push bp
    mov bp, sp
    lea bx, [bp+4]
    mov ax, 0x6100
    int 0x21
    pop bp
    ret

gfx_clear:
    push bp
    mov bp, sp
    lea bx, [bp+4]
    mov ax, 0x6200
    int 0x21
    pop bp
    ret

gfx_pixel:
    push bp
    mov bp, sp
    lea bx, [bp+4]
    mov ax, 0x6300
    int 0x21
    pop bp
    ret

gfx_line:
    push bp
    mov bp, sp
    lea bx, [bp+4]
    mov ax, 0x6400
    int 0x21
    pop bp
    ret

gfx_fill_rect:
    push bp
    mov bp, sp
    lea bx, [bp+4]
    mov ax, 0x6500
    int 0x21
    pop bp
    ret

gfx_palette:
    push bp
    mov bp, sp
    lea bx, [bp+4]
    mov ax, 0x6600
    int 0x21
    pop bp
    ret

gfx_present:
    push bp
    mov bp, sp
    lea bx, [bp+4]
    mov ax, 0x6700
    int 0x21
    pop bp
    ret

gfx_ms:
    push bp
    mov bp, sp
    lea bx, [bp+4]
    mov ax, 0x6800
    int 0x21
    mov di, ax
    mov ax, 0x6900
    int 0x21
    mov dx, ax
    mov ax, di
    pop bp
    ret

gfx_key:
    push bp
    mov bp, sp
    lea bx, [bp+4]
    mov ax, 0x6A00
    int 0x21
    pop bp
    ret

gfx_checksum:
    push bp
    mov bp, sp
    lea bx, [bp+4]
    mov ax, 0x6B00
    int 0x21
    mov di, ax
    mov ax, 0x6C00
    int 0x21
    mov dx, ax
    mov ax, di
    pop bp
    ret

setjmp:
    push bp
    mov bp, sp
    push bx
    push si
    push di
    mov bx, [bp+4]
    mov ax, bp
    add ax, 2
    mov [bx], ax
    mov ax, [bp]
    mov [bx+2], ax
    mov ax, [bp+2]
    mov [bx+4], ax
    mov ax, [bp-2]
    mov [bx+6], ax
    mov ax, [bp-4]
    mov [bx+8], ax
    mov ax, [bp-6]
    mov [bx+10], ax
    pop di
    pop si
    pop bx
    pop bp
    xor ax, ax
    ret

longjmp:
    push bp
    mov bp, sp
    mov bx, [bp+4]
    mov dx, [bp+6]
    test dx, dx
    jnz .Llj_nz
    mov dx, 1
.Llj_nz:
    mov di, [bx]
    mov ax, [bx+4]
    mov [di], ax
    mov bp, [bx+2]
    mov cx, [bx+6]
    mov si, [bx+8]
    mov ax, [bx+10]
    mov sp, di
    mov di, ax
    mov bx, cx
    mov ax, dx
    ret

# ---- ファイルの下回り（DOS の INT 21h。sgcc_libc_rt.inc が使う。2026-12-19）----
# どれも誤りなら AX=-1。番地の並びを変えないよう、この節より前に足さないこと。
__sgcc_f_open:
    push bp
    mov bp, sp
    mov dx, [bp+4]
    xor cx, cx
    mov ax, 0x3D00
    cmp word ptr [bp+6], 0
    je .Lf_call
    mov ax, 0x3C00
.Lf_call:
    int 0x21
    jnc .Lf_ret
.Lf_err:
    mov ax, 0xFFFF
.Lf_ret:
    pop bp
    ret

__sgcc_f_read:
    mov ah, 0x3F
    jmp .Lf_rw
__sgcc_f_write:
    mov ah, 0x40
.Lf_rw:
    push bp
    mov bp, sp
    push bx
    mov bx, [bp+4]
    mov dx, [bp+6]
    mov cx, [bp+8]
    int 0x21
    pop bx
    jnc .Lf_ret
    jmp .Lf_err

__sgcc_f_close:
    push bp
    mov bp, sp
    push bx
    mov bx, [bp+4]
    mov ah, 0x3E
    int 0x21
    pop bx
    jmp .Lf_zero

__sgcc_f_remove:
    push bp
    mov bp, sp
    mov dx, [bp+4]
    mov ah, 0x41
    int 0x21
.Lf_zero:
    jc .Lf_err
    xor ax, ax
    pop bp
    ret

__sgcc_f_rename:
    push bp
    mov bp, sp
    push di
    mov dx, [bp+4]
    mov di, [bp+6]
    mov ah, 0x56
    int 0x21
    pop di
    jmp .Lf_zero
