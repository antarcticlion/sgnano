# 4. ミューテックスを持ったまま終わる（4 言語）-> 待っていた別の言語が進む（2026-12-12）。`source S:/ipc/s4.csh`
# 期待: どの counter も終わり、cnt が s2 の値 + 20（25020）
cd S:/ipc
ipctest hold 2 &
sleep 0.5
python counter.py 5
ruby hold.rb 2 &
sleep 0.5
sgbasic counter.bas 5
python hold.py 2 &
sleep 0.5
ipctest counter 5
sgbasic hold.bas 2 &
sleep 0.5
ruby counter.rb 5
wait
ruby show.rb
echo S4 END
