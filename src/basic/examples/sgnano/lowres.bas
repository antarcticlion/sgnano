10 REM sgnano test: low-resolution tile surface (modes 3-6)
20 SCREEN 3
30 PRINT "LR"; Machine.LrReady; Machine.LrPlanes; Machine.LrPalettes
40 Machine.LrPattern 1, 0, 0, 15
50 Machine.LrPattern 1, 1, 1, 14
60 Machine.LrMap 0, 10, 10, 1
70 Machine.LrPalette 0, 15, Machine.RGB(255, 255, 255)
80 Machine.LrScroll 0, 0, 0
90 Machine.LrShow 0, -1
100 Machine.LrObjShow 0
110 Machine.LrCommit
120 PRINT "LOWRES OK"
