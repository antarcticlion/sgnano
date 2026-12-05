' BG4 + M7 + オブジェクト変形のデモ（2026-12-03、SGX ABI 5.31/5.32）
' 画面モード 8。BG3 = 空、BG2 = 山、BG1 = 雲、BG0 = M7 の 3D 遠近法の床、
' その上に 16x16 の星のオブジェクト（それぞれ中央を軸に回転・拡大）。+/- で 0〜16 個。
' キー: b = M7 のアフィン面、d = 停止/再開、o = wrap/transparent、+/- = オブジェクトの数、q/ESC = 終了
DEFDBL A-Z
Machine.LowresPlanes 4
Machine.Mode = 8

' ---- タイル ----
' 0: グリッドの線（色 1）。透過はタイル 512（範囲外 = 全画素透過の速い道）を使う
' 2..5: 16x16 の星、6: 空、7: 山、8: 雲
FOR Y = 0 TO 7
    FOR X = 0 TO 7
        Machine.LrPattern 0, X, Y, 1
        SK = 1
        IF (X = 2 AND Y = 1) OR (X = 6 AND Y = 5) OR (X = 4 AND Y = 6) THEN SK = 2
        Machine.LrPattern 6, X, Y, SK
        Machine.LrPattern 7, X, Y, 1
        Machine.LrPattern 8, X, Y, 1
    NEXT X
NEXT Y
' 16x16 の星（十字 + 向きが見える点）
FOR Y = 0 TO 15
    FOR X = 0 TO 15
        CV = 128
        IF ABS(X - 8) <= 1 OR ABS(Y - 8) <= 1 THEN CV = 1
        IF X = 12 AND Y = 12 THEN CV = 2
        IDX = Y * 16 + X
        TL = 2 + INT(IDX / 64)
        RM = IDX MOD 64
        Machine.LrPattern TL, RM MOD 8, INT(RM / 8), CV
    NEXT X
NEXT Y

' ---- パレット ----
Machine.LrPalette 0, 0, 0, 0, 0
Machine.LrPalette 0, 1, 0, 200, 220
Machine.LrPalette 0, 2, 30, 90, 220
Machine.LrPalette 1, 0, 0, 0, 0
Machine.LrPalette 1, 1, 40, 60, 200
Machine.LrPalette 1, 2, 255, 255, 255
Machine.LrPalette 2, 1, 110, 50, 200
Machine.LrPalette 2, 2, 200, 150, 255
Machine.LrPalette 3, 1, 245, 250, 255
Machine.LrPalette 4, 0, 0, 0, 0
Machine.LrPalette 4, 1, 255, 220, 48
Machine.LrPalette 4, 2, 255, 120, 60

' ---- マップ ----
' BG0: 上半分透過、下半分は太いグリッド（升の内側は透過で BG1〜3 が見える）
' 升 = 8 タイル、線の太さ = 2 タイル
FOR TY = 0 TO 63
    FOR TX = 0 TO 63
        T0 = 512
        IF TY >= 30 THEN IF (TX MOD 8) < 2 OR (TY MOD 8) < 2 THEN T0 = 0
        Machine.LrMap 0, TX, TY, T0, 0
        T1 = 512
        IF TY >= 3 AND TY <= 6 THEN IF ((TX + TY * 3) MOD 11) < 4 THEN T1 = 8
        Machine.LrMap 1, TX, TY, T1, 3
        Machine.LrMap 3, TX, TY, 6, 1
    NEXT TX
NEXT TY
FOR TX = 0 TO 63
    TOP = 28 + (TX * 7) MOD 5
    FOR TY = 0 TO 63
        T2 = 512: IF TY > TOP THEN T2 = 7
        Machine.LrMap 2, TX, TY, T2, 2
    NEXT TY
NEXT TX

' ---- オブジェクト ----
' 16 個ぶんをあらかじめ作っておき、+/- で N（0〜16）個だけ見せる
N = 3
FOR I = 0 TO 15
    Machine.LrObj I, 160, 100, 2, 16, 16, 4, 4
NEXT I
FOR I = N TO 15
    Machine.LrObjHide I
NEXT I
Machine.LrObjVisible 1

Machine.TextClear
Machine.TextPut 1, 0, "XFDEMO(BAS) BG4+M7  b:plane d:pause o:over +/-:obj q:quit"

PL = 0
P = 0
OVER = 0
A = 0
PX = 256
PY = 260
FR = 0
Machine.LrM7Plane 0
Machine.LrM7Over OVER
ALIVE = 1
WHILE ALIVE
    K = Machine.Key
    IF K = 113 OR K = 27 THEN ALIVE = 0
    IF K = 98 THEN PL = (PL + 1) MOD 4: Machine.LrM7Plane PL
    IF K = 100 THEN P = 1 - P
    IF K = 111 THEN OVER = 1 - OVER: Machine.LrM7Over OVER
    IF (K = 43 OR K = 61 OR K = 59) AND N < 16 THEN N = N + 1
    IF (K = 45 OR K = 95) AND N > 0 THEN N = N - 1: GOSUB 320
    IF ALIVE = 1 AND P = 0 THEN FR = FR + 1: A = A + 0.002: PX = PX - SIN(A) * 1.2: PY = PY + COS(A) * 1.2
    IF ALIVE = 1 THEN GOSUB 300
    IF ALIVE = 1 THEN Machine.TextPut 1, 1, "OBJ=" + MID$(STR$(N), 2) + "/16"
    IF ALIVE = 1 THEN Machine.VSync
WEND
END

300 ' M7（3D 遠近法の床）と星のオブジェクト
CA = COS(A): SA = SIN(A)
FOR L = 0 TO 239
    IF L < 64 THEN Machine.LrM7Line L, 0, 0, 0, 0: GOTO 310
    Z = 6720 / (L - 56)
    ST = Z / 140
    DU = CA * ST: DV = SA * ST
    U0 = (PX - SA * Z) - DU * 160
    V0 = (PY + CA * Z) - DV * 160
    Machine.LrM7Line L, INT(U0 * 256), INT(V0 * 256), INT(DU * 256), INT(DV * 256)
310 NEXT L
Machine.LrM7Commit
FOR I = 0 TO N - 1
    PH = I * 6.2831853 / N + FR * 0.018
    OX = 160 + INT(105 * COS(PH)) - 8
    OY = 120 + INT(60 * SIN(PH * 1.3)) - 8
    ROT = (FR * 2 + I * 19) MOD 240
    SC = INT(7282 * SIN(FR * 0.02 + I * 0.7))
    Machine.LrObj I, OX, OY, 2, 16, 16, 4, 4, 0, 0, ROT, SC
NEXT I
RETURN

320 ' N..15 を隠す
FOR I = N TO 15
    Machine.LrObjHide I
NEXT I
RETURN
