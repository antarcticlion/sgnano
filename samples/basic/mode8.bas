' 画面モード 8（テキスト + ローレゾ M7 + BG1 スクロール遠景 + OBJ）の見本（2026-11-29、α3。docs/lowres_extended_guide.md）
'
' BG0 のアフィン面を 3D 遠近法フロア（初期値）/ 2D 回転で表示し、
' BG1 にスクロール遠景（空・雲・山）、OBJ に 16x16 の玉 8 個（手前 6・奥 2）を重ねる。
' キー: d = 3D 床 / 2D 回転切替、o = wrap / transparent 切替、m = BGM 一時停止、p = 止める・動かす、q / ESC = 終わり
DEFDBL A-Z
Machine.Mode = 8

' タイル 0: 市松、1: 枠、2: 透過、3..9: スクロール遠景（空・星・雲・山）
FOR Y = 0 TO 7
    FOR X = 0 TO 7
        C = 1
        IF ((INT(X / 4) + INT(Y / 4)) MOD 2) = 1 THEN C = 2
        Machine.LrPattern 0, X, Y, C
        C2 = 3
        IF X = 0 OR Y = 0 OR X = 7 OR Y = 7 THEN C2 = 4
        Machine.LrPattern 1, X, Y, C2
        Machine.LrPattern 2, X, Y, 128
        C3 = 1
        IF (X = 2 AND Y = 1) OR (X = 6 AND Y = 5) THEN C3 = 8
        Machine.LrPattern 3, X, Y, C3
        C4 = 2: IF Y >= 4 THEN C4 = 3
        Machine.LrPattern 4, X, Y, C4
        Machine.LrPattern 5, X, Y, 4
        DX = X - 4: DY = Y - 4
        C6 = 3: IF DX * DX + DY * DY * 2 <= 12 THEN C6 = 5
        Machine.LrPattern 6, X, Y, C6
        C7 = 4: IF X >= 7 - Y THEN C7 = 7: IF X = 7 - Y THEN C7 = 6
        Machine.LrPattern 7, X, Y, C7
        C8 = 4: IF X <= Y THEN C8 = 7: IF X = Y THEN C8 = 6
        Machine.LrPattern 8, X, Y, C8
        C9 = 7: IF ((X + Y) MOD 4) = 0 THEN C9 = 6
        Machine.LrPattern 9, X, Y, C9
        C10 = 9: IF ((X + Y) MOD 8) < 2 THEN C10 = 10
        Machine.LrPattern 10, X, Y, C10
        C11 = 11: IF ((X + 8 - Y) MOD 8) < 2 THEN C11 = 12
        Machine.LrPattern 11, X, Y, C11
    NEXT X
NEXT Y

' タイル 128..131: 16x16 オブジェクト（光る玉、色 1..15）
FOR Y = 0 TO 15
    FOR X = 0 TO 15
        DX = X - 8: DY = Y - 8
        CV = 128
        IF DX * DX + DY * DY < 56 THEN HD = (X - 5) * (X - 5) + (Y - 5) * (Y - 5): CV = 15 - INT(HD / 4): IF CV < 2 THEN CV = 2
        IF CV < 128 AND CV > 15 THEN CV = 15
        IDX = Y * 16 + X
        TL = 128 + INT(IDX / 64)
        RM = IDX MOD 64
        Machine.LrPattern TL, RM MOD 8, INT(RM / 8), CV
    NEXT X
NEXT Y

Machine.LrPalette 0, 0, 0, 0, 0
Machine.LrPalette 0, 1, 255, 220, 48
Machine.LrPalette 0, 2, 28, 92, 224
Machine.LrPalette 0, 3, 216, 56, 56
Machine.LrPalette 0, 4, 248, 248, 248
Machine.LrPalette 4, 0, 8, 12, 32
Machine.LrPalette 4, 1, 10, 18, 52
Machine.LrPalette 4, 2, 24, 56, 136
Machine.LrPalette 4, 3, 52, 112, 196
Machine.LrPalette 4, 4, 128, 188, 240
Machine.LrPalette 4, 5, 244, 248, 255
Machine.LrPalette 4, 6, 72, 108, 160
Machine.LrPalette 4, 7, 40, 64, 116
Machine.LrPalette 4, 8, 255, 248, 180
Machine.LrPalette 4, 9, 16, 72, 92
Machine.LrPalette 4, 10, 56, 212, 196
Machine.LrPalette 4, 11, 76, 36, 128
Machine.LrPalette 4, 12, 216, 96, 224
FOR C = 1 TO 15
    HI = 0: IF C > 12 THEN HI = (C - 12) * 48
    R1 = INT(255 * C / 15) + HI: IF R1 > 255 THEN R1 = 255
    G1 = INT(72 * C / 15) + HI: IF G1 > 255 THEN G1 = 255
    B1 = INT(72 * C / 15) + HI: IF B1 > 255 THEN B1 = 255
    Machine.LrPalette 5, C, R1, G1, B1
    R2 = INT(72 * C / 15) + HI: IF R2 > 255 THEN R2 = 255
    G2 = INT(248 * C / 15) + HI: IF G2 > 255 THEN G2 = 255
    B2 = INT(112 * C / 15) + HI: IF B2 > 255 THEN B2 = 255
    Machine.LrPalette 6, C, R2, G2, B2
    R3 = INT(72 * C / 15) + HI: IF R3 > 255 THEN R3 = 255
    G3 = INT(224 * C / 15) + HI: IF G3 > 255 THEN G3 = 255
    B3 = INT(255 * C / 15) + HI: IF B3 > 255 THEN B3 = 255
    Machine.LrPalette 7, C, R3, G3, B3
    R4 = INT(255 * C / 15) + HI: IF R4 > 255 THEN R4 = 255
    G4 = INT(224 * C / 15) + HI: IF G4 > 255 THEN G4 = 255
    B4 = INT(56 * C / 15) + HI: IF B4 > 255 THEN B4 = 255
    Machine.LrPalette 8, C, R4, G4, B4
NEXT C

Machine.LrClear
FOR TX = 0 TO 63
    M7 = (TX * 3) MOD 7
    IF M7 < 4 THEN HM = 1 + ((TX * 3) MOD 4) ELSE HM = 1 + (6 - M7)
    TOP = 8 - HM
    FOR TY = 0 TO 63
        LX = TX MOD 8: LY = TY MOD 8
        T0 = 0
        IF LX >= 2 AND LX <= 6 AND LY >= 2 AND LY <= 6 THEN T0 = 2
        IF LX = 0 OR LY = 0 THEN T0 = 1
        Machine.LrMap 0, TX, TY, T0, 0
        T1 = 11: IF ((INT(TX / 2) + INT(TY / 2)) MOD 2) = 1 THEN T1 = 10
        IF TY < 8 THEN T1 = 9
        IF TY = TOP THEN IF (TX MOD 2) = 1 THEN T1 = 8 ELSE T1 = 7
        IF TY < TOP THEN T1 = 5
        IF TY <= 4 THEN T1 = 4: IF ((TX MOD 9) = 2 AND TY = 3) OR ((TX MOD 11) = 6 AND TY = 4) THEN T1 = 6
        IF TY <= 2 THEN T1 = 3
        Machine.LrMap 1, TX, TY, T1, 4
    NEXT TY
NEXT TX
Machine.LrMap 0, 0, 0, 2, 0
Machine.LrBgVisible 1, 1
FOR I = 0 TO 7
    PR = 2: IF I >= 6 THEN PR = 1
    Machine.LrObj I, 152, 120, 128, 16, 16, 5 + (I MOD 4), PR
NEXT I
Machine.LrObjVisible 1

Machine.TextClear
Machine.TextPut 1, 0, "MODE 8  M7+BG1 scroll+OBJ   d:2D/3D  o:wrap/tr  m:BGM  p:pause  q:quit"
Machine.TextPut 1, 1, "sgnano  ABCabc012  ｱｲｳｴｵ  あいう漢字ＡＢＣ"
IF Sound.Play("WTF4CH.mid", -1) = 0 THEN R = Sound.Play("S:/testapp/WTF4CH.mid", -1)

A = 0
P = 0
PERSP = 1
OVER = 0
PX = 256
PY = 256
FR = 0
Machine.LrM7Over OVER
GOSUB 310
ALIVE = 1
WHILE ALIVE
    K = Machine.Key
    IF K = 113 OR K = 27 THEN ALIVE = 0
    IF K = 112 THEN P = 1 - P: GOSUB 310
    IF K = 100 THEN PERSP = 1 - PERSP: GOSUB 310
    IF K = 111 THEN OVER = 1 - OVER: Machine.LrM7Over OVER: GOSUB 310
    IF K = 109 AND Sound.Playing THEN IF Sound.Paused THEN Sound.Resume ELSE Sound.Pause
    IF ALIVE = 1 AND P = 0 THEN GOSUB 100
    IF ALIVE = 1 THEN Machine.VSync
WEND
Sound.Stop
END

100 FR = FR + 1
IF PERSP = 1 THEN GOTO 200
A = A + 0.014
SC = 0.75 + 0.25 * SIN(A * 0.7)
CC = COS(A) * 256 / SC
SS = SIN(A) * 256 / SC
Machine.LrM7Set INT(CC), INT(-SS), INT(SS), INT(CC), 160, 120, 0, 0
Machine.LrM7Commit
SX = FR MOD 512
GOTO 250

200 A = A + 0.008
CA = COS(A): SA = SIN(A)
PX = PX - SA * 1.5: PY = PY + CA * 1.5
FOR L = 0 TO 239
    IF L < 64 THEN Machine.LrM7Line L, 0, 0, 0, 0: GOTO 210
    Z = 6720 / (L - 56)
    ST = Z / 140
    DU = CA * ST: DV = SA * ST
    U0 = (PX - SA * Z) - DU * 160
    V0 = (PY + CA * Z) - DV * 160
    Machine.LrM7Line L, INT(U0 * 256), INT(V0 * 256), INT(DU * 256), INT(DV * 256)
210 NEXT L
Machine.LrM7Commit
SX = INT(A * 162.9747 + INT(FR / 2)) MOD 512
IF SX < 0 THEN SX = SX + 512

250 Machine.LrScroll 1, SX, 0
TM = FR * 0.04
FOR I = 0 TO 5
    PH = TM + I * 1.0472
    Machine.LrObjMove I, 152 + INT(116 * COS(PH)), 132 + INT(54 * SIN(PH * 1.3))
NEXT I
FOR J = 0 TO 1
    PH = TM * 0.7 + J * 3.1416
    Machine.LrObjMove 6 + J, 152 + INT(128 * SIN(PH)), 46 + INT(26 * COS(PH * 1.5))
NEXT J
RETURN

310 M$ = "2D": IF PERSP = 1 THEN M$ = "3D"
O$ = "wrap ": IF OVER = 1 THEN O$ = "trans"
ST$ = "RUN  ": IF P = 1 THEN ST$ = "PAUSE"
Machine.TextPut 1, 26, M$ + "  over=" + O$ + "  BGM=SMF  OBJ=8  " + ST$ + "   "
RETURN
