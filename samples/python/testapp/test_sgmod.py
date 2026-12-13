# Dynamic SRAM loadable drivers (all 5: ymfm.opl/opm/opn + vgm.pcm2 + codec.mp3) on-device test suite (MicroPython)
# Run on sgnano directly (filer or sgsh): python S:/testapp/python/test_sgmod.py
# (extract python.7z and vgmchips.7z in S:/testapp first)
import time

MUS = M.Music

OPL_TRACKS = [
    ("OPL  (YM3526)", "S:/testapp/vgmchips/t_ym3526.vgm"),
    ("OPL2 (YM3812)", "S:/testapp/vgmchips/t_ym3812.vgm"),
    ("OPL3 (YMF262)", "S:/testapp/vgmchips/t_ymf262.vgm"),
]
OPM_TRACKS = [
    ("OPM  (YM2151)", "S:/testapp/vgmchips/t_ym2151.vgm"),
    ("X68k (OPM+OKI)", "S:/testapp/vgmchips/t_x68k.vgz"),
]
OPN_TRACKS = [
    ("OPN  (YM2203)", "S:/testapp/vgmchips/t_ym2203.vgm"),
    ("OPNA (YM2608+R)", "S:/testapp/vgmchips/t_ym2608_rhythm.vgm"),
    ("OPNB (YM2610+A)", "S:/testapp/vgmchips/t_ym2610_adpcm.vgm"),
    ("OPN2 (YM2612)", "S:/testapp/vgmchips/t_ym2612.vgm"),
    ("SSG  (AY8910)", "S:/testapp/vgmchips/t_ay8910.vgm"),
]
PCM2_TRACKS = [
    ("C352 (32ch PCM)", "S:/testapp/vgmchips/t_c352.vgm"),
    ("K054539 (8ch)", "S:/testapp/vgmchips/t_k054539.vgm"),
    ("OKIM6295 (4ch)", "S:/testapp/vgmchips/t_okim6295.vgz"),
]
MP3_TRACK = ("MP3  (minimp3)", "S:/testapp/vgmchips/t_mp3.mp3")
DUAL_TRACK = ("DUAL (OPM+C352)", "S:/testapp/vgmchips/t_opm_c352.vgm")
NON_MOD = "S:/testapp/vgmchips/t_sn76489.vgm"


def check(cond, msg):
    if not cond:
        print("FAIL:", msg)
        raise AssertionError(msg)


def play_and_stop(label, path, play_ms):
    check(File.exist(path), "missing file: " + path)
    ok = MUS.play(path, False)
    check(ok, label + ": Music.play returned False")
    time.sleep_ms(play_ms)
    check(MUS.playing() or play_ms < 80, label + ": did not start")
    ur = MUS.underruns()
    MUS.stop()
    time.sleep_ms(50)
    check(not MUS.playing(), label + ": still playing after stop")
    return ur


def main():
    print("=== Dynamic SRAM driver test (all 5 modules) ===")
    passed = 0
    total_ur = 0

    # 1. OPL family
    for label, path in OPL_TRACKS:
        ur = play_and_stop(label, path, 320)
        total_ur += ur
        print("PASS 1: %s (underruns=%d)" % (label, ur))
        passed += 1

    # 2. OPM family
    for label, path in OPM_TRACKS:
        ur = play_and_stop(label, path, 320)
        total_ur += ur
        print("PASS 2: %s (underruns=%d)" % (label, ur))
        passed += 1

    # 3. OPN / OPNA / OPNB / OPN2 / SSG family
    for label, path in OPN_TRACKS:
        ur = play_and_stop(label, path, 320)
        total_ur += ur
        print("PASS 3: %s (underruns=%d)" % (label, ur))
        passed += 1

    # 4. vgm.pcm2 family (C352 / K054539 / OKIM6295)
    for label, path in PCM2_TRACKS:
        ur = play_and_stop(label, path, 320)
        total_ur += ur
        print("PASS 4: %s (underruns=%d)" % (label, ur))
        passed += 1

    # 5. codec.mp3 (minimp3, looped + pause/resume)
    check(File.exist(MP3_TRACK[1]), "missing file: " + MP3_TRACK[1])
    check(MUS.play(MP3_TRACK[1], True), "MP3 play failed")
    time.sleep_ms(320)
    check(MUS.playing(), "MP3 did not start")
    MUS.pause(True)
    time.sleep_ms(80)
    check(MUS.paused(), "MP3 not paused")
    MUS.pause(False)
    time.sleep_ms(220)
    check(not MUS.paused() and MUS.playing(), "MP3 resume failed")
    ur = MUS.underruns()
    total_ur += ur
    MUS.stop()
    time.sleep_ms(50)
    check(not MUS.playing(), "MP3 still playing after stop")
    print("PASS 5: %s (underruns=%d)" % (MP3_TRACK[0], ur))
    passed += 1

    # 6. Dual-module simultaneous load (ymfm.opm + vgm.pcm2)
    ur = play_and_stop(DUAL_TRACK[0], DUAL_TRACK[1], 320)
    total_ur += ur
    print("PASS 6: %s (underruns=%d)" % (DUAL_TRACK[0], ur))
    passed += 1

    # 7. Non-mod track (SN76489: must not load any dynamic module)
    ur = play_and_stop("non-mod", NON_MOD, 280)
    total_ur += ur
    print("PASS 7: non-mod (t_sn76489.vgm, underruns=%d)" % ur)
    passed += 1

    # 8. Pause / resume across FM + PCM2 drivers (OPL3 / OPM / OPNA / C352)
    for label, path in [OPL_TRACKS[2], OPM_TRACKS[0], OPN_TRACKS[1], PCM2_TRACKS[0]]:
        check(MUS.play(path, True), "pause test play failed: " + label)
        time.sleep_ms(160)
        check(MUS.playing(), "pause test: not playing")
        MUS.pause(True)
        time.sleep_ms(90)
        check(MUS.paused(), "pause test: not paused")
        MUS.pause(False)
        time.sleep_ms(160)
        check(not MUS.paused() and MUS.playing(), "pause test: resume failed")
        total_ur += MUS.underruns()
        MUS.stop()
        time.sleep_ms(50)
    print("PASS 8: OPL3 / OPM / OPNA / C352 pause/resume/stop")
    passed += 1

    # 9. Direct back-to-back switching across all 5 modules + non-mod
    seq = [
        OPL_TRACKS[1], OPM_TRACKS[0], OPN_TRACKS[3], PCM2_TRACKS[0],
        MP3_TRACK, DUAL_TRACK, ("non-mod", NON_MOD), PCM2_TRACKS[1],
    ]
    for label, path in seq:
        check(MUS.play(path, True), "switch stress play failed: " + label)
        time.sleep_ms(160)
    MUS.stop()
    time.sleep_ms(50)
    check(not MUS.playing(), "switch stress: still playing")
    print("PASS 9: 8-track all-5-modules + non-mod direct switch")
    passed += 1

    # 10. Immediate abort race (30ms x6 rotating all 5 modules)
    abort_seq = [OPL_TRACKS[0], OPM_TRACKS[0], OPN_TRACKS[2], PCM2_TRACKS[0], MP3_TRACK, DUAL_TRACK]
    for label, path in abort_seq:
        check(MUS.play(path, True), "abort race play failed: " + label)
        time.sleep_ms(30)
        MUS.stop()
        time.sleep_ms(25)
    check(not MUS.playing(), "abort race: still playing")
    print("PASS 10: 30ms immediate abort x6 (all 5 modules)")
    passed += 1

    print("ALL %d ON-DEVICE SGMOD TESTS PASSED! (total_underruns=%d)" % (passed, total_ur))


try:
    main()
finally:
    MUS.stop()
