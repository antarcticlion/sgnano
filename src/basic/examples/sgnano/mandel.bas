10 REM sgnano test: text Mandelbrot, based on apps/testapp/mandel.c
20 SCREEN 1
25 WIDTH 80
30 C$ = " .,:-=+*%#"
40 IT = 40: H = 24: W = 79: NC = LEN(C$)
50 FOR Y = 0 TO H - 1
60   CI = (Y - H / 2) * 2.4 / H
70   FOR X = 0 TO W - 1
80     CR = (X - W * .65) * 3.2 / W
90     ZR = 0: ZI = 0: N = 0
100    WHILE N < IT AND ZR * ZR + ZI * ZI < 4
110      T = ZR * ZR - ZI * ZI + CR
120      ZI = 2 * ZR * ZI + CI
130      ZR = T
140      N = N + 1
150    WEND
160    IF N = IT THEN PRINT "@"; ELSE PRINT MID$(C$, (N MOD NC) + 1, 1);
170  NEXT X
180  PRINT
190 NEXT Y
