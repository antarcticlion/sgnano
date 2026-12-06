# sgsh の試し（2026-11-01）: ファイルの各行を UART から 1 行ずつ打ち、プロンプト（"% " / "? "）が戻るまで待って出力を見せる。
# ファームのキーの環は 64 個なので、まとめて流すとあふれる。使い方: python3 scripts/sh_test.py lines.txt（シェルはファイラーの x で起動しておく）
import serial, sys, time, re
s = serial.Serial('/dev/ttyACM0', 921600, timeout=0.1)
s.reset_input_buffer()
def read_until_prompt(lim=20):
    b = b''; t = time.time()
    while time.time() - t < lim:
        b += s.read(4096)
        txt = b.decode('utf-8', 'replace')
        lines = [l for l in txt.replace('\r', '').split('\n') if not l.startswith('[')]
        if lines and re.search(r'(%|\?) $', lines[-1]): return txt
    return b.decode('utf-8', 'replace') + '\n<<timeout>>'
for line in open(sys.argv[1], encoding='utf-8').read().split('\n'):
    if not line: continue
    for ch in line.encode('utf-8'):
        s.write(bytes([ch])); time.sleep(0.004)
    s.write(b'\r')
    out = read_until_prompt()
    for l in out.replace('\r', '').split('\n'):
        if l.startswith('[') or not l.strip(): continue
        print(l)
