10 REM POSIX IPC の見本（2026-12-12）: send.rb と同じ
15 REM MOD は 16 ビットの整数で計算する（32767 を超えると ?FC）ので、大きな数は INT で割った余りを出す（2026-12-13）
20 N = VAL(COMMAND$): IF N <= 0 THEN N = 100
30 Q = Machine.MqOpen("q"): IF Q < 0 THEN PRINT "basic: open failed"; Q: END
40 FOR I = 0 TO N - 1: R = Machine.MqSend(Q, "basic " + MID$(STR$(I), 2), I - INT(I / 3) * 3): NEXT I
50 R = Machine.MqSend(Q, "basic end", 0)
60 PRINT "basic: sent"; N
