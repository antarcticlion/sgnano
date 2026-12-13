10 REM POSIX IPC の見本（2026-12-12）: counter.rb と同じ。共有メモリの数をミューテックスで守って N 回足す
15 REM MOD は 16 ビットの整数で計算する（32767 を超えると ?FC）ので、大きな数は INT で割った余りを出す（2026-12-13）
20 N = VAL(COMMAND$): IF N <= 0 THEN N = 300
30 S = Machine.ShmOpen("cnt", 4): M = Machine.MutexOpen("cntlock"): D = Machine.SemOpen("done", 0)
40 IF S < 0 OR M < 0 OR D < 0 THEN PRINT "basic: open failed"; S; M; D: END
50 FOR I = 1 TO N
60 R = Machine.MutexLock(M)
70 GOSUB 1000: V = V + 1: GOSUB 2000
80 R = Machine.MutexUnlock(M)
90 NEXT I
100 GOSUB 1000: PRINT "basic: added"; N; "now"; V
110 R = Machine.SemPost(D)
120 END
1000 V = 0: FOR K = 3 TO 0 STEP -1: V = V * 256 + Machine.ShmPeek(S, K): NEXT K: RETURN
2000 W = V: FOR K = 0 TO 3: R = Machine.ShmPoke(S, K, W - INT(W / 256) * 256): W = INT(W / 256): NEXT K: RETURN
