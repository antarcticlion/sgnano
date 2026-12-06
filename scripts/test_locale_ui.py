#!/usr/bin/env python3
"""実機: 表示言語の切り替えを 1 つ試す（2026-11-17）。

- 起動の 45 秒後に出る「時刻を合わせる」窓を先に処理する（Enter で、入っている時刻をそのまま使う）。
  この窓が出ている間はファイラーのキーが届かないので、これを飛ばさないと設定が開かない。
- Alt+F8（設定）は UART のキーでは修飾が落ちるので、遠隔コマンド FKEY に
  修飾つきのキーコード（KEY_MOD_ALT | KEY_F(8) = 1160）を渡す。
- 言語の一覧の先頭（日本語の次）の言語を選び、S: の書庫から平文を展開して読み込むことを
  ログ（[locale] extracted ... / [locale] language ...）で確かめる。最後に日本語へ戻す。

  python3 scripts/test_locale_ui.py [--tty /dev/ttyACM0] [--wait 50]
"""
import argparse, serial, sys, time

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--tty', default='/dev/ttyACM0')
    ap.add_argument('--wait', type=float, default=50.0, help='起動から時刻の窓を待つ秒数')
    a = ap.parse_args()
    s = serial.Serial(a.tty, 921600, timeout=0.1)

    def read_for(sec, quiet=False):
        end = time.time() + sec
        buf = b''
        while time.time() < end:
            b = s.read(4096)
            if b: buf += b
        t = buf.decode('utf-8', 'replace')
        if not quiet: print(t[-4000:], end='')
        return t

    def cmd(c, wait=1.0):
        s.reset_input_buffer()
        s.write(b'\x1e' + c.encode() + b'\n')
        return read_for(wait)

    def key(n, wait=0.15):
        s.reset_input_buffer()
        s.write(b'\x1eFKEY %d\n' % n)
        read_for(wait, quiet=True)

    print('== filer に戻す ==')
    for _ in range(3): key(27, 0.4)
    print('== 時刻の窓を待つ（%g 秒） ==' % a.wait)
    time.sleep(a.wait)
    st = cmd('FSTATE', 0.5)
    if 'name=1' in st:
        print('== 時刻の窓: 入っている時刻で Enter ==')
        key(13, 1.0)
    print('== Alt+F8（設定） ==')
    key(1160, 1.5)
    time.sleep(2.0)                           # ファイラーのタスクがキーを取るまで待つ
    print('== 言語の一覧の先頭へ ==')
    key(13)                                  # 表示の言語
    for _ in range(70): key(144, 0.12)       # 上端（日本語）
    key(145, 0.15)                           # 日本語の次の言語（書庫の先頭）
    key(13, 0.5)
    print('== 展開と読み込みを待つ ==')
    log = read_for(25)
    st = cmd('FSTATE', 0.5)
    back = 'settings=1' in st and 'level=0' in st
    ok = '[locale] extracted ' in log and '[locale] language ' in log and back
    print('== 日本語へ戻す ==')
    key(1160, 1.5)
    time.sleep(2.0)
    key(13)
    for _ in range(70): key(144, 0.12)
    key(13, 0.5)
    read_for(8)
    print('== %s ==' % ('OK' if ok else 'NG: 展開/読み込みのログが無い'))
    return 0 if ok else 1

if __name__ == '__main__':
    sys.exit(main())
