# 言語の追加と切り替え

## 構造

`sgnanoime` は言語ごとの **ドライバ** を持つ。

```
sgime_t
  lang_id          いまの言語（SGIME_LANG_JA など）
  lang             sgime_lang_driver_t（関数の表）
  dict             辞書（言語が辞書を要るときだけ）
  comp / cands     共通の組成・候補の器
```

`src/lang.c` の `sgime_lang_driver_t` が入口:

```c
struct sgime_lang_driver {
    sgime_lang_t id;
    const char *code;       // "ja", "en", ...
    const char *name;
    bool implemented;
    bool needs_dictionary;
    void (*reset)(sgime_t *);
    sgime_event_t (*key)(sgime_t *, uint32_t);
    int (*feed_utf8)(sgime_t *, const char *);
    int (*set_composition)(sgime_t *, const char *);
    const char *(*preedit)(const sgime_t *);
    size_t (*preedit_bytes)(const sgime_t *);
    const char *(*reading)(const sgime_t *);
    bool (*is_converting)(const sgime_t *);
    int (*convert)(sgime_t *);
    int (*commit)(sgime_t *, int);
};
```

公開 API の `sgime_key` / `sgime_convert` / `sgime_preedit` などは、
`ime->lang` の関数を呼ぶだけの薄い入口になっている。日本語は
`jinenjyo_*`（`src/sgime.c`）を指す。英語は `src/en.c` の予測補完、
韓国語は `src/ko.c`、中国語（台湾）は `src/zh.c` の注音、中国語（大陸）は
`src/zh_cn.c` の拼音入力を指す。

## 言語一覧

| ID | code | 名前 | エンジン | 辞書 | 状態 |
|---|---|---|---|---|---|
| `SGIME_LANG_JA` | `ja` | 日本語 (Jinenjyo) | Jinenjyo | 要 | 実装済み |
| `SGIME_LANG_EN` | `en` | English | Prediction | 不要 | 予測補完 |
| `SGIME_LANG_ZH` | `zh-TW`（`zh` も可） | 中文（台灣） | Zhuyin | 不要 | 注音入力＋単語分割 |
| `SGIME_LANG_KO` | `ko` | 한국어 | 2-beolsik | 不要 | ハングル合成＋単語補完 |
| `SGIME_LANG_ZH_CN` | `zh-CN`（`zh-Hans` も可） | 简体中文 | Pinyin | 不要 | 拼音入力＋単語分割 |
| `SGIME_LANG_ZH_HK` | `zh-HK` | 中文（香港） | Cangjie | 不要 | 倉頡入力 |

```c
sgime_config_t cfg = {0};
cfg.language = SGIME_LANG_EN;       // 既定は SGIME_LANG_JA
sgime_t *ime = sgime_create(&cfg);

sgime_language_count();
sgime_language_info(SGIME_LANG_JA);
sgime_language_info_by_code("ja");
sgime_engine_name(SGIME_LANG_JA);   // "Jinenjyo"
```

`sgime_set_language()` で生成後に切り替えられる。辞書を要る言語へ切り替える
ときは、その辞書が既に開かれている必要がある。いまは日本語だけが辞書を
要るので、辞書を使わない言語から日本語へ切り替えるには `cfg.dict` を
渡すか、日本語で生成しておく。

## English の予測補完

英語は「変換」ではなく「単語補完」として動く。

- 2 文字以上入力すると、頻度順の候補を最大 8 語出す
- `Tab` / `Shift+Tab` / `↑` / `↓` で候補を選ぶ
- `Enter` または `Space` で、選んだ候補（未選択なら入力中の語）を確定
- 候補が無いときは、入力した文字をそのまま確定
- 自動スペル訂正はしない
- 文頭の大文字化は、入力した先頭文字の大文字・小文字を候補に反映する

単語リストは `data/en_common_words.txt`（約 680 語）を
`tools/gen_en_words.py` で `src/en_words.inc` に変換して同梱している。
これはスターターリストで、より大きいリストに差し替えるときは
`data/en_common_words.txt` を編集して再生成する。

英語の補完辞書は無くてもよい。その場合も直接入力はそのまま使える。


## 日本語の前方一致予測

日本語は入力中の読みから始まる語を予測候補として出せる。

- 2 かな以上、最大 8 語
- `Tab` / `↑↓` で選択、`Enter` で確定
- `Space` は予測を捨てて通常の文節変換
- `Esc` は予測だけを閉じる
- `F9` でオン・オフ（既定はオン）
- カタカナ入力モードでは無効

公開 API は `sgime_is_predicting()` / `sgime_prediction_enabled()` /
`sgime_set_prediction()`。詳細は `docs/jinenjyo.md`。

## 韓国語の2ボル式

韓国語は辞書を使わず、2ボル式（두벌식）の字母合成で動く。

- `gksrmf` → `한글`
- `dkssud` → `안녕`
- `rksk` → `가나`
- `Rk` → `까`
- `dhk` → `와`
- 1音節以上で頻度順の単語補完候補を最大8語
- `Tab` / `↑↓` で候補選択、`Enter` / `Space` で確定
- Backspace は字母を1つ戻す
- Space / Enter / 句読点で確定
- `Esc` は予測だけを閉じ、もう一度で入力を取り消す

実装は `src/ko.c`。テストは `tests/test_ko.c`。単語リストは
`data/ko_common_words.txt` から `tools/gen_ko_words.py` で生成する。

## 中国語（台湾）の注音

台湾の標準的な注音（ㄅㄆㄇㄈ）配列で、読みを音節ごとに入力する。

- 注音記号は標準キーボードの割り当て（`w`=ㄊ、`9`=ㄞ など）
- 声調は `Space`=一声、`6`=二声、`3`=三声、`4`=四声、`7`=軽声
- 声調で音節が閉じ、読み全体を単語リストと照合する
- 全体一致が無いときは、音節列を単語に分割した候補も出す
- 単語のコストに加えて、直前の語との共起（bigram）も見る
- 語列を複数集め、点数の高い順に候補にする
- 例: `ji3g4go6` → 我是誰、`w8 g4go6` → 他是誰
- 候補は最大8語。`Tab` / `↑↓` で選択、`Space` / `Enter` で確定
- `Backspace` はキー履歴を1つ戻す
- `Esc` は組成を取り消す

実装は `src/zh.c`。テストは `tests/test_zh.c`。単語リストは
`data/zh_tw_words.tsv`（1,000 語）から `tools/gen_zh_tw_words.py` で生成する。
文脈は `data/zh_tw_bigrams.tsv`（286 組）の共起を
`tools/gen_zh_tw_bigrams.py` で取り込む。声調省略は未対応（倉頡は `zh-HK`）。

## 中国大陸の拼音

中国大陸向けに、声調なしの小文字 ASCII 拼音で入力する。

- `nihao` → `你好`、`zhongguo` → `中国`
- 音節ごとに任意で声調数字 `1`–`5` を付けられる
  - `ni3hao3`、`zhong1guo2`、`xie4xie5`
  - 声調パターンが一致する候補を先に並べる
- `woaibeijing` → `我爱北京` のように単語分割もする
- `shaanxi` → `陕西`、`shanxi` → `山西` のように綴りで区別する
- `nage` のように同音の語は候補に並ぶ
- 入力全体の一致を優先し、無いときは単語列を複数作って比べる
- 単語のコストに加えて、直前の語との共起（bigram）も見る
  - `woshishui` → 我是谁、`tashishui` → 他是谁
  - `womenyiqiquxuexiao` → 我们一起去学校
- 完全一致が無いときは、あいまい拼音でもう一度探す
  - `z/zh`、`c/ch`、`s/sh`
  - `an/ang`、`en/eng`、`in/ing`
  - 音節頭の `n` / `l` / `r`
- `n/l/r` は語中の各音節で個別に置き換えられる
  - `len` → 人、`liunai` → 牛奶、`lelao` → 热闹
- 候補は最大8語。`Tab` / `↑↓` で選択、`Space` / `Enter` で確定
- 句読点は候補を確定してからエディタに渡す
- `Backspace` は1文字戻し、`Esc` は組成を取り消す

実装は `src/zh_cn.c`。テストは `tests/test_zh_cn.c`。単語リストは
`data/zh_cn_words.tsv`（1,048 語、簡体字）から
`tools/gen_zh_cn_words.py` で生成する。文脈は `data/zh_cn_bigrams.tsv`
（306 組）の共起を `tools/gen_zh_cn_bigrams.py` で取り込む。声調は候補の
優先順位に使う。`f/h` などのあいまい拼音は未対応。

## 中国語（香港）の倉頡

Unicode Unihan の `kCangjie` から作った文字表を使う。

- 1〜5 文字の倉頡コードを入力
- 前方一致する文字を最大8候補
- `Tab` / `↑↓` で選択、`Space` / `Enter` で確定
- `Backspace` はコードを1文字戻す
- `Esc` は入力を取り消す

実装は `src/cangjie.c`。生成は `tools/gen_cangjie.py`、データは
`src/cangjie.inc`（20,943字）。

## 辞書パス

`sgime_config_t.dict_path` で言語ごとの辞書を指定する。NULL なら
`sgime_language_info()` の `dict_path`（日本語は
`S:/SystemFiles/SgnanoIME/sgnanoime.dic`）を使う。

日本語の辞書を開けない場合、`sgime_create()` は失敗せず
`sgime_kana_only()` が true になる。`sgime_convert()` は組成をそのまま
1 候補として返すので、画面は「辞書なし: かな入力のみ」を出せばよい。

## 言語を足す手順

1. `include/sgnanoime.h` の `sgime_lang_t` に ID を足す。
2. `src/lang.c` の `g_languages[]` に情報を足す。
3. `sgime_lang_driver_t` を実装する。入力・変換・確定だけをまず動かし、
   学習・ユーザー辞書・文節は後から足せる。
4. `sgime_lang_driver_for()` に分岐を足す。
5. `tests/test_api.c` に「辞書なしで生成」「変換の最小動作」を足す。
6. 文字コードは UTF-8。辞書の読みは言語ごとに別形式でよい。

## 画面側（textsim）

`--lang ja|en|ko|zh-TW|zh-CN`（`zh` は `zh-TW`、`zh-Hans` は `zh-CN` の
別名）で起動時の言語を選べる。既定は `ja`。画面の About に
`ime_language_name()` と `ime_engine_name()` を出す。タイトル行の IME 表示は
日本語なら `あ` / `カ` / `漢`、英語は補完オンで `予`、韓国語は `한`、
中国語（台湾）は `注`、中国語（大陸）は `拼`、IME オフは `A`。
