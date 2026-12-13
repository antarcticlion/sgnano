# sgnanoime — sgnano 用 IME 基盤 / Jinenjyo（自然薯）

`sgnano`（RP2350 / Cortex-M33）で動く IME の基盤です。日本語の変換エンジンを
**Jinenjyo（自然薯）** と呼びます。

- **Jinenjyo**: 連文節変換、文節選択・再変換、学習、ユーザー辞書、
  読みの前方一致予測
- **言語ドライバ**: 日本語（Jinenjyo）・英語（予測補完）・韓国語
  （2ボル式ハングル合成＋単語補完）・中国語（台湾・注音／大陸・拼音／香港・倉頡）
- **キー入力からの学習**: 確定した語・連接を S: の `learn.log` に貯める
- **辞書は USB 必須**: `USB:/SgnanoIME/sgnanoime.dic`（約 7.1MB）。
  S: 8MB には置かず、USB のランダム読み出しを使う
- **ホスト試験**: `S:/` をローカルの `host_sd/` に写すスタブ付き

## 構成

```
include/sgnanoime.h     公開 API
src/                    コア（C11、stdio なしで組める）
  kana.c                UTF-8・かなコード・文字列
  romaji.c              ローマ字 → かな
  dict.c                辞書の読み出し（フラッシュの像をそのまま指す）
  lattice.c             ラティス・Viterbi・候補生成
  learn.c               学習（符号付きの重み）と、以前の learn.dat
  learnlog.c            学習と覚えた語の保存（追記の輪、learn.log）
  lang.c                言語ドライバ（Jinenjyo / 英語 / 韓国語 / 注音 / 拼音）
  en.c                  英語の予測補完
  ko.c                  韓国語の2ボル式ハングル合成
  zh.c                  中国語（台湾）の注音入力・単語分割
  zh_cn.c               中国語（大陸）の拼音入力・単語分割
  en_words.inc          英語スターター単語リスト（生成物）
  ko_words.inc          韓国語スターター単語リスト（生成物）
  zh_tw_words.inc       台湾の注音スターター単語リスト（生成物）
  zh_tw_bigrams.inc     台湾注音の共起表（生成物）
  zh_cn_words.inc       大陸の拼音スターター単語リスト（生成物）
  zh_cn_bigrams.inc     大陸拼音の共起表（生成物）
  cangjie.c             中国語（香港）の倉頡入力
  cangjie.inc           倉頡の文字表（Unihan から生成）
  sgime.c               Jinenjyo の組成・候補・確定・キー入力
  io_host.c             ホスト用の S: スタブ
  io_sgnano.c           sgnano の rbfs を使う S: の読み書き
  dict_sgnano.c         S: の辞書をフラッシュの像のまま指す
tools/
  unidic_reader.py      MeCab バイナリ辞書（UniDic）の読み出し
  build_dict.py         UniDic CWJ + CSJ → sgnanoime.dic
  import_naist_jdic.py  NAIST-jdic → 中間 TSV（取り込み済み）
  import_ipadic.py      IPADIC → 中間 TSV（検討用）
  import_mecab_dict.py  MeCab 系辞書 → 中間 TSV（準備）
  import_sudachi.py     SudachiDict → 中間 TSV（準備）
  merge_training.py     textsim の LLM 登録語 → システム辞書の追加 TSV
  gen_en_words.py       data/en_common_words.txt → src/en_words.inc
  gen_ko_words.py       data/ko_common_words.txt → src/ko_words.inc
  gen_zh_tw_words.py    data/zh_tw_words.tsv → src/zh_tw_words.inc
  gen_zh_tw_bigrams.py  data/zh_tw_bigrams.tsv → src/zh_tw_bigrams.inc
  gen_zh_cn_words.py    data/zh_cn_words.tsv → src/zh_cn_words.inc
  gen_zh_cn_bigrams.py  data/zh_cn_bigrams.tsv → src/zh_cn_bigrams.inc
  gen_cangjie.py        Unihan kCangjie → src/cangjie.inc
data/
  sgnanoime.dic         生成した辞書（約 7.1MB）
  ime_extra.tsv         UniDic に弱い常用語の追加（curated 27 を含む）
  common_words.txt      常用語・活用形の優先リスト
  en_common_words.txt   英語スターター単語リスト（約 680 語）
  ko_common_words.txt   韓国語スターター単語リスト（約 500 語）
  zh_tw_words.tsv       台湾の注音スターター単語リスト（1,000 語）
  zh_tw_bigrams.tsv     台湾注音の共起表（286 組）
  zh_cn_words.tsv       大陸の拼音スターター単語リスト（1,048 語）
  zh_cn_bigrams.tsv     大陸拼音の共起表（306 組）
  thirdparty/           外部辞書の置き場（元データは Git 管理外）
tests/                  ホスト試験（test_ime / test_sd / test_fuzz / test_api / test_en / test_predict / test_storage / test_ko / test_zh / test_zh_cn）
demo/textedit.c         ホスト用の小さなテキストエディタ（シミュレータの見本）
docs/jinenjyo.md              日本語エンジン Jinenjyo の説明
docs/languages.md             言語ドライバと追加手順
docs/dictionaries/            IPA / MeCab / SudachiDict の取り込み
docs/storage.md               USB の辞書ストレージ
docs/modification_log.md      外部辞書の改変記録
docs/simulator_integration.md テキスト画面シミュレータへの接続
docs/backport_to_sgnano.md    textsim の IME を実機へ戻す手順
docs/handoff_sgnano_integration.md  sgnano 本体への組み込み申し送り（R01.033）
docs/learning_migration.md    学習の辞書引き継ぎ設計
scripts/build_arm.sh    libsgnanoime.a を Cortex-M33 向けに組む
```

## ビルド

### ホスト

```sh
cmake -B build_host -G Ninja
cmake --build build_host
./build_host/test_ime data/sgnanoime.dic
```

### sgnano（Cortex-M33）

```sh
scripts/build_arm.sh 1
# -> dist/libsgnanoime.a        （S: の rbfs / sysdisk_map アダプタ入り）
scripts/build_arm.sh 0
# -> dist/libsgnanoime-generic.a（アダプタ無し）
```

`libsgnanoime.a` は約 93KB（コード＋静的学習表）。辞書は含めません。
`sgnano` の `rbfs` / `sysdisk_map` を使うアダプタ入りです。sgnano の CMake に
`dist/libsgnanoime.a` を足し、`include/` を通してください。
sgnano 以外向けには `dist/libsgnanoime-generic.a`（アダプタ無し）があります。

## 言語

`sgnanoime` は言語ドライバを持つ。既定は日本語（**Jinenjyo**）。

```c
sgime_config_t cfg = {0};
cfg.language = SGIME_LANG_JA;          // 既定
cfg.dict_path = "USB:/SgnanoIME/sgnanoime.dic";  // NULL なら標準パス
sgime_t *ime = sgime_create(&cfg);

sgime_language_count();
sgime_language_info_by_code("ja");
sgime_engine_name(SGIME_LANG_JA);      // "Jinenjyo"
```

| 言語 | code | 状態 |
|---|---|---|
| 日本語 (Jinenjyo) | `ja` | 実装済み |
| English | `en` | 予測補完 |
| 한국어 | `ko` | 2ボル式ハングル合成 |
| 中文（台灣） | `zh-TW`（`zh` も可） | 注音＋単語分割 |
| 简体中文 | `zh-CN`（`zh-Hans` も可） | 拼音＋単語分割 |
| 中文（香港） | `zh-HK` | 倉頡 |

English は **直接入力＋予測補完**。2 文字以上で頻度順の候補を出し、
`Tab` / `Shift+Tab` / `↑` / `↓` で選び、`Enter` または `Space` で確定する。
自動スペル訂正はしない。

韓国語は **2ボル式（두벌식）のハングル合成**。`gksrmf` → `한글`、
`dkssud` → `안녕` のように入力する。1音節以上で頻度順の単語補完候補を
最大8語出し、`Tab` / `↑↓` で選ぶ。

中国語（台湾）は **注音（ㄅㄆㄇㄈ）**。`w96j0` + `Space`（一声）で
`台灣`、`su3cl3` で `你好` のように入力する。声調は `Space`=一声、
`6`=二声、`3`=三声、`4`=四声、`7`=軽声。読み全体の完全一致に加えて、
音節列を単語に分割した候補も最大8語出す。分割は直前の語との共起も見て、
自然な語列を優先する。`Tab` / `↑↓` で選ぶ。

```text
w96j0 Space          -> 台灣
su3cl3               -> 你好
ji394w96j0 Space     -> 我愛台灣
rup wu0 wu0 fu4cp3cl3 -> 今天天氣很好
ji3g4go6             -> 我是誰
ji3g4gjo3            -> 我是水
w8 g4go6             -> 他是誰
```

実装は `src/zh.c`。テストは `tests/test_zh.c`。単語リストは
`data/zh_tw_words.tsv` から `tools/gen_zh_tw_words.py` で生成する。文脈は
`data/zh_tw_bigrams.tsv`（286 組）の共起を
`tools/gen_zh_tw_bigrams.py` で取り込む。

中国大陸は **拼音（Pinyin）＋簡体字**。小文字で入力し、任意で音節ごとに
声調数字 `1`–`5` を付けられる。`nihao` / `ni3hao3` → `你好`、
`zhongguo` / `zhong1guo2` → `中国`、`woaibeijing` → `我爱北京` のように
入力する。入力全体の一致を優先し、無いときは音節列を単語に分割する。
`Tab` / `↑↓` で選び、`Space` / `Enter` で確定する。句読点は候補を確定して
からエディタに渡す。あいまい拼音として `z/zh`、`c/ch`、`s/sh`、
`an/ang`、`en/eng`、`in/ing` を同一視する（`zongguo` → `中国`）。
音節頭の `n` / `l` / `r` も入れ替えられる（`len` → 人、`liunai` → 牛奶）。
`z/zh` などの揺れは完全一致が無いときに使い、`n/l/r` は完全一致の候補の
後ろにも並べる。
声調数字を付けると、声調パターンが一致する候補を先に並べる
（`shi2` → 十、`shi4` → 是、`li4` → 日）。

```text
nihao / ni3hao3      -> 你好
zhongguo / zhong1guo2 -> 中国
woaibeijing          -> 我爱北京
shaanxi / shanxi     -> 陕西 / 山西
len / li4            -> 人 / 日
```

実装は `src/zh_cn.c`。テストは `tests/test_zh_cn.c`。単語リストは
`data/zh_cn_words.tsv`（1,048 語、声調パターンと n/l/r 用 soft 付き）から
`tools/gen_zh_cn_words.py` で生成する。単語分割は、単語のコストに加えて
`data/zh_cn_bigrams.tsv`（306 組）の共起も見て、点数の高い語列を選ぶ。
語を足したときは `gen_zh_cn_words.py` と `gen_zh_cn_bigrams.py` の両方を
再生成する（共起表は単語の並び番号を使うため）。

```text
woshishui            -> 我是谁
tashishui            -> 他是谁
womenyiqiquxuexiao   -> 我们一起去学校
```

中国語（香港）は **倉頡（Cangjie）**。Unicode Unihan の `kCangjie` から
作った 20,943 字の表を同梱する。`A` → 日、`AB` → 明、`VND` → 好 のように
1〜5 文字のコードで文字を出す。`Tab` / `↑↓` で選び、`Space` / `Enter` で
確定する。

```text
A    -> 日
AB   -> 明
VND  -> 好
```

実装は `src/cangjie.c`。ライセンスは `license/UNICODE-LICENSE.txt`、
生成記録は `data/thirdparty/manifests/unihan-18.0.0-cangjie.json`。

日本語は **読みの前方一致予測** を持つ。2 かな以上で、入力中の読みから
始まる語を最大 8 語出す。入力中の読みはそのまま表示し、`Tab` / `↑↓` で
候補を選び、`Enter` で確定する。`Space` は予測を捨てて通常の文節変換へ。
`F9` で予測のオン・オフを切り替える（既定はオン）。

言語の追加手順は `docs/languages.md`。

### 辞書が見つからないとき

Jinenjyo は辞書ファイルを開けない場合でも起動し、**ひらがな/カタカナ入力
だけ**に制限する。`sgime_kana_only()` が true になり、`sgime_convert()` は
組成をそのまま 1 候補として返す。

```c
sgime_t *ime = sgime_create(&cfg);   // 辞書が無くても NULL にならない
if (sgime_kana_only(ime)) {
    // 画面に「辞書なし: かな入力のみ」を出す
}
```

USB ストレージを接続しない、または辞書が見つからない場合のフォールバック。
実機では USB ストレージを必須とし、辞書は `cfg.dict` か `cfg.dict_path`
で渡す。

## 外部辞書

Jinenjyo の語彙・連接を強化するため、次の辞書を扱う。NAIST-jdic は
辞書 R01.005 で全名詞と curated 27 語を取り込み済み。

| 辞書 | ライセンス | 資料 |
|---|---|---|
| NAIST-jdic | BSD 3-clause（IPADIC 互換、固有名詞を取り込み済み） | `docs/dictionaries/naist_jdic.md` |
| IPADIC | NAIST + ICOT 条項（BSD ではない、採用しない） | `docs/dictionaries/ipa.md` |
| MeCab 系辞書 | 辞書ごとに異なる（JUMAN/UniDic は BSD） | `docs/dictionaries/mecab.md` |
| SudachiDict | Apache-2.0（UniDic/NEologd を含む） | `docs/dictionaries/sudachi.md` |

外部辞書は元データを Git に入れず、`data/thirdparty/` に置く。取り込み時は
`tools/import_*.py` で中間 TSV と manifest を作り、改変内容を
`docs/modification_log.md` の形式で残す。配布物には
`THIRD_PARTY_NOTICES.md` と各ライセンス全文を含める。

辞書が大きくなった場合に備え、S: のフラッシュに全部載せない
`sgime_storage_t`（USB のランダム読み出し）を実装した。
`sgime_dict_open_storage()` は 4KiB × 16 ページの LRU キャッシュを使い、
辞書全体を RAM に載せずに項目・読み・連接行列を引く。詳細は
`docs/storage.md`。

## 辞書を作る

UniDic のバイナリ辞書（`sys.dic` / `matrix.bin`）を直接読みます。MeCab 本体は要りません。

必要なもの: Python 3.10 以降と NumPy。UniDic の読み直しに 4〜5 分かかる
（`data/.unidic_cache.pkl` があれば次回は速い）。

```sh
python3 tools/build_dict.py \
    --cwj /mnt/c/Temp/unidic-cwj-202512 \
    --csj /mnt/c/Temp/unidic-csj-202512 \
    --extra data/ime_extra.tsv \
    --extra-tsv data/thirdparty/naist-jdic/naist-jdic.tsv \
    --kanji-per-reading 16,12,8 \
    --out data/sgnanoime.dic
```

（R01.005 までは `--extra-tsv data/thirdparty/naist-jdic/naist-jdic.tsv` を付け、漢字の語は読みごとに 2・2・1 語だった。
同じコマンドに `--kanji-per-reading 2,2,1` を付けると、版の文字列のほかは R01.005 と同じものができる。）

現在の出力の目安:

- 395,132 語
- 142 連接クラス
- 約 8.73MiB（R01.007。読みごとの漢字の語を 16・12・8 まで残し、全角英字の語は入れない）

辞書は **USB ストレージ**に置きます。S: 8MB はシステムファイルと学習・
ユーザー辞書に使い、全辞書は置きません。USB の辞書は
`S:/SystemFiles/SgnanoIME/sgnanoime.dic` ではなく
`USB:/SgnanoIME/sgnanoime.dic` のようなパスで渡します。USB が見つからない
場合は、かな入力のみのフォールバックで起動します。

## LLM 学習語の取り込み

`sgnano_textsim` の LLM 訓練口が書く `training.tsv` は、13 列のうち
最初の 9 列が `data/ime_extra.tsv` と同じ形式。`tools/merge_training.py`
でシステム辞書用の 9 列 TSV に変換できる。

```sh
python3 tools/merge_training.py \
    --source /path/to/sd/SystemSettings/SgnanoIME/training.tsv \
    --out data/thirdparty/training/system_extra.tsv \
    --manifest data/thirdparty/manifests/training-<date>.json

python3 tools/build_dict.py \
    --cwj /mnt/c/Temp/unidic-cwj-202512 \
    --csj /mnt/c/Temp/unidic-csj-202512 \
    --extra data/ime_extra.tsv \
    --extra-tsv data/thirdparty/training/system_extra.tsv \
    --out data/sgnanoime.dic
```

`merge_training.py` は固有名詞、出所（`source_model` / `source_kind` /
`source_ref`）が空の語、不正な読み、上限を超えるコストを落とす。
`training.tsv` は追記ログなので、同じ読み・表記では最後の行を有効とする。
元の `training.tsv` は検証用に保管する。手順の詳細は
`../sgnano_textsim/docs/llm_training.md`。

R01.005 では、textsim の curated 27 語を `data/ime_extra.tsv` に取り込み、
辞書に反映している。出所は
`data/thirdparty/manifests/training-curated-27.json` に残す。

## 使い方

```c
#include "sgnanoime.h"
#include "mem/appmem.h"

// sgnano では malloc が無いので、PSRAM のアリーナを渡す。
static void *ime_alloc(void *ctx, size_t n) {
    (void)ctx;
    return app_alloc_psram(n, 8, "sgnanoime");
}
static void ime_free(void *ctx, void *p) {
    (void)ctx;
    app_free_psram(p);
}
static const sgime_alloc_t psram_alloc = { ime_alloc, ime_free, NULL };

// 1. 辞書（S: のファイルを連続マップしたポインタ）
sgime_dict_t *dict = sgime_dict_open_sgnano(
    "S:/SystemFiles/SgnanoIME/sgnanoime.dic", &psram_alloc);

// 2. IME
sgime_config_t cfg = {
    .dict = dict,
    .alloc = &psram_alloc,
    .io = sgime_io_sgnano(),
    .learn_path = SGIME_LEARN_DEFAULT_PATH,  // S:/SystemSettings/SgnanoIME/learn.dat
    .load_learning = true,
    .autosave_learning = true,
};
sgime_t *ime = sgime_create(&cfg);

// 3. キー入力（ASCII はローマ字、かなはそのまま）
sgime_key(ime, 'k');
sgime_key(ime, 'a');
sgime_key(ime, 'n');
sgime_key(ime, 'j');
sgime_key(ime, 'i');
sgime_key(ime, SGIME_KEY_SPACE);       // 変換
const char *s = sgime_candidate(ime, 0); // 「漢字」
sgime_key(ime, SGIME_KEY_ENTER);       // 確定（学習する）

// 終わり
sgime_destroy(ime);
sgime_dict_close(dict);
```

画面に出す文字は `sgime_preedit()`、読みは `sgime_reading()`。
文節は `sgime_bunsetsu_count()` / `sgime_bunsetsu_span()` / `sgime_bunsetsu_text()`。
文節だけ変換し直すときは `sgime_convert_bunsetsu()` → `sgime_bunsetsu_select()`。

## 学習

- 確定した語: `(読み, 表記)` に **+6144**（確定しなかった既定候補の語は **-768**）
- 隣り合う表記: **+2048 / -256**
- 重みは ±8192 で飽和。最後に選んだ語が同音語の先頭に来るよう、競う語を下げる
- 文の区切りへの効き目は、かな 1 字あたり 1500 までに抑える（`docs/learning.md`）
- 保存先: `S:/SystemSettings/SgnanoIME/learn.log`（160KB 固定。`docs/learning.md`）
- 形式: ヘッダ 32B + 1 件 12B（64bit ハッシュ、符号付き重み、最後に使った番号）
- 既定の上限: 単語 4096 件、連接 2048 件 → **最大 約 72KB**（メモリは 120KB）

辞書を作り直しても学習は引き継がれます。中身は `tools/export_learned.c` で読める語に戻せます。

## 辞書の作り方の要点

- UniDic の表記が全部かななら、その表記を読みとする
  （「いい」= 形容詞「良い」の口語形を `イー` ではなく `いい` で引ける）
- 漢字を含む語は、活用形なら field 9、それ以外は field 6 の読みを使う
- 連接行列は MeCab の `matrix.bin`（文脈IDの bigram）を 132 クラスに集約
  - クラスは「品詞＋活用型」（動詞・形容詞・助動詞）と「品詞＋品詞細分類＋活用型」（その他）
  - 1 次のマルコフ連鎖として Viterbi に使う
- UniDic のコストに、IME 用の小さな事前分布を足す
  - 固有名詞、全角英字、カタカナの伸ばし、記号まじり、〜 などを少し不利に
  - 動詞・形容詞の終止形・連体形を少し有利に
- 内容語どうしの连接には規則で小さな罰を足す（助詞が入る形を好む）

## ホスト試験

`tests/test_ime.c` は辞書を読んで、変換・文節・学習保存/読み直しを試します。
`S:/` は `host_sd/` に写ります。

```sh
./build_host/test_ime data/sgnanoime.dic
```

## 既知の制限

- UniDic は形態素解析辞書なので、複合語・固有名詞・新語は弱い
  （`data/ime_extra.tsv` と学習で補う）
- 単語レベルの n-gram は無い。連接は文脈IDの bigram まで
- 日本語の予測は読みの前方一致だけ。文脈による次の語の予測はまだ無い
- 予測候補の順位は辞書コスト + 学習で決め、通常変換の Viterbi とは別
- 辞書は約 7.1MB。S: 8MB には置かず、USB ストレージを必須とする
- S: に辞書を置く場合だけ連続エクステントが必要（通常は USB）
- 長文では商用 IME ほど自然にならない。ユーザーが直して育てる前提
- 1 回に変換できるのは 64 かなまで。長い文は句点・読点で分ける
- 台湾中国語は 1,000 語、大陸中国語は 1,048 語のスターターリストによる
  完全一致＋単語分割。文脈は小さな共起表（台湾 286 組・大陸 306 組）で
  見るだけ
- 台湾中国語の声調省略は未対応
- 大陸中国語の声調は候補の優先順位に使う。声調だけで厳密に絞り込む
  モードではない
- あいまい拼音は音節頭の `n/l/r` と一部の韻母だけ。`f/h` などは未対応
- 倉頡は文字単位の入力まで。熟語入力・簡易入力は未対応
- 行列・呉音などは未対応
- スレッド安全ではない。1 つのタスクで 1 つの `sgime_t` を使う
- アロケータを渡さない場合の学習表は静的（1 プロセス 1 つ）

## リビジョン

- 初版は **R01.001**、現在は **R01.040 / 辞書 R01.007**
- プログラムに手を入れるたびに minor を +1（`scripts/bump_version.sh program`）
- 辞書を作り直すたびに辞書の minor を +1（`scripts/bump_version.sh dict`）
- 辞書のヘッダにも辞書の版が入る（`sgime_dict_revision()`）
- Git タグ: プログラム `R01.xxx`、辞書 `dict-R01.xxx`
- 詳しくは `REVISION.md`

## ライセンス

- このリポジトリのコード: BSD 2-Clause（`LICENSE`）
- 生成した辞書は UniDic（国立国語研究所）の派生物:
  - `license/BSD` の条件を満たす形で同梱する
  - UniDic は GPL v2 / LGPL v2.1 / 修正 BSD のいずれかを選べる
- `data/sgnanoime.dic` を配る場合は `NOTICE` と `license/` を一緒に置くこと
