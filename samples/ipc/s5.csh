# 5. 待ちの途中で止める（4 言語）（2026-12-12）。ジョブの番号を 1 から使うので、シェルを開き直してから
# `source S:/ipc/s5.csh`。期待: 止めたあと ipcs の q の REFS が 0、あとから送った hello を誰も横取りしない
cd S:/ipc
ipcrm q tot totlock
mq create q 2 32
ipctest wait &
ruby recv.rb 9 &
python recv.py 9 &
sgbasic recv.bas 9 &
sleep 2
jobs
ends %1
ends %2
ends %3
ends %4
sleep 1
wait
ipcs
mq send q hello
mq recv -t 1 q
ipcrm cnt cntlock done q tot totlock
ipcs
echo S5 END
