# 3. 2 枠のキューに 4 言語が混ぜた優先度で送り、3 言語が同時に受ける（2026-12-12）。`source S:/ipc/s3.csh`
# 期待: tot=240 ends=4、受け手はどれも IPC RECV OK
cd S:/ipc
ipcrm q tot totlock
mq create q 2 32
python recv.py 4 &
ruby recv.rb 4 &
ipctest recv 4 &
ipctest send 60 &
ruby send.rb 60 &
python send.py 60 &
sgbasic send.bas 60 &
wait
ruby show.rb
ipcs
echo S3 END
