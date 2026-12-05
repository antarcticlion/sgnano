10 REM TrueType の見本（2026-12-02、ユーザー指示）。apps/ttfdemo（SGX）・
20 REM samples/ruby/ttfdemo.rb・samples/python/ttfdemo.py と同じ絵。8 ページ。
25 REM デモの間はテキスト面を隠す（起動バナーがタイトルに重なるため）。ESC の案内は下部の TTF。
30 Machine.Mode = 4: Machine.TextVisible = 0
40 GOSUB 1000: K = Machine.WaitKey: IF K = 27 THEN 90
45 GOSUB 2000: K = Machine.WaitKey: IF K = 27 THEN 90
47 Machine.Mode = 2
50 GOSUB 3000: K = Machine.WaitKey: IF K = 27 THEN 90
55 GOSUB 4000: K = Machine.WaitKey: IF K = 27 THEN 90
57 GOSUB 5000: K = Machine.WaitKey: IF K = 27 THEN 90
59 GOSUB 6000: K = Machine.WaitKey: IF K = 27 THEN 90
61 GOSUB 7000: K = Machine.WaitKey: IF K = 27 THEN 90
63 GOSUB 8000: K = Machine.WaitKey: IF K = 27 THEN 90
90 Machine.TextVisible = -1: Machine.Mode = 1: END

1000 REM ---- 1. installed fonts ----
1010 T$ = "1. installed fonts (TrueType)": GOSUB 9000
1020 F$ = "ipag.ttf": L$ = "IPA Gothic": S$ = "日本語 あア漢 Ag": Y = 44: GOSUB 1500
1030 F$ = "ipam.ttf": L$ = "IPA Mincho": S$ = "日本語 あア漢 Ag": Y = 81: GOSUB 1500
1040 F$ = "ipagp.ttf": L$ = "IPA Gothic P": S$ = "日本語 あア漢 Ag": Y = 118: GOSUB 1500
1050 F$ = "ipamp.ttf": L$ = "IPA Mincho P": S$ = "日本語 あア漢 Ag": Y = 155: GOSUB 1500
1060 F$ = "ipaexg.ttf": L$ = "IPAex Gothic": S$ = "日本語 あア漢 Ag": Y = 192: GOSUB 1500
1070 F$ = "ipaexm.ttf": L$ = "IPAex Mincho": S$ = "日本語 あア漢 Ag": Y = 229: GOSUB 1500
1080 F$ = "ipamjm.ttf": L$ = "IPAmj Mincho": S$ = "侮 高 齋 あ": Y = 266: GOSUB 1500
1090 F$ = "NotoSansJP-Regular.ttf": L$ = "Noto Sans JP": S$ = "日本語 あア漢 Ag": Y = 303: GOSUB 1500
1100 F$ = "NotoSansJP-Bold.ttf": L$ = "Noto Sans JP Bold": S$ = "日本語 あア漢 Ag": Y = 340: GOSUB 1500
1110 F$ = "NotoSansMono-Regular.ttf": L$ = "Noto Sans Mono": S$ = "Ag 123 []{}": Y = 377: GOSUB 1500
1115 Machine.Brush Machine.FbRgb(31, 31, 31): Machine.Pen Machine.FbRgb(31, 31, 31), 1: Machine.Rectangle 8, 408, 308, 430
1120 RETURN

1500 REM ---- one row (label also in the TTF) ----
1505 Machine.Brush Machine.FbRgb(31, 31, 31): Machine.Pen Machine.FbRgb(31, 31, 31), 1: Machine.Rectangle 8, 408, 308, 430
1506 Machine.Font Machine.FONT_ROM, 14: Machine.FbTextColor Machine.FbRgb(12, 12, 12): Machine.Bk Machine.BK_TRANSPARENT: Machine.TextOut 12, 412, "loading " + F$ + " ..."
1510 R = Machine.FontFile(F$, 14)
1520 IF R <> 0 THEN 1570
1530 Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 12, Y + 6, L$
1540 R = Machine.FontFile(F$, 24): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 176, Y, S$
1560 RETURN
1570 Machine.Font Machine.FONT_ROM, 14: Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 12, Y + 6, L$
1580 Machine.Font Machine.FONT_ROM, 14: Machine.FbTextColor Machine.FbRgb(18, 0, 0): Machine.TextOut 176, Y + 4, "(not installed)"
1590 RETURN

2000 REM ---- 2. sizes, styles and IVS ----
2010 T$ = "2. sizes, styles and IVS": GOSUB 9000
2020 F$ = "ipamjm.ttf": R = Machine.FontFile(F$, 16): IF R = 0 THEN 2100
2030 F$ = "NotoSansJP-Regular.ttf": R = Machine.FontFile(F$, 16): IF R = 0 THEN 2100
2040 F$ = "ipag.ttf": R = Machine.FontFile(F$, 16): IF R = 0 THEN 2100
2050 F$ = "ipaexg.ttf": R = Machine.FontFile(F$, 16): IF R = 0 THEN 2100
2060 Machine.Font Machine.FONT_ROM, 20: Machine.FbTextColor Machine.FbRgb(31, 20, 20)
2070 Machine.TextOut 20, 60, "No TrueType font is installed."
2080 Machine.TextOut 20, 90, "Install one from the filer menu."
2090 RETURN

2100 R = Machine.FontFile(F$, 14): Machine.FbTextColor Machine.FbRgb(12, 12, 12): Machine.TextOut 560, 49, "16 px"
2110 R = Machine.FontFile(F$, 16): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 16, 44, "日本語 Ag 123"
2120 R = Machine.FontFile(F$, 14): Machine.FbTextColor Machine.FbRgb(12, 12, 12): Machine.TextOut 560, 78, "24 px"
2130 R = Machine.FontFile(F$, 24): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 16, 70, "日本語 Ag 123"
2140 R = Machine.FontFile(F$, 14): Machine.FbTextColor Machine.FbRgb(12, 12, 12): Machine.TextOut 560, 114, "32 px"
2150 R = Machine.FontFile(F$, 32): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 16, 104, "日本語 Ag 123"
2160 R = Machine.FontFile(F$, 14): Machine.FbTextColor Machine.FbRgb(12, 12, 12): Machine.TextOut 560, 162, "48 px"
2170 R = Machine.FontFile(F$, 48): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 16, 146, "日本語 Ag 123"

2200 R = Machine.FontFile(F$, 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 12, 250, "bold"
2210 R = Machine.FontFile(F$, 28, Machine.FW_BOLD): Machine.FbTextColor Machine.FbRgb(12, 8, 0): Machine.TextOut 90, 250, "日本語 Ag"
2220 R = Machine.FontFile(F$, 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 12, 284, "italic"
2230 R = Machine.FontFile(F$, 28, Machine.FW_NORMAL, Machine.FF_ITALIC): Machine.FbTextColor Machine.FbRgb(0, 10, 12): Machine.TextOut 90, 284, "日本語 Ag"
2240 R = Machine.FontFile(F$, 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 12, 318, "underline"
2250 R = Machine.FontFile(F$, 28, Machine.FW_NORMAL, Machine.FF_UNDERLINE): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 120, 318, "日本語 Ag"

2300 R = Machine.FontFile(F$, 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 12, 356, "IVS: 侮 (U+4FAE)  /  侮 + U+FE00"
2310 R = Machine.FontFile("ipamjm.ttf", 56)
2320 IF R <> 0 THEN 2370
2330 Machine.FbTextColor Machine.FbRgb(12, 8, 0)
2340 Machine.TextOut 40, 378, "侮"
2350 Machine.TextOut 220, 378, "侮︀"
2370 RETURN

3000 REM ---- 3. anti-aliasing and IVS (40 px) ----
3010 T$ = "3. anti-aliasing and IVS (40 px)": GOSUB 9000: Machine.AA 1
3020 R = Machine.FontFile("ipamjm.ttf", 40)
3030 IF R = 0 THEN 3100
3040 Machine.Font Machine.FONT_ROM, 20: Machine.FbTextColor Machine.FbRgb(31, 20, 20)
3050 Machine.TextOut 20, 60, "Install IPAmj Mincho (ipamjm.ttf)."
3060 RETURN
3100 DIM V$(5), S$(5)
3110 L$ = "斎 U+658E": N = 2: Y = 44
3112 V$(0) = "斎": V$(1) = "斎󠄂"
3114 S$(0) = "base": S$(1) = "E0102"
3116 GOSUB 3600
3118 L$ = "藤 U+85E4": N = 5: Y = 99
3120 V$(0) = "藤": V$(1) = "藤󠄃": V$(2) = "藤󠄄": V$(3) = "藤󠄅": V$(4) = "藤󠄆"
3122 S$(0) = "base": S$(1) = "E0103": S$(2) = "E0104": S$(3) = "E0105": S$(4) = "E0106"
3124 GOSUB 3600
3126 L$ = "渡 U+6E21": N = 1: Y = 154
3128 V$(0) = "渡"
3130 S$(0) = "base"
3132 GOSUB 3600
3134 L$ = "辺 U+8FBA": N = 2: Y = 209
3136 V$(0) = "辺": V$(1) = "辺󠄂"
3138 S$(0) = "base": S$(1) = "E0102"
3140 GOSUB 3600
3142 L$ = "齋 U+9F4B": N = 5: Y = 264
3144 V$(0) = "齋": V$(1) = "齋󠄃": V$(2) = "齋󠄄": V$(3) = "齋󠄅": V$(4) = "齋󠄆"
3146 S$(0) = "base": S$(1) = "E0103": S$(2) = "E0104": S$(3) = "E0105": S$(4) = "E0106"
3148 GOSUB 3600
3150 L$ = "邊 U+908A": N = 6: Y = 319
3152 V$(0) = "邊": V$(1) = "邊󠄉": V$(2) = "邊󠄊": V$(3) = "邊󠄋": V$(4) = "邊󠄌": V$(5) = "邊󠄍"
3154 S$(0) = "base": S$(1) = "E0109": S$(2) = "E010A": S$(3) = "E010B": S$(4) = "E010C": S$(5) = "E010D"
3156 GOSUB 3600
3300 RETURN

3600 REM ---- one IVS row (labels also in the TTF) ----
3610 R = Machine.FontFile("ipamjm.ttf", 14)
3620 IF R <> 0 THEN 3700
3630 Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 12, Y + 8, L$
3640 FOR K = 0 TO N - 1
3650 R = Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(12, 12, 12): Machine.TextOut 140 + K * 82 + 4, Y + 44, S$(K)
3660 R = Machine.FontFile("ipamjm.ttf", 40): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 140 + K * 82, Y, V$(K)
3670 NEXT K
3680 RETURN
3700 Machine.Font Machine.FONT_ROM, 20: Machine.FbTextColor Machine.FbRgb(31, 20, 20)
3710 Machine.TextOut 20, 60, "Install IPAmj Mincho (ipamjm.ttf)."
3720 RETURN

4000 REM ---- 4. GJ Mincho ----
4010 T$ = "4. GJ Mincho (additional chars)": GOSUB 9000: Machine.AA 1
4020 R = Machine.FontFile("ipamjm.ttf", 14)
4030 IF R <> 0 THEN 4110
4040 Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 12, 68, "IPAmj base"
4050 R = Machine.FontFile("ipamjm.ttf", 40): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 180, 60, "日高齋侮"
4060 R = Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 12, 168, "GJ (PUP)"
4070 R = Machine.FontFile("ipamjm.ttf", 40): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 180, 160, "􀀀􀀁􀀂􀀃"
4080 R = Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 12, 270, "Fonts.cfg: fallback=A:/Fonts/acgjm.ttf"
4082 Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 12, 318, "base (IPAmj) -> GJ (PUP), verified 716"
4084 Machine.FontFile("ipamjm.ttf", 32): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 20, 340, "中": Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 20, 390, "GJ000008": Machine.FontFile("ipamjm.ttf", 32): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 100, 340, "􀀇"
4086 Machine.FontFile("ipamjm.ttf", 32): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 220, 340, "丈": Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 220, 390, "GJ009176": Machine.FontFile("ipamjm.ttf", 32): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 300, 340, "􀞾"
4088 Machine.FontFile("ipamjm.ttf", 32): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 420, 340, "人": Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 420, 390, "GJ009178": Machine.FontFile("ipamjm.ttf", 32): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 500, 340, "􀸦"
4090 RETURN
4110 Machine.Font Machine.FONT_ROM, 20: Machine.FbTextColor Machine.FbRgb(18, 0, 0)
4120 Machine.TextOut 20, 60, "Install IPAmj Mincho (ipamjm.ttf)."
4130 RETURN

5000 REM ---- 5. alpha, outline and shadow ----
5010 T$ = "5. alpha, outline and shadow": GOSUB 9000: Machine.AA 1
5020 Machine.Brush Machine.FbRgb(0, 24, 0): Machine.Pen Machine.FbRgb(0, 24, 0), 1: Machine.Rectangle 0, 36, 320, 250
5030 Machine.Brush Machine.FbRgb(24, 0, 0): Machine.Pen Machine.FbRgb(24, 0, 0), 1: Machine.Rectangle 320, 36, 640, 250
5040 R = Machine.FontFile("ipamjm.ttf", 14)
5050 IF R <> 0 THEN 5200
5060 Machine.Bk Machine.BK_TRANSPARENT
5100 Y = 44: B = 255: A = 255: L$ = "100%": GOSUB 5400
5110 Y = 94: B = 128: A = 255: L$ = "50%": GOSUB 5400
5120 Y = 144: B = 255: A = 64: L$ = "edge 25%": GOSUB 5400
5130 Y = 194: B = 128: A = 64: L$ = "50%/25%": GOSUB 5400
5140 Machine.TextAlpha 255, 255
5150 R = Machine.FontFile("ipamjm.ttf", 48)
5160 Machine.TextOutline Machine.FbRgb(31, 0, 0), 2: Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 40, 270, "日本語"
5170 Machine.TextOutline Machine.FbRgb(0, 0, 31), 4: Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 240, 270, "日本語"
5180 Machine.TextOutline Machine.FbRgb(0, 0, 0), 2: Machine.FbTextColor Machine.FbRgb(31, 31, 0): Machine.TextOut 440, 270, "日本語"
5190 Machine.TextOutline 0, 0
5191 R = Machine.FontFile("ipamjm.ttf", 40): Machine.FbTextColor Machine.FbRgb(0, 0, 0)
5192 Machine.TextShadow Machine.FbRgb(0, 0, 0), 4, 4, 128: Machine.TextOut 40, 330, "日本語"
5193 Machine.TextShadow Machine.FbRgb(31, 0, 0), -3, 3, 255: Machine.TextOut 240, 330, "日本語"
5194 Machine.TextShadow Machine.FbRgb(0, 0, 31), 5, 5, 200: Machine.TextOut 440, 330, "日本語"
5195 Machine.TextShadow 0, 0, 0, 0
5196 RETURN
5200 Machine.Font Machine.FONT_ROM, 20: Machine.FbTextColor Machine.FbRgb(31, 20, 20)
5210 Machine.TextOut 20, 60, "Install IPAmj Mincho (ipamjm.ttf)."
5220 RETURN
5400 REM ---- one alpha row ----
5405 Machine.TextAlpha 255, 255
5410 Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(31, 31, 31): Machine.TextOut 8, Y + 12, L$
5420 Machine.FontFile("ipamjm.ttf", 40): Machine.TextAlpha B, A: Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextOut 70, Y, "日本語"
5430 Machine.TextOut 390, Y, "日本語"
5440 RETURN

6000 REM ---- 6. texture ----
6010 T$ = "6. texture": GOSUB 9000: Machine.AA 1
6020 H = Machine.ImgLoad("tex.png", 0)
6030 IF H < 0 THEN 6200
6040 Machine.Bk Machine.BK_TRANSPARENT
6050 Y = 40: SC = 100: AN = 0: L$ = "scale 100%  angle 0": GOSUB 6400
6060 Y = 170: SC = 140: AN = 30: L$ = "scale 140%  angle 30": GOSUB 6400
6070 Y = 300: SC = 70: AN = 0: L$ = "scale 70%  angle 0": GOSUB 6400
6072 HA = Machine.ImgLoad("tex_alpha.png", 0)
6074 IF HA < 0 THEN 6080
6076 Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 360, 410, "PNG alpha 100%": Machine.FontFile("ipamjm.ttf", 40): Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.TextTexture HA, 100, 0: Machine.TextOut 40, 390, "日本語": Machine.TextTexture -1, 100, 0: Machine.ImgFree HA
6080 Machine.TextTexture -1, 100, 0: Machine.ImgFree H
6090 RETURN
6200 Machine.Font Machine.FONT_ROM, 20: Machine.FbTextColor Machine.FbRgb(31, 20, 20)
6210 Machine.TextOut 20, 60, "Put tex.png in S:/testapp."
6220 RETURN
6400 REM ---- one texture row ----
6410 Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 360, Y + 20, L$
6420 Machine.FontFile("ipamjm.ttf", 72): Machine.FbTextColor Machine.FbRgb(0, 0, 0)
6430 Machine.TextTexture H, SC, AN
6440 Machine.TextOut 40, Y, "日本語"
6450 RETURN

7000 REM ---- 7. combined ----
7010 T$ = "7. combined": GOSUB 9000: Machine.AA 1
7020 H = Machine.ImgLoad("tex.png", 0)
7030 IF H < 0 THEN 7200
7040 Machine.Bk Machine.BK_TRANSPARENT
7050 R = Machine.FontFile("ipamjm.ttf", 72): Machine.FbTextColor Machine.FbRgb(0, 0, 0)
7060 Machine.TextAlpha 200, 255: Machine.TextOutline Machine.FbRgb(31, 0, 0), 3: Machine.TextShadow Machine.FbRgb(0, 0, 0), 5, 5, 128
7070 Machine.TextTexture H, 100, 0: Machine.TextOut 40, 50, "日本語"
7072 Machine.TextTexture -1, 100, 0: Machine.TextAlpha 255, 255: Machine.TextOutline 0, 0: Machine.TextShadow 0, 0, 0, 0
7080 Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 380, 70, "texture + alpha 200 + outline + shadow"
7090 Machine.FontFile("ipamjm.ttf", 72): Machine.FbTextColor Machine.FbRgb(0, 0, 0)
7100 Machine.TextAlpha 140, 64: Machine.TextOutline Machine.FbRgb(0, 0, 31), 2: Machine.TextShadow Machine.FbRgb(31, 0, 0), -4, 4, 255
7110 Machine.TextTexture H, 140, 30: Machine.TextOut 40, 170, "日本語"
7112 Machine.TextTexture -1, 100, 0: Machine.TextAlpha 255, 255: Machine.TextOutline 0, 0: Machine.TextShadow 0, 0, 0, 0
7120 Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 380, 190, "texture 140%/30 deg + alpha 140"
7130 Machine.FontFile("ipamjm.ttf", 72): Machine.FbTextColor Machine.FbRgb(0, 0, 0)
7140 Machine.TextTexture -1, 100, 0: Machine.TextAlpha 255, 255: Machine.TextOutline Machine.FbRgb(31, 31, 0), 2: Machine.TextShadow Machine.FbRgb(0, 0, 31), 6, 6, 255
7150 Machine.TextOut 40, 290, "日本語"
7152 Machine.TextAlpha 255, 255: Machine.TextOutline 0, 0: Machine.TextShadow 0, 0, 0, 0
7160 Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 380, 310, "solid + outline + shadow"
7170 Machine.TextOutline 0, 0: Machine.TextShadow 0, 0, 0, 0: Machine.ImgFree H
7180 RETURN
7200 Machine.Font Machine.FONT_ROM, 20: Machine.FbTextColor Machine.FbRgb(31, 20, 20)
7210 Machine.TextOut 20, 60, "Put tex.png in S:/testapp."
7220 RETURN

8000 REM ---- 8. rotation ----
8010 T$ = "8. rotation": GOSUB 9000: Machine.AA 1
8020 H = Machine.ImgLoad("tex.png", 0)
8025 R = Machine.FontFile("ipamjm.ttf", 32): Machine.FbTextColor Machine.FbRgb(0, 0, 0)
8030 Machine.TextOutline Machine.FbRgb(31, 0, 0), 1: Machine.TextShadow Machine.FbRgb(0, 0, 0), 3, 3, 128
8100 Y = 32: AN = 0: L$ = "0 deg (0)": GOSUB 8400
8110 Y = 120: AN = 20: L$ = "30 deg (20)"
8112 IF H < 0 THEN 8118
8114 L$ = "30 deg + texture": Machine.TextTexture H, 100, 0
8118 GOSUB 8400
8120 IF H >= 0 THEN Machine.TextTexture -1, 100, 0
8122 Y = 208: AN = 40: L$ = "60 deg (40)": GOSUB 8400
8124 Y = 296: AN = 60: L$ = "90 deg (60)": GOSUB 8400
8130 Machine.TextOutline 0, 0: Machine.TextShadow 0, 0, 0, 0: Machine.TextRotate 0
8140 IF H >= 0 THEN Machine.ImgFree H
8150 RETURN
8400 REM ---- one rotation row ----
8410 Machine.TextRotate AN: Machine.TextOut 40, Y, "日本語"
8420 Machine.TextOutline 0, 0: Machine.TextShadow 0, 0, 0, 0: Machine.TextRotate 0
8425 Machine.TextTexture -1, 100, 0
8430 Machine.FontFile("ipamjm.ttf", 14): Machine.FbTextColor Machine.FbRgb(8, 8, 8): Machine.TextOut 300, Y + 10, L$
8440 Machine.FontFile("ipamjm.ttf", 32): Machine.FbTextColor Machine.FbRgb(0, 0, 0)
8450 Machine.TextOutline Machine.FbRgb(31, 0, 0), 1: Machine.TextShadow Machine.FbRgb(0, 0, 0), 3, 3, 128
8460 RETURN

9000 REM ---- clear and title ----
9010 Machine.ResetDrawing: Machine.AA 0: Machine.FbClear Machine.FbRgb(31, 31, 31)
9020 Machine.Font Machine.FONT_ROM, 24, Machine.FW_BOLD: Machine.FbTextColor Machine.FbRgb(0, 0, 0): Machine.Bk Machine.BK_TRANSPARENT
9030 Machine.TextOut 16, 8, T$
9040 Machine.Font Machine.FONT_ROM, 14: Machine.FbTextColor Machine.FbRgb(8, 8, 8), Machine.TA_RIGHT
9050 Machine.TextOut 624, 436, "any key: next   ESC: quit"
9060 RETURN
