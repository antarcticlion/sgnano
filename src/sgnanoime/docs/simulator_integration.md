# テキスト画面シミュレータへの接続

> **2026-11-02 追記**: 統合済み。日本語エンジンは **Jinenjyo** で、
> `--lang ja|en|zh|ko` の言語ドライバを持つ。以下の「これから」は当時の
> 仕様。現在のビルドは `sgnano_textsim/README.md` を参照。

対象: `../sgnano_textsim`（Qt のホストアプリ。sgnano の 80x30 テキスト画面を模す）
状態: **シミュレータ側は他のエージェントが制作中。こちらからは書き込まない。**
この文書は、解放されたときにそのまま繋げるための仕様と手順。

ホスト用の見本は `demo/textedit.c`。ANSI ターミナルで同じ流れを動かす。

## シミュレータの前提（分かっていること）

- `sgnano_textsim` は Qt6 のホストアプリ。画面は 80 x 30 セル、8 x 16 ドット、PC-98 16 色
- テキスト面の口: `text_put(col,row,cp,attr)` / `text_puts` / `text_puts_clip` /
  `text_clear_row` / `text_get_raw` / `text_put_raw`
- エディタは `src/host/fedit.c`。行は
  - 0: タイトル
  - 1: 桁の目盛り
  - 2..27: 本文
  - 28: 知らせ（`ROW_MSG`）
  - 29: ファンクションキー（`ROW_KEYS`）
- `src/host/ime.c` は今はローマ字→かなだけ。ここを sgnanoime のアダプタに替える
- フォントは sgnano の EmbUniFontUni（5万文字以上、Unicode のユーザー定義領域あり）
- ホストの S: は `SGNANOIME_SD_ROOT`（例: `sgnano_textsim/sd`）に写す

## 役割

- **IME**: 組成（かな）・候補・文節・確定・学習・ユーザー辞書
- **エディタ**: 文書バッファ・カーソル・画面
- **シミュレータ**: テキスト画面・キー入力・フォント

IME は文書を持たない。`sgime_preedit()` の文字列を画面のカーソル位置に
下線付きで出し、確定したらエディタが文書に挿入する。

## 画面の約束（ユーザー決定）

1. **変換候補は画面の一番下の行（ROW_KEYS = 29）に出す。**
   - 変換中だけ `put_candidates()` に差し替える
   - 変換が終わったら `put_fkeys()` に戻す（元の行に戻る）
   - 候補は 80 桁に切る。入りきらない分は次の候補送りで見せる
2. **文節の選択を入れる。**
   - 変換中は ROW_MSG（28）に `文節: 今日は | 良い | 天気ですね` を出す
   - 選択中の文節を反転
   - ←→ で文節を移動、Shift+←→ で文節の右端を増減、↑↓ / Tab / Space で候補
3. **操作感は DOS ATOK に寄せる。**
   - Space: 変換 / 次の候補
   - Enter: 確定（未変換なら改行）
   - ←→: 前/次の文節
   - ↑↓: 文節候補の前/次（文節選択中）
   - Esc: 変換を取り消す
   - BS: 変換中は取り消し、未変換は 1 文字消す
   - Ctrl-U: いまの語をユーザー辞書へ
4. **ユーザー辞書は編集画面から足せる。**
   - まずは Ctrl-U のクイック追加
   - 変換中なら「読み + 選択中の表記」、未変換なら「読み + 組成」
   - `S:/SystemSettings/SgnanoIME/user.tsv` に保存
   - 一覧・削除・POS 指定の画面は後で
5. **フォントに無い字は後で。**
   - 5万文字以上のグリフと Unicode ユーザー定義領域がある
   - 無い字の代替表示（□ など）は、シミュレータ側の `host_font_glyph` が
     false のときに決める

## エディタのループ（擬似コード）

```c
for (;;) {
    key = simulator_wait_key();

    if (key == CTRL_Q) break;

    if (key == ENTER) {
        if (sgime_is_converting(ime) || sgime_preedit(ime)[0]) {
            char s[512];
            snprintf(s, sizeof s, "%s", sgime_preedit(ime));
            sgime_key(ime, SGIME_KEY_ENTER);
            editor_insert(s);
        } else {
            editor_insert("\n");
        }
    } else if (key == BACKSPACE) {
        if (sgime_is_converting(ime) || sgime_preedit(ime)[0])
            sgime_key(ime, SGIME_KEY_BACKSPACE);
        else
            editor_backspace();
    } else if (key == SPACE) {
        if (sgime_is_converting(ime)) {
            if (sgime_bunsetsu_selected(ime) >= 0)
                sgime_bunsetsu_candidate_next(ime);
            else
                sgime_key(ime, SGIME_KEY_SPACE);
        } else if (sgime_preedit(ime)[0]) {
            sgime_convert(ime);
        } else {
            editor_insert(" ");
        }
    } else if (key == LEFT || key == RIGHT) {
        if (sgime_is_converting(ime))
            key == LEFT ? sgime_bunsetsu_prev(ime) : sgime_bunsetsu_next(ime);
        else
            editor_move_cursor(key);
    } else if (key == UP || key == DOWN) {
        if (sgime_is_converting(ime)) {
            if (sgime_bunsetsu_selected(ime) >= 0)
                key == UP ? sgime_bunsetsu_candidate_prev(ime)
                          : sgime_bunsetsu_candidate_next(ime);
            else
                sgime_key(ime, key == UP ? SGIME_KEY_PREV : SGIME_KEY_NEXT);
        } else {
            editor_move_cursor(key);
        }
    } else if (key == CTRL_U) {
        if (sgime_preedit(ime)[0]) {
            sgime_user_add(ime, sgime_reading(ime), sgime_preedit(ime),
                           "名詞/普通名詞", 3000);
            sgime_user_save(ime);
        }
    } else {
        sgime_key(ime, key);
    }
    editor_draw(ime);
}
```

`sgime_key()` は `SGIME_EVENT_CONVERTED` / `COMMITTED` / `CANCELLED` を返す。
確定の文字列は **Enter を渡す前に** `sgime_preedit()` で取る
（`sgime_key(ENTER)` の後は組成が消えるため）。

## 画面の出し方

```
+--------------------------------------------------+
| 文書（カーソル位置に組成を下線で重ねる）          |
|                                                  |
+--------------------------------------------------+
| 文節: 今日は | 良い | 天気ですね   ← ROW_MSG(28) |
+--------------------------------------------------+
| 今日は 教派 経は 峡は きょうは 鏡歯 ... ← ROW_KEYS(29) |
+--------------------------------------------------+
```

- 組成: `sgime_preedit()`。変換中は選択候補の表記が返る
- 候補: `sgime_candidate_count()` / `sgime_candidate(i)` / `sgime_selected_candidate()`
- 文節: `sgime_bunsetsu_count(ime, selected)` / `sgime_bunsetsu_span()` /
  `sgime_bunsetsu_text()` / `sgime_bunsetsu_selected()`
- 文節の候補: `sgime_bunsetsu_candidate_count()` /
  `sgime_bunsetsu_candidate(i)` / `sgime_bunsetsu_candidate_selected()`
- 読み: `sgime_reading()`
- 状態: `sgime_is_converting()`
- 版: `sgime_version_string()`、`sgime_dict_revision(dict)`

## キーの対応（DOS ATOK 風）

| シミュレータのキー | IME / エディタ |
|---|---|
| 英数字・記号 | `sgime_key(ime, ch)`（ローマ字） |
| かな（直接入力） | `sgime_key(ime, cp)` |
| Space | 変換 / 次の候補（文節を選んでいればその文節） |
| Enter | 確定。未変換なら改行 |
| ← / → | 前の文節 / 次の文節 |
| Shift+← / Shift+→ | 文節選択中は右端を 1 語縮める / 広げる。文全体は前 / 次の候補 |
| ↑ / ↓ | 文節候補の前 / 次（文節選択中）。文全体では使いません |
| Tab | 組成中は変換開始。変換中は次の候補 |
| Shift+Tab | 前の候補 |
| Backspace | 変換中は取り消し、未変換は 1 文字消す |
| Esc | 変換を取り消す。未変換なら組成を捨てる |
| Ctrl-U | いまの語をユーザー辞書へ |
| F6 / F7 | ひらがな / カタカナ（表示） |
| Ctrl-Space / F12 | IME のオン・オフ |
| Ctrl-Q | エディタを終わる |
| Ctrl-S / F2 | 文書を保存 |

シミュレータのキーコードが `Machine::KEY_*` のような独自番号なら、
`sgime_key()` に渡す前に ASCII / Unicode に直す表を作る。

## 学習

- 起動時: `load_learning = true`
- 確定のたび: IME が重みを更新
- 終了時: `sgime_learn_save(ime)`
- 自動保存: `autosave_learning = true` なら 16 回の確定ごと
- 保存先: `S:/SystemSettings/SgnanoIME/learn.dat`

## ユーザー辞書

- 保存先: `S:/SystemSettings/SgnanoIME/user.tsv`
- 形式: `読み<TAB>表記<TAB>品詞<TAB>コスト`
- 追加: `sgime_user_add(ime, reading, surface, pos, cost)`
- 保存: `sgime_user_save(ime)`
- 一覧・削除: `sgime_user_count` / `sgime_user_reading` / `sgime_user_surface` /
  `sgime_user_remove`
- 編集画面の最初の版は Ctrl-U のクイック追加だけ。一覧・削除は後で

## シミュレータ側に必要な口

1. テキスト画面の 1 文字出力（UTF-8、全角/半角の桁数指定）
2. 属性（下線・反転・色）とカーソル
3. キー入力（押した・離した、修飾キー）
4. フレームの終わり（vsync 相当）
5. ファイル（S: の読み書き。ホストなら `sgime_io_host_open(root)`）

## 統合の手順（解放後）

1. `sgnano_textsim/CMakeLists.txt` に `../sgnano_ime` を `add_subdirectory` し、
   `sgnanoime` をリンクする
2. `SGIME_BUILD_TESTS=OFF`, `SGIME_HOST_BUILD=ON` にする
3. `SGNANOIME_SD_ROOT` を `sgnano_textsim/sd` に定義し、
   `../sgnano_ime/data/sgnanoime.dic` を
   `sd/SystemFiles/SgnanoIME/sgnanoime.dic` にコピーする
4. `src/host/ime.c` を sgnanoime のアダプタに替える
5. `src/host/fedit.c` の `ROW_KEYS` / `ROW_MSG` を上の画面の約束に合わせる
6. `src/main.cpp` で `ime_init()` / `ime_shutdown()` を呼ぶ
7. `tests/test_kana_ime.cpp` を新しい API に合わせる
8. Windows ビルド（`scripts/build_windows_cross.sh`）も確認する

## 最初に確かめること

- [ ] `kanji` + Space + Enter で「漢字」が文書に入る
- [ ] `きょうはいいてんきですね` + Space で「今日は良い天気ですね」
- [ ] 候補が画面最下行に出て、確定後にファンクションキーへ戻る
- [ ] 文節行が「今日は / 良い / 天気ですね」になり、←→ で選べる
- [ ] 文節を選んで Space / Tab でその文節の候補を送れる
- [ ] Shift+→ / Shift+← で文節の右端を 1 語広げる / 縮められる
- [ ] Ctrl-U でユーザー辞書に追加でき、`user.tsv` に残る
- [ ] BS で変換を取り消し、組成の 1 文字を消せる
- [ ] 確定後に `learn.dat` が更新され、再起動後も候補順が変わる
- [ ] 画面の桁数（全角 2 桁）とカーソル位置がずれない
- [ ] 未変換の Backspace で UTF-8 の 1 文字が正しく消える
- [ ] フォントに無い字は □ などで出る（決めたら）

## まだ決めていないこと

- 文節の縮小（Shift+←→ の「狭める」側。いまは広げるだけ）
- ユーザー辞書の追加時の POS 指定画面（一覧・削除は F8 で実装済み）
- カタカナ・半角カナ・英数モードの切り替え（F8〜F10 など）
- 候補が多いときのスクロール（1 行に 80 桁を超えるとき）
- フォントに無い字の代替表示
