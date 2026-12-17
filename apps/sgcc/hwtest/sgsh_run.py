# ファイラーから F6 で sgsh を開き、引数のコマンドを順に打って `ended (code ` を待つ。最後に exit。
# 使い方: sgsh_run.py log.bin "cmd1" "cmd2" ...（sgsh の今のフォルダーはファイラーの位置。絶対パスで書く）
import serial, time, threading, sys
s = serial.Serial('/dev/ttyACM0', 921600, timeout=0.1)
log = bytearray(); stop = False
def rd():
    while not stop:
        log.extend(s.read(4096))
threading.Thread(target=rd, daemon=True).start()
def send(b): s.write(b); s.flush()
def wait_end(n, t):
    end = time.time() + t
    while time.time() < end and log.count(b"ended (code ") < n:
        time.sleep(0.2)
send(b"\x1b[17~"); time.sleep(2.5)                 # F6: sgsh in the current folder
if b"sgsh" not in log:
    stop = True; time.sleep(0.2); open(sys.argv[1], 'wb').write(log)
    sys.exit("sgsh did not start: nothing more sent")
k = 0
for cmd in sys.argv[2:]:
    send(cmd.encode() + b"\r"); k += 1
    wait_end(k, 120); time.sleep(0.5)
send(b"exit\r"); time.sleep(2)
stop = True; time.sleep(0.2)
open(sys.argv[1], 'wb').write(log)
