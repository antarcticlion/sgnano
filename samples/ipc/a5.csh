# A5. 4 言語が 1 本ずつ送り、4 言語が 1 本ずつ受ける（8 本、2026-12-13）。`source S:/ipc/a5.csh`
# 数は変数 n（既定 500）。長く回すときは `set n = 20000` のあとに source する。
# 期待: tot=4n ends=4、受け手はどれも IPC RECV OK（送り手・優先度ごとの順の崩れ 0）、終わったら ipcs は空
cd S:/ipc
if ( ! $?n ) set n = 500
ipcrm q tot totlock
mq create q 8 32
python recv.py 4 &
ruby recv.rb 4 &
sgbasic recv.bas 4 &
ipctest recv 4 &
ipctest send $n &
ruby send.rb $n &
python send.py $n &
sgbasic send.bas $n &
wait
ruby show.rb
ipcrm q tot totlock
ipcs
echo A5 END
