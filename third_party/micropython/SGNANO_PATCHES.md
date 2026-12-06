# sgnano で MicroPython v1.29.0 に加えた手直し

| 日付 | ファイル | 中身 | わけ |
|---|---|---|---|
| 2026-10-31 | `py/map.c` | `MAP_CACHE_OFFSET` を REPR_D では「下位 32 ビットを 1 つ右へ」に | REPR_D では qstr・小さな整数の下位 32 ビットが `(値 << 1) \| 1`。2 つずらすと隣り合う名前が辞書引きの結果を覚える同じ場所を取り合い、m640.py の `zr`・`zi` などで毎回辞書を引き直していた |
| 2026-10-31 | `py/map.c` | `hash % map->alloc`・`hash % set->alloc` を `(size_t)hash % …` に（4 か所） | REPR_D では `mp_uint_t` が 64 ビットで、辞書・集合を引くたびに 64 ビットの割り算（`__udivmoddi4`）になっていた。同じ表では同じ切り詰めなので正しさは変わらない |
| 2026-10-31 | `py/objint.c` | `int(x)` で x が float なら最初に変換する | 以前は整数への変換の演算・バッファの確かめに失敗してから float を見ていた（hat.py は 1 点ごとに 3 回） |
| 2026-10-31 | `py/objfloat.c` | `x ** 0.5`（x が正）を `sqrt` で | 倍精度の `pow` より速く、正しく丸める。0・-0・負・NaN は `pow` のまま |
| 2026-11-02 | `shared/runtime/pyexec.c` | Traceback を `MICROPY_ERROR_PRINTER`（sgnano ではシェルの stderr）へ | シェルから `.py` を走らせたとき、エラーを stdout と混ぜない（`mpconfigport.h` で `MICROPY_ERROR_PRINTER` を `sgnano_py_error_print` に差し替え） |
| 2026-11-15 | `shared/readline/readline.c` | UTF-8 の字を 1 字として入れる・消す・左右に動く。カーソルを戻す量を端末の桁で数える（`rl_cells`、幅は `sgnano_py_cell_width`） | REPL で IME の日本語を打つため（以前は 32〜126 の字だけで、全角は 3 バイト・2 桁なのにバイトで数えていた） |

map.c の 2 つは `src/python/mpconfigport.h` の `MICROPY_OBJ_REPR_D` に合わせたもの。MicroPython を差し替えるときはこの表を当て直す。
