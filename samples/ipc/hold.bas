10 REM POSIX IPC の見本（2026-12-12）: hold.rb と同じ
20 S = VAL(COMMAND$): IF S <= 0 THEN S = 3
30 M = Machine.MutexOpen("cntlock"): R = Machine.MutexLock(M)
40 PRINT "basic: holding cntlock for"; S; "s (not unlocking)"
50 T = Machine.Ms: WHILE Machine.Ms - T < S * 1000: Machine.VSync 1: WEND
60 END
