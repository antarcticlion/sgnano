# ホスト試験の代わりの口（2026-11-16）

`test_drvfix.py`・`test_rtcsave.py` が、`src/filer/fdrvfix.c`・`src/app/rtcsave.c`・`src/app/rtc.c` をホストで組むための小さな代わり。
`-I scripts/host_s2stub` を `-I src` より先に置く。中身（ファイル・S: のフラッシュ・時計）は各試験の C が作る。
