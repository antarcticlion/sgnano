# POSIX IPC の意地悪な試し 1（2026-12-13、計画の A3・A4）。ジョブは %+（いちばん新しいもの）で指す。
# `source S:/ipc/abuse1.csh`。
# 期待: useh が「another program's handle works」「the owner ended: EBADF」で NG なし、
#       消されたキューで待つ 4 言語は新しい q の hello を横取りせず（mq recv が hello を受ける）、
#       ends で 4 つとも終わり、最後の ipcs に q も ab_ も残らない
cd S:/ipc
ipcrm ab_h ab_go ab_mine q
echo == A3: a handle passed to another program
ipcabuse puth &
sleep 1
ipcabuse useh
wait
ipcabuse useh after
echo == A4: unlink a queue while 4 languages wait on it
mq create q 4 32
ipctest wait &
ruby wait.rb &
python wait.py &
sgbasic wait.bas &
sleep 2
ipcrm -q q
ipcs
mq create q 4 32
mq send q hello
sleep 1
mq recv -t 1 q
ends %+
ends %+
ends %+
ends %+
sleep 1
wait
ipcrm q
ipcs
echo ABUSE1 END
