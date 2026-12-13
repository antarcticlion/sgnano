10 REM POSIX IPC の見本（2026-12-12）: recv.rb と同じ（送り手は ruby python basic sgx）
15 REM MOD は 16 ビットの整数で計算する（32767 を超えると ?FC）ので、大きな数は INT で割った余りを出す（2026-12-13）
20 SN = VAL(COMMAND$): IF SN <= 0 THEN SN = 1
30 Q = Machine.MqOpen("q"): T = Machine.ShmOpen("tot", 8): L = Machine.MutexOpen("totlock")
40 IF Q < 0 OR T < 0 OR L < 0 THEN PRINT "basic: open failed"; Q; T; L: END
50 DIM LS(3, 2): FOR I = 0 TO 3: FOR J = 0 TO 2: LS(I, J) = -1: NEXT J: NEXT I
60 BAD = 0: GOT = 0
70 M$ = Machine.MqReceive(Q, 0.2)
80 IF Machine.IpcStatus = 0 THEN 120
90 R = Machine.MutexLock(L): OF = 4: GOSUB 1000: R = Machine.MutexUnlock(L)
100 IF V >= SN AND Machine.MqCount(Q) = 0 THEN 300
110 GOTO 70
120 P = Machine.MqPrio: K = INSTR(M$, " "): W$ = LEFT$(M$, K - 1): A$ = MID$(M$, K + 1)
130 OF = 0: IF A$ = "end" THEN OF = 4
140 R = Machine.MutexLock(L): GOSUB 1000: V = V + 1: GOSUB 2000: R = Machine.MutexUnlock(L)
150 IF A$ = "end" THEN 70
160 J = -1: IF W$ = "ruby" THEN J = 0
170 IF W$ = "python" THEN J = 1
180 IF W$ = "basic" THEN J = 2
190 IF W$ = "sgx" THEN J = 3
200 X = VAL(A$): IF J < 0 OR P > 2 THEN BAD = BAD + 1: GOTO 70
210 IF X - INT(X / 3) * 3 <> P OR X <= LS(J, P) THEN BAD = BAD + 1
220 LS(J, P) = X: GOT = GOT + 1: GOTO 70
300 PRINT "basic: received"; GOT; "out of order"; BAD
310 IF BAD = 0 THEN PRINT "IPC RECV OK" ELSE PRINT "IPC RECV NG"
320 END
1000 V = 0: FOR K = 3 TO 0 STEP -1: V = V * 256 + Machine.ShmPeek(T, OF + K): NEXT K: RETURN
2000 W = V: FOR K = 0 TO 3: R = Machine.ShmPoke(T, OF + K, W - INT(W / 256) * 256): W = INT(W / 256): NEXT K: RETURN
