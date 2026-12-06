10 REM sgnano test: 640x480 Mandelbrot, based on apps/testapp/m640.c
20 SCREEN 2
30 CLS
40 DIM P(64)
50 FOR I = 0 TO 63
60   T = I / 64: U = 1 - T
70   P(I) = RGB(INT(9 * U * T * T * T * 255), INT(15 * U * U * T * T * 255), INT(8.5 * U * U * U * T * 255))
80 NEXT I
90 P(64) = 0
100 W = 640: H = 480: X0 = -2.2: DX = 3.2 / W: Y0 = -1.2: DY = 2.4 / H
110 FOR PY = 0 TO H / 2 - 1
120   CI = Y0 + (PY + .5) * DY: CI2 = CI * CI
130   FOR PX = 0 TO W - 1
140     CR = X0 + PX * DX
150     Q = (CR - .25) * (CR - .25) + CI2
160     IF Q * (Q + CR - .25) <= .25 * CI2 OR (CR + 1) * (CR + 1) + CI2 <= .0625 THEN N = 64: GOTO 210
170     ZR = 0: ZI = 0
180     FOR N = 0 TO 63
190       ZR2 = ZR * ZR: ZI2 = ZI * ZI
200       IF ZR2 + ZI2 > 4 THEN GOTO 210
205       ZI = 2 * ZR * ZI + CI: ZR = ZR2 - ZI2 + CR
207     NEXT N
208     N = 64
210     PSET PX, PY, P(N)
220     PSET PX, H - 1 - PY, P(N)
230   NEXT PX
240 NEXT PY
250 PRINT "DONE"
