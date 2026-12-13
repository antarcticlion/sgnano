# POSIX IPC の意地悪な試し 2（2026-12-13、計画の A4・R11）。シェルを開き直してから
# `source S:/ipc/abuse2.csh`。
# 期待: 止めた持ち主の間は python が TIMEDOUT、持ち主を再開して終わらせると got、
#       rmheld.rb が listed=true unlinked=true・unlock ok・gone=true、最後の ipcs が空
cd S:/ipc
ipcrm cntlock ab_lk
echo == A4: suspend the job holding a mutex
ruby hold.rb 3 &
sleep 1
suspend %+
python lockto.py 0.5
resume %+
wait
python lockto.py 1
echo == R11: ipcrm from Ruby system on a mutex it holds
ruby rmheld.rb
ipcrm cntlock
ipcs
echo ABUSE2 END
