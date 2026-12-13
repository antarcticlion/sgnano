10 REM POSIX IPC の BASIC の口を 1 つのプログラムの中で確かめる（2026-12-12）。ipctest.rb と同じ項目
20 NG = 0: CR = Machine.IPC_CREAT: EX = Machine.IPC_CREAT + Machine.IPC_EXCL
30 REM 共有メモリ
40 A = Machine.ShmOpen("t_shm", 64): B = Machine.ShmOpen("t_shm")
50 N$ = "shm size": OK = (A > 0 AND B > 0 AND Machine.ShmSize(A) = 64 AND Machine.ShmSize(B) = 64): GOSUB 9000
60 N$ = "shm same address": OK = (Machine.ShmAddress(A) = Machine.ShmAddress(B) AND Machine.ShmAddress(A) <> 0): GOSUB 9000
70 R = Machine.ShmWrite(A, 10, "hello")
80 N$ = "shm shared": OK = (Machine.ShmRead(B, 10, 5) = "hello"): GOSUB 9000
90 N$ = "shm zero": OK = (Machine.ShmPeek(B, 0) = 0 AND Machine.ShmPeek(B, 63) = 0): GOSUB 9000
100 N$ = "shm range": OK = (Machine.ShmWrite(A, 62, "abc") < 0): GOSUB 9000
110 N$ = "shm excl": OK = (Machine.ShmOpen("t_shm", 64, EX) = Machine.IPC_EXIST): GOSUB 9000
120 REM 境目の値: int に入らない数（2^31 を超える）・負の位置
130 N$ = "shm offset 2^32+5": OK = (Machine.ShmPeek(A, 4294967301) = -1 AND Machine.ShmRead(A, 4294967301, 1) = ""): GOSUB 9000
140 N$ = "shm write 2^31-1": OK = (Machine.ShmWrite(A, 2147483647, "x") < 0): GOSUB 9000
150 N$ = "shm write -1e30": OK = (Machine.ShmWrite(A, -1E+30, "x") < 0): GOSUB 9000
160 N$ = "shm poke 1e30": OK = (Machine.ShmPoke(A, 1E+30, 1) < 0): GOSUB 9000
170 N$ = "shm size 2^32+16": T = Machine.ShmOpen("t_big", 4294967312): OK = (T < 0): GOSUB 9000
180 N$ = "shm negative size": OK = (Machine.ShmOpen("t_big", -5) = Machine.IPC_NOENT): GOSUB 9000
190 N$ = "shm noent": OK = (Machine.ShmOpen("t_none") = Machine.IPC_NOENT): GOSUB 9000
200 REM キュー（優先度の高い順、同じ優先度は来た順）
210 Q = Machine.MqOpen("t_mq", 4, 16)
220 N$ = "mq send": OK = (Machine.MqSend(Q, "a", 0) = 0 AND Machine.MqSend(Q, "b", 5) = 0 AND Machine.MqSend(Q, "c", 5) = 0 AND Machine.MqSend(Q, "d", 9) = 0): GOSUB 9000
230 N$ = "mq full": OK = (Machine.MqSend(Q, "e", 0, 0) = Machine.IPC_TIMEDOUT): GOSUB 9000
240 N$ = "mq attr": OK = (Machine.MqCount(Q) = 4 AND Machine.MqMaxMsg(Q) = 4 AND Machine.MqMsgSize(Q) = 16): GOSUB 9000
250 G$ = "": FOR I = 1 TO 4: M$ = Machine.MqReceive(Q, 0): G$ = G$ + M$ + STR$(Machine.MqPrio): NEXT I
260 N$ = "mq order": OK = (G$ = "d 9b 5c 5a 0"): GOSUB 9000
270 M$ = Machine.MqReceive(Q, 0.01)
280 N$ = "mq empty": OK = (Machine.IpcStatus = Machine.IPC_TIMEDOUT AND M$ = ""): GOSUB 9000
290 N$ = "mq bad prio": OK = (Machine.MqSend(Q, "x", 32) < 0 AND Machine.MqSend(Q, "x", -1) < 0 AND Machine.MqSend(Q, "x", 1E+30) < 0): GOSUB 9000
300 N$ = "mq too long": OK = (Machine.MqSend(Q, "12345678901234567") < 0): GOSUB 9000
320 REM セマフォ
330 S = Machine.SemOpen("t_sem", 2)
340 N$ = "sem wait": OK = (Machine.SemWait(S, 0) = 0 AND Machine.SemWait(S, 0) = 0 AND Machine.SemWait(S, 0) = Machine.IPC_TIMEDOUT): GOSUB 9000
350 R = Machine.SemPost(S)
360 N$ = "sem value": OK = (Machine.SemValue(S) = 1): GOSUB 9000
370 U = Machine.SemOpen("", 1)
380 N$ = "sem unnamed": OK = (Machine.SemWait(U, 0) = 0 AND Machine.SemWait(U, 0) = Machine.IPC_TIMEDOUT): GOSUB 9000
390 N$ = "sem value 1e30": OK = (Machine.SemOpen("t_sem2", 1E+30) < 0): GOSUB 9000
400 REM ミューテックス
410 M = Machine.MutexOpen("t_mtx"): M2 = Machine.MutexOpen("t_mtx")
420 N$ = "mutex lock": OK = (Machine.MutexLock(M, 0) = 0): GOSUB 9000
430 N$ = "mutex nested": OK = (Machine.MutexLock(M2, 0) = 0 AND Machine.MutexUnlock(M2) = 0): GOSUB 9000
440 R = Machine.MutexUnlock(M)
450 N$ = "mutex relock": OK = (Machine.MutexLock(M, 0) = 0 AND Machine.MutexUnlock(M) = 0): GOSUB 9000
460 N$ = "mutex not owner": OK = (Machine.MutexUnlock(M) < 0): GOSUB 9000
470 REM 偽の口
480 N$ = "fake handles": OK = (Machine.SemPost(0) < 0 AND Machine.SemPost(-1) < 0 AND Machine.SemPost(1E+30) < 0 AND Machine.SemPost(S + 16777216) < 0 AND Machine.SemPost(Q) < 0): GOSUB 9000
490 REM 一覧と消す
500 N = Machine.IpcList: F = 0
510 FOR I = 0 TO N - 1: X$ = Machine.IpcName(I)
520 IF X$ = "t_shm" OR X$ = "t_mq" OR X$ = "t_sem" OR X$ = "t_mtx" THEN F = F + 1
530 NEXT I
540 N$ = "ipc list": OK = (F = 4): GOSUB 9000
541 REM 文書（docs/machine_api.md）の一覧の欄・定数・MqLength（R12、2026-12-13）
542 K = -1: FOR I = 0 TO N - 1: IF Machine.IpcName(I) = "t_mq" THEN K = I
543 NEXT I
544 N$ = "ipc list fields": OK = (K >= 0): IF K >= 0 THEN OK = (Machine.IpcKind(K) = Machine.IPC_MQ AND Machine.IpcRefs(K) >= 1 AND Machine.IpcUnlinked(K) = 0 AND Machine.IpcCount(K) = 0 AND Machine.IpcSize(K) >= 0 AND Machine.IpcValue(K) >= 0)
545 GOSUB 9000
546 N$ = "ipc constants": OK = (Machine.IPC_SHM <> Machine.IPC_MQ AND Machine.IPC_SEM <> Machine.IPC_MUTEX AND Machine.IPC_SHM > 0): GOSUB 9000
547 R = Machine.MqSend(Q, "xyz", 2): M$ = Machine.MqReceive(Q, 0)
548 N$ = "mq length": OK = (M$ = "xyz" AND Machine.MqLength = 3 AND Machine.MqPrio = 2): GOSUB 9000
550 N$ = "unlink": OK = (Machine.IpcUnlink("t_shm", Machine.IPC_SHM) = 0 AND Machine.IpcUnlink("t_mq") = 0 AND Machine.IpcUnlink("t_sem") = 0 AND Machine.IpcUnlink("t_mtx", Machine.IPC_MUTEX) = 0): GOSUB 9000
560 N$ = "unlinked still usable": OK = (Machine.ShmRead(B, 10, 5) = "hello"): GOSUB 9000
570 R = Machine.IpcClose(A): R = Machine.IpcClose(B): R = Machine.IpcClose(Q): R = Machine.IpcClose(S): R = Machine.IpcClose(U): R = Machine.IpcClose(M): R = Machine.IpcClose(M2)
580 N$ = "closed": OK = (Machine.ShmPeek(A, 0) = -1 AND Machine.IpcClose(A) < 0): GOSUB 9000
590 N = Machine.IpcList: F = 0
600 FOR I = 0 TO N - 1: IF LEFT$(Machine.IpcName(I), 2) = "t_" THEN F = F + 1
610 NEXT I
620 N$ = "gone": OK = (F = 0): GOSUB 9000
625 PRINT "basic:"; NC; "checks"
630 IF NG = 0 THEN PRINT "ipctest: all ok" ELSE PRINT "ipctest:"; NG; "NG"
640 END
9000 REM 画面に収まるよう、出すのは NG の項目と最後のまとめだけ
9010 NC = NC + 1: IF NOT OK THEN PRINT "NG "; N$: NG = NG + 1
9020 RETURN
