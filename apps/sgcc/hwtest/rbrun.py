# 実機で .sgx を RBRUN し、UART ログを `ended (code ` まで取る。使い方: rbrun.py A:/path/x.sgx log.bin
# 送る前に FSTATE が list=1 busy=0 であることを確かめること。終わったあとの端末の画面は ESC で閉じる
import serial, time, threading, sys
s = serial.Serial('/dev/ttyACM0', 921600, timeout=0.1)
log = bytearray(); stop = False
def rd():
    while not stop:
        log.extend(s.read(4096))
threading.Thread(target=rd, daemon=True).start()
s.write(("\x1eRBRUN %s\n" % sys.argv[1]).encode()); s.flush()
end = time.time() + 20
while time.time() < end and b"ended (code " not in log:
    time.sleep(0.2)
time.sleep(0.5)
stop = True; time.sleep(0.2)
open(sys.argv[2], 'wb').write(log)
