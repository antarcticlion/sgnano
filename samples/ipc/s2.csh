# 2. 4 言語（SGX・Ruby・Python・BASIC）で同じ数を取り合う（2026-12-12）。`source S:/ipc/s2.csh`
# 期待: cnt=25000（ruby 2000・python 2000・basic 1000・sgx 20000、遅い言語から先に始めて重ねる）。SGX は 16 回に 1 回、ミューテックスを持ったまま譲る
cd S:/ipc
ipcrm cnt cntlock done
sem create done
ruby counter.rb 2000 &
python counter.py 2000 &
sgbasic counter.bas 1000 &
sleep 1
ipctest counter 20000 &
sem wait -t 300 done
sem wait -t 300 done
sem wait -t 300 done
sem wait -t 300 done
wait
ruby show.rb
echo S2 END
