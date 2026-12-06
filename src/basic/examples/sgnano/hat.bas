10 REM sgnano test: mexican hat, based on apps/testapp/hat.c
20 SCREEN 2
30 CLS
40 DIM TOP(639)
50 FOR I = 0 TO 639: TOP(I) = 480: NEXT I
60 D2R = 3.14159265358979 / 180
70 FOR Y = -180 TO 180 STEP 6
80   FOR X = -180 TO 180 STEP .5
90     R = D2R * SQR(X * X + Y * Y)
100    Z = 100 * COS(R) - 30 * COS(3 * R)
110    SX = INT(320 + X * 1.2 + Y * .5)
120    SY = INT(260 - Y * .5 - Z * .9)
130    IF SX >= 0 AND SX < 640 AND SY < TOP(SX) THEN TOP(SX) = SY: K = INT((Z + 130) * 255 / 260): PSET SX, SY, RGB(K, 255 - K, 255)
140  NEXT X
150 NEXT Y
