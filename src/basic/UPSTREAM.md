# sgbasic の取り込み（2026-10-31）

SG BASIC（MIT。元の Microsoft BASIC for 6502 も MIT、`LICENSE` / `LICENSE-MICROSOFT` / `NOTICE.md`）を、
ユーザーの指示で sgnano のファームに組み込んだ（B 案の (1)）。**今後は sgnano のこのフォルダを正本にする**。

- 写した元: `~/Project/sgbasic` のコミット `17b0176`（R02.004 + sgnano ターゲットの修正）。git で管理しているファイルのうち `research/` を除いたすべて
  （`research/` は調査の記録と別のプログラムの移植で、走らせるのに要らない。ライセンスの扱いも別）
- 並びは上流のまま。ホストの試しは `make -C src/basic test`（POSIX のターゲット）
- ファームへの組み込み: `src/basic/fw/`（入口と libc の読み替え）、CMake の `sgbasic_fw`。SGX と同じ関数の表を内側から渡して、SGX と同じ段取りで走らせる
  （`src/sgx/sgx.c` の `sgx_session_start_builtin`）
- `targets/sgnano/build.sh`（`.sgx` を組む）は残してある（比べ用）

## R03.001（2026-11-01）: 字句・構文を flex / bison に書き直した

ユーザー指示（「後々の修正がやりやすい」）。予約語は語の単位で切る（ユーザー判断。`FORI=1TO10` は通らなくなる）。
区切りの取り方が変わるので、版を R03.001 に付け直した（ユーザー指示。`.sgb` の頭の版も変わるので R02 の `.sgb` は読まない）。

- `src/compiler/lexer.l`（flex、予約語の表は `keywords.def`）・`parser.y`（bison、1 行 -> 構文木 `ast.h`）・`frontend.c`・`codegen.c`。
  手書きの `compiler.c`・`tokens.c` は外した。生成物は組み立てのときに作る（Makefile は `build/gen`、CMake は `build/sgbasic_gen`、`targets/sgnano/build.sh` も）
- プログラムの行は正規化したソースの文字列で持つ（LIST の見え方は R02 と同じ）。RENUM は字句の読み手で行番号を探す
- **R02 と同じ命令を出すことを確かめた**: R02 のコンパイラと新しいコンパイラで、57 本のプログラム（`examples/`・試験の中のプログラム・
  `tests/frontend/` の網羅用の 4 本・Machine の 3 言語の照合）と 82 行のダイレクトモードを `tests/dumpcode.c` で吐き出して比べ、
  命令・定数・記号・行の表まですべて一致。違いが出るのは R02 が誤りにしていた・読み捨てていた形だけ（3.5 節）
- 字句の読み手と構文木の置き場は静的な変数（SRAM 64 B）。ファームでは走らせるたびに `ast_forget()` で忘れる（ヒープが毎回新しいため）
- 同じ日に直した不具合（R02 から）: SUB の引数の中の FUNCTION 呼び出しで引数の表がずれる、コンパイラの表を 1 項目ずつ伸ばしていて大きいプログラムが実機で 38 秒かかる、
  倍精度の PRINT の桁をファームの printf に任せていて崩れる。R03 の字句: `EXIT FUNCTION` の後ろの語を名前にしていた。sgnano のターゲット: UART のキーの印、`BmWrite` / `BmRead` の末尾
