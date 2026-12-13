; PEGCTEST.COM - pc98emu の PEGC 256色（パックト/プレーン）を試す DOS プログラム
;
; 2026-12-08。FreeDOS(98) 上で動かす。PEGC のバンク窓（0xA8000）を使うので、
; リニア FB（0xF00000、1MB 以上）には触らない。
;
;   PEGCTEST        手動: キーを押すたびに パックト -> プレーン -> 1画面 を表示
;   PEGCTEST 1      パックト 2画面を描いてループ（ホスト試験用）
;   PEGCTEST 2      プレーン 2画面を描いてループ
;   PEGCTEST 3      パックト 1画面を描いてループ
;
; 組み立て: nasm -f bin -o PEGCTEST.COM pegctest.asm
;
        org     0x100
        bits    16

start:
        ; コマンドラインの最初の文字を見る（PSP:0x80 長さ、0x81 空白、0x82 引数）
        mov     al, [0x80]
        test    al, al
        jz      manual
        mov     al, [0x82]
        cmp     al, '1'
        je      mode1
        cmp     al, '2'
        je      mode2
        cmp     al, '3'
        je      mode3
        cmp     al, '4'
        je      mode4
        cmp     al, '5'
        je      mode5

manual:
        mov     dx, msg_pack
        mov     ah, 0x09
        int     0x21
        call    wait_key
        call    pegc_packed_2screen
        call    wait_key
        call    pegc_planar_2screen
        call    wait_key
        call    pegc_packed_1screen
        call    wait_key
        call    pegc_text
        mov     ax, 0x4C00
        int     0x21

mode1:
        call    pegc_packed_2screen
        jmp     $

mode2:
        call    pegc_planar_2screen
        jmp     $

mode3:
        call    pegc_packed_1screen
        jmp     $

; ---- モード 4: 表示レジスタの読み返しと PEGC バンクの書き読み ----
; 結果はカレントドライブの PEGCREG.TXT に T<番号>=<値> の行で書く。
mode4:
        call    open_result
        jc      mode4_open_fail
        mov     dx, result_hdr
        mov     cx, result_hdr_len
        call    file_write

        ; 1: 0x9A0 00h は FFh
        xor     al, al
        call    test_9a0_full
        mov     cl, 0xFF
        mov     ch, 1
        call    expect

        ; 2-3: 0x68 02h/03h = 200ライン カラー/モノクロ
        mov     al, 0x02
        out     0x68, al
        mov     al, 0x01
        call    test_9a0_bit0
        mov     cl, 0
        mov     ch, 2
        call    expect
        mov     al, 0x03
        out     0x68, al
        mov     al, 0x01
        call    test_9a0_bit0
        mov     cl, 1
        mov     ch, 3
        call    expect

        ; 4-5: 0x68 08h/09h = 奇数ラスタ表示/非表示
        mov     al, 0x08
        out     0x68, al
        mov     al, 0x02
        call    test_9a0_bit0
        mov     cl, 0
        mov     ch, 4
        call    expect
        mov     al, 0x09
        out     0x68, al
        mov     al, 0x02
        call    test_9a0_bit0
        mov     cl, 1
        mov     ch, 5
        call    expect

        ; 6-7: 0x68 0Eh/0Fh = 表示 OFF/ON
        mov     al, 0x0E
        out     0x68, al
        mov     al, 0x03
        call    test_9a0_bit0
        mov     cl, 1
        mov     ch, 6
        call    expect
        mov     al, 0x0F
        out     0x68, al
        mov     al, 0x03
        call    test_9a0_bit0
        mov     cl, 0
        mov     ch, 7
        call    expect

        ; 8-9: 0x6A 00h/01h = 8色/16色
        mov     al, 0x00
        out     0x6A, al
        mov     al, 0x04
        call    test_9a0_bit0
        mov     cl, 0
        mov     ch, 8
        call    expect
        mov     al, 0x01
        out     0x6A, al
        mov     al, 0x04
        call    test_9a0_bit0
        mov     cl, 1
        mov     ch, 9
        call    expect

        ; 10-11: 0x6A 40h/41h = CRT/プラズマ
        mov     al, 0x40
        out     0x6A, al
        mov     al, 0x05
        call    test_9a0_bit0
        mov     cl, 0
        mov     ch, 10
        call    expect
        mov     al, 0x41
        out     0x6A, al
        mov     al, 0x05
        call    test_9a0_bit0
        mov     cl, 1
        mov     ch, 11
        call    expect

        ; 12-13: 0x6A 44h/45h = ノーマル/ハイレゾ
        mov     al, 0x44
        out     0x6A, al
        mov     al, 0x06
        call    test_9a0_bit0
        mov     cl, 0
        mov     ch, 12
        call    expect
        mov     al, 0x45
        out     0x6A, al
        mov     al, 0x06
        call    test_9a0_bit0
        mov     cl, 1
        mov     ch, 13
        call    expect

        ; 14-15: 0x6A 04h/05h = GRCG/EGC
        mov     al, 0x04
        out     0x6A, al
        mov     al, 0x07
        call    test_9a0_bit0
        mov     cl, 0
        mov     ch, 14
        call    expect
        mov     al, 0x05
        out     0x6A, al
        mov     al, 0x07
        call    test_9a0_bit0
        mov     cl, 1
        mov     ch, 15
        call    expect

        ; 16-17: 0x6A 06h/07h = F/F プロテクト
        mov     al, 0x06
        out     0x6A, al
        mov     al, 0x08
        call    test_9a0_bit0
        mov     cl, 0
        mov     ch, 16
        call    expect
        mov     al, 0x07
        out     0x6A, al
        mov     al, 0x08
        call    test_9a0_bit0
        mov     cl, 1
        mov     ch, 17
        call    expect

        ; 18-19: 0x6A 82h/83h = GDC 2.5/5.0MHz
        mov     al, 0x82
        out     0x6A, al
        mov     al, 0x09
        call    test_9a0_bit0
        mov     cl, 0
        mov     ch, 18
        call    expect
        mov     al, 0x83
        out     0x6A, al
        mov     al, 0x09
        call    test_9a0_bit0
        mov     cl, 1
        mov     ch, 19
        call    expect

        ; 20-21: 0x6A 20h/21h = 16/256色
        mov     al, 0x20
        out     0x6A, al
        mov     al, 0x0A
        call    test_9a0_bit0
        mov     cl, 0
        mov     ch, 20
        call    expect
        mov     al, 0x21
        out     0x6A, al
        mov     al, 0x0A
        call    test_9a0_bit0
        mov     cl, 1
        mov     ch, 21
        call    expect

        ; 22-23: 0x6A 68h/69h = 2/1画面
        mov     al, 0x68
        out     0x6A, al
        mov     al, 0x0D
        call    test_9a0_bit0
        mov     cl, 0
        mov     ch, 22
        call    expect
        mov     al, 0x69
        out     0x6A, al
        mov     al, 0x0D
        call    test_9a0_bit0
        mov     cl, 1
        mov     ch, 23
        call    expect

        ; 24-25: 0x6A 84h/85h = GDC CLOCK-2（0x9A0 の bit 1）
        mov     al, 0x84
        out     0x6A, al
        mov     al, 0x0A
        call    test_9a0_bit1
        mov     cl, 0
        mov     ch, 24
        call    expect
        mov     al, 0x85
        out     0x6A, al
        mov     al, 0x0A
        call    test_9a0_bit1
        mov     cl, 1
        mov     ch, 25
        call    expect

        ; 26-27: 0x9A2 DPMS
        mov     dx, 0x9A2
        mov     al, 0xC0
        out     dx, al
        in      al, dx
        mov     cl, 0xC0
        mov     ch, 26
        call    expect
        mov     dx, 0x9A2
        mov     al, 0x00
        out     dx, al
        in      al, dx
        mov     cl, 0x00
        mov     ch, 27
        call    expect

        ; 28-29: 0x9A8 走査線
        mov     dx, 0x9A8
        mov     al, 0x01
        out     dx, al
        in      al, dx
        mov     cl, 0x01
        mov     ch, 28
        call    expect
        mov     dx, 0x9A8
        mov     al, 0x00
        out     dx, al
        in      al, dx
        mov     cl, 0x00
        mov     ch, 29
        call    expect

        ; 30-33: 0xA4/0xA6 表示/描画ページ（2画面）
        mov     al, 0x68
        out     0x6A, al
        mov     al, 0x01
        out     0xA4, al
        in      al, 0xA4
        mov     cl, 0x01
        mov     ch, 30
        call    expect
        mov     al, 0x01
        out     0xA6, al
        in      al, 0xA6
        mov     cl, 0x01
        mov     ch, 31
        call    expect
        mov     al, 0x00
        out     0xA4, al
        in      al, 0xA4
        mov     cl, 0x00
        mov     ch, 32
        call    expect
        mov     al, 0x00
        out     0xA6, al
        in      al, 0xA6
        mov     cl, 0x00
        mov     ch, 33
        call    expect

        ; 34-35: 0x43B 16MB 空間制御
        mov     dx, 0x43B
        mov     al, 0x04
        out     dx, al
        in      al, dx
        mov     cl, 0x04
        mov     ch, 34
        call    expect
        mov     dx, 0x43B
        mov     al, 0x00
        out     dx, al
        in      al, dx
        mov     cl, 0x00
        mov     ch, 35
        call    expect

        ; 36-37: PC-H98 専用の 0x9A0 0Bh/0Eh は bit0 が 0
        mov     al, 0x0B
        call    test_9a0_bit0
        mov     cl, 0x00
        mov     ch, 36
        call    expect
        mov     al, 0x0E
        call    test_9a0_bit0
        mov     cl, 0x00
        mov     ch, 37
        call    expect

        ; 38: 0x68 の読み返し（KAC/NVMW/40桁/モノ/ATR）
        mov     al, 0x01
        out     0x68, al
        mov     al, 0x03
        out     0x68, al
        mov     al, 0x05
        out     0x68, al
        mov     al, 0x0D
        out     0x68, al
        mov     al, 0x0B
        out     0x68, al
        in      al, 0x68
        mov     cl, 0xCD
        mov     ch, 38
        call    expect
        ; 元に戻す（コードアクセス/書込禁止/80桁/カラー/表示 ON）
        mov     al, 0x0A
        out     0x68, al
        mov     al, 0x0C
        out     0x68, al
        mov     al, 0x04
        out     0x68, al
        mov     al, 0x02
        out     0x68, al
        mov     al, 0x0F
        out     0x68, al

        ; 39: 0x6A の読み出しは 0
        in      al, 0x6A
        mov     cl, 0x00
        mov     ch, 39
        call    expect

        ; 40-43: PEGC パックトのバンク窓に 0..255 を書いて読み返す
        mov     al, 0x21
        out     0x6A, al
        mov     al, 0x68
        out     0x6A, al
        mov     ax, 0xE000
        mov     es, ax
        mov     byte [es:0x0100], 0x00
        mov     byte [es:0x0102], 0x01
        mov     byte [es:0x0004], 0x00
        mov     ax, 0xA800
        mov     es, ax
        xor     di, di
        xor     al, al
        mov     cx, 256
.fill:
        mov     [es:di], al
        inc     di
        inc     al
        loop    .fill
        xor     bx, bx
        xor     di, di
        mov     cx, 256
.sum:
        mov     al, [es:di]
        xor     ah, ah
        add     bx, ax
        inc     di
        loop    .sum
        mov     [sum16], bx
        mov     al, [es:0]
        mov     cl, 0x00
        mov     ch, 40
        call    expect
        mov     al, [es:255]
        mov     cl, 0xFF
        mov     ch, 41
        call    expect
        mov     al, [sum16]
        mov     cl, 0x80
        mov     ch, 42
        call    expect
        mov     al, [sum16+1]
        mov     cl, 0x7F
        mov     ch, 43
        call    expect

        call    close_result
        call    pegc_text
        mov     dx, msg_done
        mov     ah, 0x09
        int     0x21
        mov     ax, 0x4C00
        int     0x21

mode4_open_fail:
        mov     dx, msg_open_fail
        mov     ah, 0x09
        int     0x21
        mov     ax, 0x4C01
        int     0x21

; ---- モード 5: 表示 OFF をキー待ちの間つづける（目視用）----
mode5:
        mov     dx, msg_blank
        mov     ah, 0x09
        int     0x21
        mov     al, 0x0E
        out     0x68, al
        call    wait_key
        mov     al, 0x0F
        out     0x68, al
        mov     dx, msg_blank_done
        mov     ah, 0x09
        int     0x21
        mov     ax, 0x4C00
        int     0x21

; ---- 結果ファイル ----
open_result:
        mov     dx, result_name
        xor     cx, cx
        mov     ah, 0x3C
        int     0x21
        jc      .err
        mov     [fhandle], ax
        clc
        ret
.err:
        stc
        ret

close_result:
        mov     bx, [fhandle]
        mov     ah, 0x3E
        int     0x21
        ret

; DS:DX = buffer, CX = length
file_write:
        mov     bx, [fhandle]
        mov     ah, 0x40
        int     0x21
        ret

; AL=selector, returns AL=value
test_9a0_full:
        call    rd9a0
        ret
test_9a0_bit0:
        call    rd9a0
        and     al, 1
        ret
test_9a0_bit1:
        call    rd9a0
        and     al, 2
        shr     al, 1
        ret
rd9a0:
        mov     dx, 0x9A0
        out     dx, al
        in      al, dx
        ret

; AL=actual, CL=expected, CH=test number
expect:
        cmp     al, cl
        je      .pass
        inc     word [failcnt]
        jmp     .write
.pass:
        inc     word [passcnt]
.write:
        mov     ah, al
        mov     al, ch
        call    write_test
        ret

; AL=test number, AH=value
write_test:
        push    ax
        mov     di, linebuf
        mov     byte [di], 'T'
        inc     di
        mov     bl, al
        shr     bl, 4
        and     bl, 0x0F
        call    hex_digit
        mov     [di], bl
        inc     di
        mov     bl, al
        and     bl, 0x0F
        call    hex_digit
        mov     [di], bl
        inc     di
        mov     byte [di], '='
        inc     di
        mov     bl, ah
        shr     bl, 4
        and     bl, 0x0F
        call    hex_digit
        mov     [di], bl
        inc     di
        mov     bl, ah
        and     bl, 0x0F
        call    hex_digit
        mov     [di], bl
        inc     di
        mov     byte [di], 0x0D
        inc     di
        mov     byte [di], 0x0A
        inc     di
        mov     dx, linebuf
        mov     cx, 8
        call    file_write
        pop     ax
        ret

; BL = 0..15, returns ASCII in BL
hex_digit:
        add     bl, '0'
        cmp     bl, '9'
        jbe     .done
        add     bl, 7
.done:
        ret

; ---- キー待ち（PC-98 BIOS INT 18h AH=0）----
wait_key:
        xor     ah, ah
        int     0x18
        ret

; ---- 256色モードにする（0x6A=0x21、2画面=0x68 / 1画面=0x69）----
pegc_256_on:
        mov     al, 0x21
        out     0x6A, al
        ret

; ---- パックトピクセル、2画面、ページ 0 に 8 色の帯 ----
pegc_packed_2screen:
        call    pegc_256_on
        mov     al, 0x68                ; 2画面
        out     0x6A, al
        mov     ax, 0xE000
        mov     es, ax
        mov     byte [es:0x0100], 0x00  ; パックト
        mov     byte [es:0x0102], 0x01  ; リニア FB 有効（表示には使わない）
        call    set_palette
        xor     bx, bx                  ; バンク 0..7
.fill:
        mov     ax, 0xE000
        mov     es, ax
        mov     [es:0x0004], bl         ; E0004 = バンク
        mov     ax, 0xA800
        mov     es, ax
        xor     di, di
        mov     al, bl
        mov     ah, al
        mov     cx, 0x4000              ; 16K ワード = 32KB
        rep     stosw
        inc     bx
        cmp     bx, 8
        jb      .fill
        mov     al, 0
        out     0xA4, al                ; 表示ページ 0
        ret

; ---- プレーン、2画面、ページ 0 を 0x2A で塗る ----
pegc_planar_2screen:
        call    pegc_256_on
        mov     al, 0x68
        out     0x6A, al
        call    set_palette
        mov     ax, 0xE000
        mov     es, ax
        mov     byte [es:0x0100], 0x01  ; プレーン
        mov     byte [es:0x0104], 0x00  ; 全プレーン有効
        mov     byte [es:0x0108], 0xA0  ; ROP: bit7+bit5 = C4
        mov     byte [es:0x0109], 0x91  ; bit8=1 (CPU), bit12=1 (ROP), bit15=1 (1パレット)
        mov     byte [es:0x010C], 0xFF  ; ピクセルマスク 0xFFFF
        mov     byte [es:0x010D], 0xFF
        mov     byte [es:0x010E], 0x00
        mov     byte [es:0x010F], 0x00
        mov     byte [es:0x0110], 0x0F  ; ブロック長 16
        mov     byte [es:0x0111], 0x00
        mov     byte [es:0x0112], 0x00  ; 読みシフト
        mov     byte [es:0x0113], 0x00  ; 書きシフト
        mov     byte [es:0x0114], 0x2A  ; C1
        mov     di, 0x0120              ; パターン 0x2A x 32
        mov     cx, 32
        mov     al, 0x2A
.pat:
        mov     [es:di], al
        inc     di
        loop    .pat
        mov     ax, 0xA800
        mov     es, ax
        xor     di, di
        mov     ax, 0xFFFF
        mov     cx, 0x4000              ; 32KB = 256KB（640x400）
        rep     stosw
        mov     al, 0
        out     0xA4, al
        ret

; ---- パックトピクセル、1画面、ページ 0 に 10 色の帯 ----
pegc_packed_1screen:
        call    pegc_256_on
        mov     al, 0x69                ; 1画面
        out     0x6A, al
        mov     ax, 0xE000
        mov     es, ax
        mov     byte [es:0x0100], 0x00
        mov     byte [es:0x0102], 0x01
        call    set_palette
        xor     bx, bx                  ; バンク 0..9（300KB）
.fill:
        mov     ax, 0xE000
        mov     es, ax
        mov     [es:0x0004], bl
        mov     ax, 0xA800
        mov     es, ax
        xor     di, di
        mov     al, bl
        mov     ah, al
        mov     cx, 0x4000
        rep     stosw
        inc     bx
        cmp     bx, 10
        jb      .fill
        mov     al, 0
        out     0xA4, al
        ret

; ---- パレット 0..7（PC-98 の順: 番号, G, R, B）----
set_palette:
        mov     si, palette
        mov     cx, 10
        cld
.loop:
        mov     al, [si]
        out     0xA8, al
        mov     al, [si+1]
        out     0xAA, al
        mov     al, [si+2]
        out     0xAC, al
        mov     al, [si+3]
        out     0xAE, al
        add     si, 4
        loop    .loop
        ; プレーン用の色 0x2A = 黄（G=AA, R=AA, B=0）
        mov     al, 0x2A
        out     0xA8, al
        mov     al, 0xAA
        out     0xAA, al
        out     0xAC, al
        xor     al, al
        out     0xAE, al
        ret

; ---- テキストモードへ戻す ----
pegc_text:
        mov     al, 0x20
        out     0x6A, al                ; EGC 16色
        mov     al, 0x69
        out     0x6A, al                ; 1画面
        mov     al, 0
        out     0xA4, al
        out     0xA6, al
        mov     ah, 0x0C                ; テキスト表示 ON
        int     0x18
        ret

msg_pack db 'PEGC test: packed 2-screen. Press a key...', 0Dh, 0Ah, '$'
msg_done db 'PEGCREG done. See PEGCREG.TXT', 0Dh, 0Ah, '$'
msg_blank db 'PEGCTEST 5: display OFF. Press a key to turn it back on.', 0Dh, 0Ah, '$'
msg_blank_done db 'Display ON.', 0Dh, 0Ah, '$'
msg_open_fail db 'PEGCREG: cannot create PEGCREG.TXT', 0Dh, 0Ah, '$'
result_name db 'PEGCREG.TXT', 0
result_hdr db 'PEGCREG1', 0Dh, 0Ah
result_hdr_len equ $ - result_hdr
fhandle dw 0
passcnt dw 0
failcnt dw 0
sum16 dw 0
linebuf times 16 db 0
palette:
        db 0, 0x00, 0x00, 0x00
        db 1, 0x00, 0x00, 0xAA
        db 2, 0x00, 0xAA, 0x00
        db 3, 0x00, 0xAA, 0xAA
        db 4, 0xAA, 0x00, 0x00
        db 5, 0xAA, 0x00, 0xAA
        db 6, 0xAA, 0x55, 0x00
        db 7, 0xAA, 0xAA, 0xAA
        db 8, 0x55, 0x55, 0x00
        db 9, 0x55, 0xAA, 0xAA
