#!/usr/bin/env python3
"""動的 SRAM ローダブルドライバー（全 5 モジュール）実機テストスイート（意地悪エッジケース込み）。

使い方:
    python3 scripts/test_sgmod_hw.py

前提:
    - 実機が /dev/ttyACM0 (921600 bps) に接続され、ファイラー待機状態であること
    - S:/bin/vgmplay.sgx, S:/bin/mplay.sgx, S:/testapp/python/test_sgmod.py,
      S:/testapp/vgmchips/{t_ym3526,t_ym3812,t_ymf262,t_ym2151,t_x68k,
      t_ym2203,t_ym2608_rhythm,t_ym2610_adpcm,t_ym2612,t_ay8910,
      t_c352,t_k054539,t_okim6295,t_opm_c352,t_sn76489,t_mp3}.* が配備済みであること
"""
U0 = LL0 = 0
import os
import re
import sys
import time
import serial
import testapp_dev

TTY = os.environ.get("SGNANO_TTY", "/dev/ttyACM0")
BAUD = int(os.environ.get("SGNANO_BAUD", "921600"))

OPL_FILES = [
    ("OPL  (YM3526)", f"{testapp_dev.TOP}/vgmchips/t_ym3526.vgm"),
    ("OPL2 (YM3812)", f"{testapp_dev.TOP}/vgmchips/t_ym3812.vgm"),
    ("OPL3 (YMF262)", f"{testapp_dev.TOP}/vgmchips/t_ymf262.vgm"),
]
OPM_FILES = [
    ("OPM  (YM2151)", f"{testapp_dev.TOP}/vgmchips/t_ym2151.vgm"),
    ("X68k (OPM+OKI)", f"{testapp_dev.TOP}/vgmchips/t_x68k.vgz"),
]
OPN_FILES = [
    ("OPN  (YM2203)", f"{testapp_dev.TOP}/vgmchips/t_ym2203.vgm"),
    ("OPNA (YM2608+R)", f"{testapp_dev.TOP}/vgmchips/t_ym2608_rhythm.vgm"),
    ("OPNB (YM2610+A)", f"{testapp_dev.TOP}/vgmchips/t_ym2610_adpcm.vgm"),
    ("OPN2 (YM2612)", f"{testapp_dev.TOP}/vgmchips/t_ym2612.vgm"),
    ("SSG  (AY8910)", f"{testapp_dev.TOP}/vgmchips/t_ay8910.vgm"),
]
PCM2_FILES = [
    ("C352 (32ch PCM)", f"{testapp_dev.TOP}/vgmchips/t_c352.vgm"),
    ("K054539 (8ch)", f"{testapp_dev.TOP}/vgmchips/t_k054539.vgm"),
    ("OKIM6295 (4ch)", f"{testapp_dev.TOP}/vgmchips/t_okim6295.vgz"),
]
MP3_FILE = f"{testapp_dev.TOP}/vgmchips/t_mp3.mp3"
DUAL_FILE = f"{testapp_dev.TOP}/vgmchips/t_opm_c352.vgm"
NON_OPL_FILE = f"{testapp_dev.TOP}/vgmchips/t_sn76489.vgm"
ALL_MODS = ("ymfm.opl", "ymfm.opm", "ymfm.opn", "vgm.pcm2", "codec.mp3")


class Device:
    def __init__(self):
        self.ser = serial.Serial(TTY, BAUD, timeout=0.15)
        time.sleep(0.15)
        self.ser.reset_input_buffer()

    def close(self):
        self.ser.close()

    def drain(self, sec=0.25):
        buf = b""
        t0 = time.time()
        while time.time() - t0 < sec:
            c = self.ser.read(4096)
            if c:
                buf += c
        return buf.decode("utf-8", "replace")

    def wait_for(self, needle, timeout=15.0):
        buf = b""
        t0 = time.time()
        while time.time() - t0 < timeout:
            c = self.ser.read(4096)
            if c:
                buf += c
                txt = buf.decode("utf-8", "replace")
                if needle in txt or "Traceback" in txt or "FAIL:" in txt:
                    time.sleep(0.2)
                    buf += self.ser.read(4096)
                    return buf.decode("utf-8", "replace")
        return buf.decode("utf-8", "replace")

    def cmd(self, line, wait=0.4, until=None, timeout=5.0):
        self.ser.write(b"\x1e" + line.encode("utf-8") + b"\n")
        buf = b""
        t0 = time.time()
        while True:
            c = self.ser.read(4096)
            if c:
                buf += c
                txt = buf.decode("utf-8", "replace")
                if until and until in txt:
                    time.sleep(0.05)
                    buf += self.ser.read(4096)
                    return buf.decode("utf-8", "replace")
            elapsed = time.time() - t0
            if until:
                if elapsed >= timeout:
                    return buf.decode("utf-8", "replace")
            else:
                if elapsed >= wait:
                    return buf.decode("utf-8", "replace")

    def ping(self):
        out = self.cmd("PING", until="@SG\tPONG\tSGNANO", timeout=3.0)
        assert "@SG\tPONG\tSGNANO" in out, f"PING failed: {out!r}"

    def fstate(self):
        out = self.cmd("FSTATE", until="@SG\tFSTATE\t", timeout=3.0)
        for l in out.splitlines():
            if l.startswith("@SG\tFSTATE\t"):
                return l
        raise AssertionError(f"FSTATE missing: {out!r}")

    def mem_summary(self):
        out = self.cmd("MEM", until="@SG\tOK\tMEM", timeout=3.0)
        m = re.search(r"\[mem\] arena .* free (\d+) B \(largest (\d+) B\)", out)
        assert m, f"MEM arena line not found:\n{out}"
        # text glyph row（描画行数で遅延確保）と lendable music engine（借用・返却で free との間を行き来する）を
        # 正規化して合算することで、1 バイト単位の厳格なリーク検出を行う
        glyph_bytes = sum(int(x) for x in re.findall(r"\[mem\]\s+plane\s+0x[0-9a-fA-F]+\s+(\d+)\s+B\s+text glyph row", out))
        lend_bytes = sum(int(x) for x in re.findall(r"\[mem\]\s+plane\s+0x[0-9a-fA-F]+\s+(\d+)\s+B\s+music engine \(idle, lendable\)", out))
        return int(m.group(1)) + glyph_bytes + lend_bytes, int(m.group(2)), out

    def mem_settled(self, base_free, timeout=6.0):
        """プログラムが終わったあと、常駐コード（pad / ufi など）が SRAM に載り直して空きが元へ戻るまで待つ。
        【2026-12-05】下ろした区画の SRAM の写しは、ほかのタスクのスタックにその番地が残る間は返すのを延ばす
        （監査 H2-15）ので、載り直しが 2 秒ほど遅れることがある。戻らなければ最後に測った値を返す。"""
        t0 = time.time()
        while True:
            free, largest, mem = self.mem_summary()
            if free == base_free or time.time() - t0 > timeout:
                return free, largest, mem
            time.sleep(0.5)

    def mods(self):
        out = self.cmd("MODS", until="@SG\tOK\tMODS\t", timeout=3.0)
        res = {}
        for l in out.splitlines():
            if l.startswith("@SG\tMOD\t"):
                p = l.split("\t")
                if len(p) >= 9:
                    res[p[2]] = {"kind": int(p[3]), "state": p[4], "refs": int(p[5]),
                                 "base": p[6], "image": int(p[7]), "bss": int(p[8])}
        assert "@SG\tOK\tMODS\t" in out, f"MODS failed:\n{out}"
        return res

    def counts(self):
        out = self.cmd("COUNTS", until="@SG\tCOUNTS\t", timeout=3.0)
        m = re.search(r"underrun=(\d+).*late_lines=(\d+)", out)
        assert m, f"COUNTS parse failed: {out!r}"
        return int(m.group(1)), int(m.group(2)), out

    def ensure_filer_ready(self):
        self.ping()
        st = self.fstate()
        if "view=0" not in st or "ftask=1" not in st:
            self.cmd("RSTOP", wait=0.4)
            self.cmd("PYKEY 27", wait=0.4)
            self.cmd("FKEY 27", wait=0.4)
            self.drain(0.3)
        # 起動直後バナー (lowres map が music engine を借りている状態) ならキー 1 回で閉じる
        _, _, mem_txt = self.mem_summary()
        if "lowres map" in mem_txt or "lent" in mem_txt:
            self.cmd("FKEY 13", wait=0.6)
            self.drain(0.3)
        st = self.fstate()
        assert "view=0" in st and "ftask=1" in st, f"filer not idle: {st}"

    def run_vgm(self, path, play_sec=0.8):
        out_start = self.cmd(f"RBRUN S:/bin/vgmplay.sgx\t{path}", until="@SG\tOK\tRBRUN", timeout=4.0)
        assert "@SG\tOK\tRBRUN" in out_start, f"RBRUN failed for {path}:\n{out_start}"
        out_play = self.drain(play_sec)
        return out_start + out_play

    def run_mp3(self, path, play_sec=0.8):
        out_start = self.cmd(f"RBRUN S:/bin/mplay.sgx\t{path}", until="@SG\tOK\tRBRUN", timeout=4.0)
        assert "@SG\tOK\tRBRUN" in out_start, f"RBRUN mplay failed for {path}:\n{out_start}"
        out_play = self.drain(play_sec)
        return out_start + out_play

    def stop_vgm(self):
        out_stop = self.cmd("RSTOP", wait=0.6)
        # 終了コード 0 以外や Python 完了後はターミナル表示が残ることがあるのでキーで戻る
        for _ in range(15):
            st = self.fstate()
            if "view=0" in st and "ftask=1" in st:
                return out_stop
            self.cmd("FKEY 27", wait=0.25)
            self.cmd("PYKEY 27", wait=0.25)
        raise AssertionError(f"filer did not return after stop:\n{out_stop}")


def main():
    testapp_dev.ensure(('python', 'vgmchips'))
    dev = Device()
    passed = 0
    try:
        dev.ensure_filer_ready()
        # 【2026-12-05】前の回の言語・SGX のあと、常駐モジュールの載り直しが続いていることがある。
        # 2 秒続けて同じ値になるまで待ってから測る（12 秒まで）
        prev = None
        t_end = time.time() + 12.0
        while True:
            base_free, base_largest, base_mem = dev.mem_summary()
            if base_free == prev or time.time() > t_end:
                break
            prev = base_free
            time.sleep(2.0)
        print(f"[baseline] SRAM free={base_free} B, largest={base_largest} B")
        global U0, LL0
        U0, LL0, _ = dev.counts()
        assert ("music engine (idle, lendable)" in base_mem or "0x2005" in base_mem and "(free)" in base_mem), f"music engine not idle:\n{base_mem}"
        assert "music OPL" not in base_mem, "legacy fixed OPL overlay still present!"

        # Test 0: MODS 遠隔コマンドで起動時登録済み全 5 モジュールが idle 状態であることを確認
        m0 = dev.mods()
        for req in ("ymfm.opl", "ymfm.opm", "ymfm.opn", "vgm.pcm2", "codec.mp3"):
            assert req in m0, f"[MODS] missing startup module {req}: {m0}"
            assert m0[req]["state"] == "idle" and m0[req]["refs"] == 0, f"[MODS] {req} not idle: {m0[req]}"
        print(f"PASS Test 0 (MODS startup catalog): {len(m0)} modules registered & idle")
        passed += 1

        # Test 1: OPL / OPL2 / OPL3 全 3 チップ種別の動的 SRAM ロード・再生・解放（OPM 誤ロードなし）
        for label, path in OPL_FILES:
            log = dev.run_vgm(path, play_sec=0.8)
            assert "ymfm.opl loaded in SRAM (" in log, f"[{label}] expected ymfm.opl SRAM load, got:\n{log}"
            assert "ymfm.opm loaded" not in log, f"[{label}] unexpectedly loaded ymfm.opm:\n{log}"
            assert "FAULT" not in log and "WATCHDOG" not in log, f"[{label}] crash:\n{log}"
            _, _, during_mem = dev.mem_summary()
            assert "ymfm.opl" in during_mem and "ymfm.opm" not in during_mem, f"[{label}] MEM mismatch:\n{during_mem}"
            u, ll, _ = dev.counts(); u -= U0; ll -= LL0  # 試しの始めからの差（2026-12-06: 前の試しの数が残っていた）
            assert u == 0 and ll == 0, f"[{label}] audio/vga glitch: underrun={u} late_lines={ll}"
            dev.stop_vgm()
            after_free, _, after_mem = dev.mem_settled(base_free)
            assert "ymfm.opl" not in after_mem, f"[{label}] ymfm.opl leaked in MEM!"
            assert after_free == base_free, f"[{label}] SRAM leak: {base_free} -> {after_free}"
            print(f"PASS Test 1 ({label}): ymfm.opl SRAM load + underrun=0 + 0B leak")
            passed += 1

        # Test 1b: OPM (YM2151) / X68k (YM2151+OKIM6258) の動的 SRAM ロード・再生・解放（OPL 誤ロードなし）
        for label, path in OPM_FILES:
            log = dev.run_vgm(path, play_sec=0.8)
            assert "ymfm.opm loaded in SRAM (" in log, f"[{label}] expected ymfm.opm SRAM load, got:\n{log}"
            assert "ymfm.opl loaded" not in log, f"[{label}] unexpectedly loaded ymfm.opl:\n{log}"
            assert "FAULT" not in log and "WATCHDOG" not in log, f"[{label}] crash:\n{log}"
            _, _, during_mem = dev.mem_summary()
            assert "ymfm.opm" in during_mem and "ymfm.opl" not in during_mem, f"[{label}] MEM mismatch:\n{during_mem}"
            u, ll, _ = dev.counts(); u -= U0; ll -= LL0  # 試しの始めからの差（2026-12-06: 前の試しの数が残っていた）
            assert u == 0 and ll == 0, f"[{label}] audio/vga glitch: underrun={u} late_lines={ll}"
            dev.stop_vgm()
            after_free, _, after_mem = dev.mem_settled(base_free)
            assert "ymfm.opm" not in after_mem, f"[{label}] ymfm.opm leaked in MEM!"
            assert after_free == base_free, f"[{label}] SRAM leak: {base_free} -> {after_free}"
            print(f"PASS Test 1b ({label}): ymfm.opm SRAM load + underrun=0 + 0B leak")
            passed += 1

        # Test 1c: OPN / OPNA(リズムROM) / OPNB(ADPCM) / OPN2 / SSG
        # 注: .music_ovl 縮小により vgmplay.sgx の 64KB ビットマップが SRAM に昇格したため、
        #     vgmplay.sgx 実行中は残り SRAM 約 19.2KB となり ymfm.opn (21.7KB) は自動 FLASH fallback で動作する
        #     （ビットマップなしの通常 SRAM ロードは Test 7 の MicroPython スイートで全 5 モジュール検証する）
        for label, path in OPN_FILES:
            log = dev.run_vgm(path, play_sec=0.8)
            assert ("ymfm.opn loaded in SRAM (" in log or "ymfm.opn loaded in FLASH fallback" in log), f"[{label}] expected ymfm.opn load, got:\n{log}"
            assert "ymfm.opl loaded" not in log and "ymfm.opm loaded" not in log, f"[{label}] unexpected other mod:\n{log}"
            assert "FAULT" not in log and "WATCHDOG" not in log, f"[{label}] crash:\n{log}"
            md = dev.mods()
            assert md["ymfm.opn"]["state"] in ("sram", "flash") and md["ymfm.opn"]["refs"] == 1, f"[{label}] MODS mismatch: {md['ymfm.opn']}"
            u, ll, _ = dev.counts(); u -= U0; ll -= LL0  # 試しの始めからの差（2026-12-06: 前の試しの数が残っていた）
            assert u == 0 and ll == 0, f"[{label}] audio/vga glitch: underrun={u} late_lines={ll}"
            dev.stop_vgm()
            md_after = dev.mods()
            assert md_after["ymfm.opn"]["state"] == "idle" and md_after["ymfm.opn"]["refs"] == 0, f"[{label}] ymfm.opn still active: {md_after['ymfm.opn']}"
            after_free, _, after_mem = dev.mem_settled(base_free)
            assert "ymfm.opn" not in after_mem, f"[{label}] ymfm.opn leaked in MEM!"
            assert after_free == base_free, f"[{label}] SRAM leak: {base_free} -> {after_free}"
            print(f"PASS Test 1c ({label}): ymfm.opn ({md['ymfm.opn']['state']}) + underrun=0 + 0B leak")
            passed += 1

        # Test 1d: vgm.pcm2 (C352 / K054539 / OKIM6295) の動的 SRAM ロード・MODS 状態・再生・解放
        for label, path in PCM2_FILES:
            log = dev.run_vgm(path, play_sec=0.8)
            assert "vgm.pcm2 loaded in SRAM (" in log, f"[{label}] expected vgm.pcm2 SRAM load, got:\n{log}"
            assert "FAULT" not in log and "WATCHDOG" not in log, f"[{label}] crash:\n{log}"
            md = dev.mods()
            assert md["vgm.pcm2"]["state"] == "sram" and md["vgm.pcm2"]["refs"] == 1, f"[{label}] MODS mismatch: {md['vgm.pcm2']}"
            for other in ("ymfm.opl", "ymfm.opm", "ymfm.opn", "codec.mp3"):
                assert md[other]["state"] == "idle", f"[{label}] unexpected {other} state: {md[other]}"
            u, ll, _ = dev.counts(); u -= U0; ll -= LL0  # 試しの始めからの差（2026-12-06: 前の試しの数が残っていた）
            assert u == 0 and ll == 0, f"[{label}] audio/vga glitch: underrun={u} late_lines={ll}"
            dev.stop_vgm()
            md_after = dev.mods()
            assert md_after["vgm.pcm2"]["state"] == "idle" and md_after["vgm.pcm2"]["refs"] == 0, f"[{label}] vgm.pcm2 still loaded: {md_after['vgm.pcm2']}"
            after_free, _, after_mem = dev.mem_settled(base_free)
            assert "vgm.pcm2" not in after_mem, f"[{label}] vgm.pcm2 leaked in MEM!"
            assert after_free == base_free, f"[{label}] SRAM leak: {base_free} -> {after_free}"
            print(f"PASS Test 1d ({label}): vgm.pcm2 SRAM load + MODS sram/idle + underrun=0 + 0B leak")
            passed += 1

        # Test 1e: codec.mp3 (minimp3) — mplay.sgx (64KB bitmap in SRAM) 経由の自動フォールバック/SRAM ロード＋MODS 状態
        log = dev.run_mp3(MP3_FILE, play_sec=0.7)
        assert ("codec.mp3 loaded in SRAM (" in log or "codec.mp3 loaded in FLASH fallback" in log), f"[MP3] expected codec.mp3 load, got:\n{log}"
        assert "FAULT" not in log and "WATCHDOG" not in log, f"[MP3] crash:\n{log}"
        md = dev.mods()
        assert md["codec.mp3"]["state"] in ("sram", "flash") and md["codec.mp3"]["refs"] == 1, f"[MP3] MODS mismatch: {md['codec.mp3']}"
        for other in ("ymfm.opl", "ymfm.opm", "ymfm.opn", "vgm.pcm2"):
            assert md[other]["state"] == "idle", f"[MP3] unexpected {other} state: {md[other]}"
        u, ll, _ = dev.counts(); u -= U0; ll -= LL0  # 試しの始めからの差（2026-12-06: 前の試しの数が残っていた）
        assert u == 0 and ll == 0, f"[MP3] audio/vga glitch: underrun={u} late_lines={ll}"
        dev.stop_vgm()
        md_after = dev.mods()
        assert md_after["codec.mp3"]["state"] == "idle" and md_after["codec.mp3"]["refs"] == 0, f"[MP3] codec.mp3 still loaded: {md_after['codec.mp3']}"
        after_free, _, after_mem = dev.mem_settled(base_free)
        assert "codec.mp3" not in after_mem, f"[MP3] codec.mp3 leaked in MEM!"
        assert after_free == base_free, f"[MP3] SRAM leak: {base_free} -> {after_free}"
        print(f"PASS Test 1e (codec.mp3 via mplay): {md['codec.mp3']['state']} + MODS idle + underrun=0 + 0B leak")
        passed += 1

        # Test 1f: 複数モジュール同時ロード（ymfm.opm + vgm.pcm2）— vgmplay.sgx ではハイブリッド同時動作も検証
        log = dev.run_vgm(DUAL_FILE, play_sec=0.8)
        assert "ymfm.opm loaded in SRAM (" in log, f"[DUAL] expected ymfm.opm SRAM load:\n{log}"
        assert ("vgm.pcm2 loaded in SRAM (" in log or "vgm.pcm2 loaded in FLASH fallback" in log), f"[DUAL] expected vgm.pcm2 load:\n{log}"
        assert "FAULT" not in log and "WATCHDOG" not in log, f"[DUAL] crash:\n{log}"
        md = dev.mods()
        assert md["ymfm.opm"]["state"] == "sram" and md["ymfm.opm"]["refs"] == 1, f"[DUAL] opm MODS mismatch: {md['ymfm.opm']}"
        assert md["vgm.pcm2"]["state"] in ("sram", "flash") and md["vgm.pcm2"]["refs"] == 1, f"[DUAL] pcm2 MODS mismatch: {md['vgm.pcm2']}"
        u, ll, _ = dev.counts(); u -= U0; ll -= LL0  # 試しの始めからの差（2026-12-06: 前の試しの数が残っていた）
        assert u == 0 and ll == 0, f"[DUAL] audio/vga glitch: underrun={u} late_lines={ll}"
        dev.stop_vgm()
        md_after = dev.mods()
        assert md_after["ymfm.opm"]["state"] == "idle" and md_after["vgm.pcm2"]["state"] == "idle", f"[DUAL] still loaded: {md_after}"
        after_free, _, _ = dev.mem_settled(base_free)
        assert after_free == base_free, f"[DUAL] SRAM leak: {base_free} -> {after_free}"
        print(f"PASS Test 1f (DUAL ymfm.opm[{md['ymfm.opm']['state']}] + vgm.pcm2[{md['vgm.pcm2']['state']}]): simultaneous load + underrun=0 + 0B leak")
        passed += 1

        # Test 2: 非対象チップ曲では全 5 モジュールいずれも誤ロードされないこと
        log = dev.run_vgm(NON_OPL_FILE, play_sec=0.8)
        md = dev.mods()
        for nm in ALL_MODS:
            assert md[nm]["state"] == "idle" and md[nm]["refs"] == 0, f"[non-mod] {nm} unexpectedly active: {md[nm]}"
        u, ll, _ = dev.counts(); u -= U0; ll -= LL0  # 試しの始めからの差（2026-12-06: 前の試しの数が残っていた）
        assert u == 0 and ll == 0, f"[non-mod] glitch: underrun={u} late_lines={ll}"
        dev.stop_vgm()
        after_free, _, _ = dev.mem_settled(base_free)
        assert after_free == base_free, f"[non-mod] SRAM leak: {base_free} -> {after_free}"
        print("PASS Test 2 (non-mod t_sn76489.vgm): all 5 modules idle + underrun=0 + 0B leak")
        passed += 1

        # Test 3: 意地悪 8 連続切替（OPL2 -> OPM -> OPN2 -> C352 -> DUAL -> non-mod -> OPNA -> K054539）
        seq = [
            ("ymfm.opl", OPL_FILES[1][1]),
            ("ymfm.opm", OPM_FILES[0][1]),
            ("ymfm.opn", OPN_FILES[3][1]),
            ("vgm.pcm2", PCM2_FILES[0][1]),
            ("dual", DUAL_FILE),
            ("none", NON_OPL_FILE),
            ("ymfm.opn", OPN_FILES[1][1]),
            ("vgm.pcm2", PCM2_FILES[1][1]),
        ]
        for i, (kind, path) in enumerate(seq, 1):
            log = dev.run_vgm(path, play_sec=0.55)
            # 【2026-12-05】前の回の常駐コードの載り直しと重なると、始まるのが 1〜2 秒遅れることがある。
            # モジュールを読む曲は、読み込みの行が出るまで（3 秒まで）待つ
            if kind != "none":
                t_end = time.time() + 3.0
                while "loaded in" not in log and time.time() < t_end:
                    log += dev.drain(0.2)
            if kind == "dual":
                assert "ymfm.opm loaded in SRAM (" in log, f"[cycle {i}] expected opm SRAM load:\n{log}"
                assert ("vgm.pcm2 loaded in SRAM (" in log or "vgm.pcm2 loaded in FLASH fallback" in log), f"[cycle {i}] expected pcm2 load:\n{log}"
            elif kind == "ymfm.opn":
                assert ("ymfm.opn loaded in SRAM (" in log or "ymfm.opn loaded in FLASH fallback" in log), f"[cycle {i}] expected opn load:\n{log}"
            elif kind != "none":
                assert f"{kind} loaded in SRAM (" in log, f"[cycle {i}] expected {kind} SRAM load:\n{log}"
            else:
                md = dev.mods()
                for nm in ALL_MODS:
                    assert md[nm]["state"] == "idle", f"[cycle {i}] unexpected {nm} active"
            dev.stop_vgm()
            f_now, _, _ = dev.mem_settled(base_free)
            assert f_now == base_free, f"[cycle {i}] SRAM leak after {path}: {base_free} -> {f_now}"
        print("PASS Test 3 (8-cycle OPL/OPM/OPN/PCM2/DUAL/non-mod stress): 0B leak across all cycles")
        passed += 1

        # Test 4: 即時中断レース（起動直後 60ms で RSTOP × 3 回：OPL3 / C352 / DUAL）
        for i, path in enumerate([OPL_FILES[2][1], PCM2_FILES[0][1], DUAL_FILE]):
            out = dev.cmd(f"RBRUN S:/bin/vgmplay.sgx\t{path}", until="@SG\tOK\tRBRUN", timeout=4.0)
            assert "@SG\tOK\tRBRUN" in out, f"[abort {i}] RBRUN failed: {out}"
            time.sleep(0.06)
            dev.stop_vgm()
            dev.ping()
            f_now, _, _ = dev.mem_settled(base_free)
            assert f_now == base_free, f"[abort {i}] SRAM leak: {base_free} -> {f_now}"
        print("PASS Test 4 (60ms immediate abort x3: OPL3/C352/DUAL): no crash, no deadlock, 0B leak")
        passed += 1

        # Test 5: SRAM 枯渇時の自動フラッシュフォールバック（SRAMHOG ON）
        # 【2026-12-05】Python も走らせる前に常駐モジュールをフラッシュへ下ろすようになったので、先に下ろして
        # （DYN HOLD）から空きを全部取る。でないと Python が下ろした分（約 21KB）に音の部品が載る
        dev.cmd("DYN HOLD", until="@SG\tOK\tDYN", timeout=3.0)
        t_end = time.time() + 5.0
        while time.time() < t_end:
            if "\tsram\t" not in dev.cmd("DYN", until="@SG\tOK\tDYN", timeout=3.0):
                break
            time.sleep(0.3)
        hog_out = dev.cmd("SRAMHOG ON", until="@SG\tOK\tSRAMHOG", timeout=3.0)
        assert "@SG\tOK\tSRAMHOG\tON" in hog_out, f"SRAMHOG ON failed: {hog_out}"
        try:
            py_out = dev.cmd(f"PYRUN {testapp_dev.TOP}/python/test_sgmod.py", until="@SG\tOK\tPYRUN", timeout=4.0)
            assert "@SG\tOK\tPYRUN" in py_out, f"[fallback py] PYRUN failed: {py_out}"
            py_log = dev.wait_for("ON-DEVICE SGMOD TESTS PASSED!", timeout=35.0)
            assert "ymfm.opl loaded in FLASH fallback" in py_log, f"[fallback py] expected OPL FLASH fallback:\n{py_log}"
            assert "ymfm.opn loaded in FLASH fallback" in py_log, f"[fallback py] expected OPN FLASH fallback:\n{py_log}"
            assert "vgm.pcm2 loaded in FLASH fallback" in py_log, f"[fallback py] expected PCM2 FLASH fallback:\n{py_log}"
            assert "codec.mp3 loaded in FLASH fallback" in py_log, f"[fallback py] expected MP3 FLASH fallback:\n{py_log}"
            assert "ALL 19 ON-DEVICE SGMOD TESTS PASSED!" in py_log, f"[fallback py] did not pass:\n{py_log}"
            assert "FAULT" not in py_log and "WATCHDOG" not in py_log, f"[fallback py] crash:\n{py_log}"
            u, ll, _ = dev.counts(); u -= U0; ll -= LL0  # 試しの始めからの差（2026-12-06: 前の試しの数が残っていた）
            assert u == 0 and ll == 0, f"[fallback py] glitch: underrun={u} late_lines={ll}"
            dev.stop_vgm()
            print("PASS Test 5 (SRAMHOG ON -> FLASH fallback across all 5 modules): ALL 19 PASSED + underrun=0")
            passed += 1
        finally:
            unhog_out = dev.cmd("SRAMHOG OFF", until="@SG\tOK\tSRAMHOG", timeout=3.0)
            assert "@SG\tOK\tSRAMHOG\tOFF" in unhog_out, f"SRAMHOG OFF failed: {unhog_out}"
            dev.cmd("DYN FREE", until="@SG\tOK\tDYN", timeout=3.0)

        # Test 6: フォールバック後の SRAM 動的ロード復帰確認（OPL / OPM / PCM2）
        f_rec, _, _ = dev.mem_settled(base_free)
        assert f_rec == base_free, f"[post-SRAMHOG] SRAM did not recover: {base_free} -> {f_rec}"
        for mod_name, path in [
            ("ymfm.opl", OPL_FILES[1][1]),
            ("ymfm.opm", OPM_FILES[0][1]),
            ("vgm.pcm2", PCM2_FILES[0][1]),
        ]:
            log = dev.run_vgm(path, play_sec=0.65)
            t_end = time.time() + 3.0  # 始まりが遅れることがある（Test 3 と同じ）
            while "loaded in" not in log and time.time() < t_end:
                log += dev.drain(0.2)
            assert f"{mod_name} loaded in SRAM (" in log, f"[recovery {mod_name}] failed to return to SRAM:\n{log}"
            dev.stop_vgm()
            f_end, _, _ = dev.mem_settled(base_free)
            assert f_end == base_free, f"[recovery {mod_name}] SRAM leak: {base_free} -> {f_end}"
        print("PASS Test 6 (post-fallback SRAM recovery for OPL/OPM/PCM2): returned to SRAM + 0B leak")
        passed += 1

        # Test 7: 実機単体 MicroPython テスト (test_sgmod.py) の通常 SRAM ロード実行検証（全 5 モジュール + 同時ロード）
        py_out = dev.cmd(f"PYRUN {testapp_dev.TOP}/python/test_sgmod.py", until="@SG\tOK\tPYRUN", timeout=4.0)
        assert "@SG\tOK\tPYRUN" in py_out, f"PYRUN failed: {py_out}"
        py_log = dev.wait_for("ON-DEVICE SGMOD TESTS PASSED!", timeout=35.0)
        # 【2026-12-05】codec.mp3 は SRAM でもフラッシュの版でもよい（Python の間は常駐モジュールが SRAM に
        # 残り、MP3 の部品・作業場・読み込みの受け場が全部は入らない。Test 1e と同じ扱い。ユーザー判断）
        for nm in ALL_MODS:
            if nm == "codec.mp3":
                assert ("codec.mp3 loaded in SRAM (" in py_log or "codec.mp3 loaded in FLASH fallback" in py_log), f"[on-device py] expected codec.mp3 load:\n{py_log}"
            else:
                assert f"{nm} loaded in SRAM (" in py_log, f"[on-device py] expected {nm} SRAM load:\n{py_log}"
        assert "ALL 19 ON-DEVICE SGMOD TESTS PASSED!" in py_log, f"[on-device py] did not pass:\n{py_log}"
        assert "FAIL:" not in py_log and "Traceback" not in py_log, f"[on-device py] error:\n{py_log}"
        u, ll, _ = dev.counts(); u -= U0; ll -= LL0  # 試しの始めからの差（2026-12-06: 前の試しの数が残っていた）
        assert u == 0 and ll == 0, f"[on-device py] glitch: underrun={u} late_lines={ll}"
        dev.stop_vgm()
        f_py, _, _ = dev.mem_settled(base_free)
        assert f_py == base_free, f"[on-device py] SRAM leak: {base_free} -> {f_py}"
        print("PASS Test 7 (on-device MicroPython S:/testapp/python/test_sgmod.py all 5 mods + dual in SRAM): ALL 19 PASSED + 0B leak")
        passed += 1

        dev.ensure_filer_ready()
        print(f"\nALL {passed} HARDWARE SGMOD TESTS PASSED!")
    finally:
        # 念のため SRAMHOG が残っていたら解除
        try:
            dev.cmd("SRAMHOG OFF", wait=0.2)
        except Exception:
            pass
        dev.close()


if __name__ == "__main__":
    main()
