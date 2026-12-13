10 REM POSIX IPC の意地悪な試し（2026-12-13）: キュー "q" でいつまでも待つ（abuse1.csh で消される・止められる）
20 Q = Machine.MqOpen("q"): M$ = Machine.MqReceive(Q)
30 PRINT "basic: wait returned"; Machine.IpcStatus; M$
