OPEN "A:/p2test/b2_alive_bas.out" FOR OUTPUT AS #1
FOR I = 1 TO 40
  PRINT #1, "BASALIVE"; I
  Machine.Vsync 6
NEXT I
CLOSE #1
PRINT "[B2-ALIVE-BAS] DONE"
