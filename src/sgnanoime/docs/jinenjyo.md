# Jinenjyo（自然薯）— 日本語変換エンジン

`sgnanoime` の日本語カナ漢字変換エンジンの名前を **Jinenjyo（自然薯）** と
する。`libsgnanoime.a` 全体は「IME の器」で、その中の日本語バックエンドが
Jinenjyo である。

## いまの範囲

- ローマ字 → ひらがな / カタカナ
- 連文節変換（文全体のラティス + Viterbi）
- 文節選択、文節候補、Shift+←→ による文節の拡張
- 学習（語・連接、S: の `learn.dat`）
- ユーザー辞書（`user.tsv`）
- 読みの前方一致予測（2 かな以上、最大 8 語、`F9` でオン・オフ）
- 辞書は UniDic CWJ / CSJ から生成した `sgnanoime.dic`

## 前方一致予測

入力中の読み（かな）を辞書の読みインデックスで前方一致検索し、候補を
最大 8 語出す。通常の文節変換とは別の状態で、入力中の読みはそのまま
表示する。

- 候補は `Tab` / `↑` / `↓` で選び、`Enter` で確定
- `Space` は予測を捨てて通常の文節変換へ
- `Esc` は予測だけを閉じ、入力中の読みは残す
- 候補の順位は「読みが一致する語 → 読みの延長が短い語 → コスト」
- `F9` でオン・オフ（既定はオン）
- カタカナ入力モードでは予測しない

実機では辞書が USB 上にある。`sgime_storage_t` のランダム読み出し
（4KiB ページキャッシュ）を使えば、辞書全体を RAM に載せずに予測できる。

## 名前の使い分け

| 名前 | 指すもの |
|---|---|
| `sgnanoime` | 言語に依存しない IME の器（公開 API、辞書の口、学習の器） |
| **Jinenjyo** | 日本語バックエンド（`jinenjyo_*`、`src/sgime.c` の日本語処理） |
| `libsgnanoime.a` | 上記をまとめた静的ライブラリ |

公開 API では `sgime_engine_name(SGIME_LANG_JA)` が `"Jinenjyo"` を返す。
言語情報の `name` は `"日本語 (Jinenjyo)"`。

## これから

- 日本語辞書を IPA / MeCab / SudachiDict と組み合わせる
  （`docs/dictionaries/`）
- 文節の自然さを上げるために、辞書の連接コストだけでなく文節境界の
  モデルを入れる
- 文脈による次の語の予測（bigram 学習を使う）
- 中国大陸の拼音（`zh-CN`）は台湾の注音とは別のバックエンドへ

Jinenjyo の内部構造は `docs/languages.md` と `docs/dictionaries/README.md` を
参照。
