# SGNANO SGX アプリ向け IME 組み込みガイド（ABI 5.9 / 5.30 / 5.35）

対象: sgnano α3 ファームウェア（SGX ABI 5.9 / 5.30 / 5.35） / 作成日: 2026-12-05

本書は、SGX（C/C++）アプリケーションへ日本語・多言語 IME（`SgnanoIME`）を組み込む方法をまとめた開発ガイドです。テキスト面を使う簡易組み込み（ABI 5.9）と、フレームバッファ上で文節ハイライト・候補窓を自前描画する本格的な組み込み（ABI 5.30 / 5.35、日本語ワープロ `apps/fumit/fumit.c` での実証パターン）の双方を解説します。

---

## 1. 組み込み方式の選び方

| 方式 | 必要 ABI | 適したアプリ | 仕組み |
|---|---|---|---|
| テキスト面お任せ方式 | 5.9 | テキスト画面（モード 0 / 1 / 5）を使うツール・表計算・シェル | `ime_key()` で入力を渡し、`ime_draw(col, row, max, attr)` にインライン表示と候補窓の描画をすべて任せる |
| FB 自前描画（文全体） | 5.30 | グラフィック画面（モード 2 / 4 等）を使うアプリ（後方互換） | `ime_preedit()` と `ime_candidate_*()` を読み、アプリ自身の描画関数（`gfx_*` 等）で描く |
| FB 自前描画（文節＋候補窓） | **5.35** | エディタ・ワープロ（Fumit 等） | `ime_bunsetsu_*()` で文節ごとのハイライトを描き、`ime_view_*()` でファイラーと同じ小窓（5 件）／「→→→」／大窓（2 列 × 8 行）をそのまま描く |

### ABI 5.35 の実行時判定

ABI 5.30 環境でも動くように後方互換を保つ場合は、`api->size` で `ime_view_window` フィールドの存在を判定します。

```c
static bool ime_has_view(const sgx_api_t *api) {
    return api->size >= offsetof(sgx_api_t, ime_view_window)
                      + sizeof(api->ime_view_window);
}
```

---

## 2. SGX IME API リファレンス

### 2.1 ABI 5.9（基本入力・状態・テキスト面描画）

```c
int         (*ime_key)(int key, char *commit, unsigned n);
bool        (*ime_on)(void);
bool        (*ime_composing)(void);
unsigned    (*ime_draw)(unsigned col, unsigned row, unsigned max, uint32_t attr);
const char *(*ime_state)(void);
void        (*ime_cancel)(void);
```

- **`ime_key(key, commit, n)`**: キーを IME へ渡します。冒頭で `commit[0] = '\0'` を設定し、`SGX_KEY_IME`（Ctrl+Space）で IME のオン／オフを切り替えます（オフ時は未確定文字列を `commit` へフラッシュして `1` を返します）。IME オン時はまずファイラーと同じ候補窓操作（`Space` 変換、`↑`/`↓` 選択、`Shift+←`/`→` 文節伸縮、`Enter` 確定、`Esc` 取消）を処理し、消費または `commit[0] != '\0'` なら `1`、未使用なら `0` を返します。
- **`ime_on()` / `ime_composing()`**: IME がオンか／未確定の組成文字列があるかを返します。
- **`ime_state()`**: ステータスバー用の短いモード文字列（`"A"`, `"あ"`, `"カ"`, `"英"`, `"한"`, `"漢"` 等）を返します。
- **`ime_draw(col, row, max, attr)`**: テキスト面へインライン表示と候補窓を描画し、使用桁数を返します（グラフィック面の自前描画アプリでは呼びません）。
- **`ime_cancel()`**: 組成中の文字列と候補窓を破棄します（画面遷移やアプリ終了時に呼ぶと安全です）。

### 2.2 ABI 5.30（自前描画・文全体候補）

```c
int         (*ime_candidate_count)(void);
const char *(*ime_candidate)(int index);
int         (*ime_selected_candidate)(void);
int         (*ime_select_candidate)(int index);
bool        (*ime_converting)(void);
const char *(*ime_preedit)(void);
```

- `ime_preedit()` は組成中の文字列（変換中は選択中の候補文字列）を UTF-8 で返します。
- `ime_candidate_*()` は文全体の変換候補リストを返します。

### 2.3 ABI 5.35（文節と候補窓ビュー）

```c
#define SGX_IME_SMALL_N 5   /* items per page in small window */
#define SGX_IME_BIG_N   16  /* items per page in big window (2 cols x 8 rows) */

int         (*ime_bunsetsu_count)(void);
int         (*ime_bunsetsu_selected)(void);
const char *(*ime_bunsetsu_text)(int index);
int         (*ime_view_count)(void);
const char *(*ime_view_item)(int index);
int         (*ime_view_selected)(void);
int         (*ime_view_select)(int index);
int         (*ime_view_window)(void);
```

| 関数 | 戻り値と意味 |
|---|---|
| `ime_bunsetsu_count()` | 変換中（かつ予測でない）の文節数。変換前・予測中は `0` |
| `ime_bunsetsu_selected()` | 現在選択中の文節番号（`-1` = 文全体）。文節数 0 なら `-1` |
| `ime_bunsetsu_text(i)` | 文節 `i` の現在の表記文字列（範囲外は `NULL`） |
| `ime_view_count()` | `ime_key()` が動かしている候補一覧の件数（**変換直後に先頭文節を選択・同期する副作用あり**） |
| `ime_view_item(i)` | 候補 `i` の UTF-8 文字列（範囲外は `NULL`） |
| `ime_view_selected()` | 選択中候補のインデックス（候補なしは `-1`） |
| `ime_view_select(i)` | マウスや数字キー等で候補 `i` を直接選択し、選択後のインデックスを返す |
| `ime_view_window()` | 窓の状態: `0` = 窓なし、`1` = 小窓（5 件＋続きがあれば「→→→」）、`2` = 小窓で「→→→」を選択中、`3` = 大窓（16 件・2 列 × 8 行） |

---

## 3. 実装パターン（Fumit での実証コードに基づく）

### 3.1 キー入力ループの優先順（重要）

**組成中（`ime_composing() == true`）は、`Esc` や `F` キー等のアプリショートカットより先に `ime_key()` へ渡す**ことが最重要です。こうしないと、変換取消のつもりで押した `Esc` がアプリ終了や画面遷移に奪われます。

```c
char commit[256];
int k = api->key();
if (k >= 0) {
    k &= 0x7FFF;
    /* 1. While composing, let IME consume keys BEFORE Esc / shortcuts */
    if (api->ime_composing()) {
        if (api->ime_key(k, commit, sizeof commit)) {
            if (commit[0]) insert_utf8(commit);
            redraw();
            continue;
        }
    }
    /* 2. Application shortcuts (Esc, F2..F8, Ctrl+Z, ...) */
    if (handle_app_shortcut(k)) continue;

    /* 3. Non-composing input: pass to IME first (Ctrl+Space, kana start) */
    if (api->ime_key(k, commit, sizeof commit)) {
        if (commit[0]) insert_utf8(commit);
        redraw();
        continue;
    }
    /* 4. Direct ASCII / cursor / editing keys */
    handle_edit_key(k);
}
```

### 3.2 文節ごとのハイライト描画（1 フレーム目の同期ポイント）

変換開始（`Space` 押下）直後の 1 フレーム目で文節 0 が確実に強調表示されるよう、**`ime_bunsetsu_count()` を読む前に必ず `ime_view_count()` を 1 回呼んで内部状態を同期**させます（呼ばないと 1 フレーム目だけ `sb == -1` になり、色地と候補窓が食い違います）。

```c
static void draw_ime_preedit(const sgx_api_t *api, int x, int y) {
    if (!api->ime_composing()) return;
    bool has_v = ime_has_view(api);
    if (has_v) (void)api->ime_view_count();   /* sync bunsetsu 0 on frame 1 */

    int nb = has_v ? api->ime_bunsetsu_count() : 0;
    if (nb > 0) {
        int sb = api->ime_bunsetsu_selected();
        for (int b = 0; b < nb; b++) {
            const char *s = api->ime_bunsetsu_text(b);
            if (!s) continue;
            bool selected = (b == sb);
            x = draw_cells_underlined(x, y, s, selected);
        }
    } else {
        const char *pre = api->ime_preedit();
        if (pre && pre[0]) draw_cells_underlined(x, y, pre, false);
    }
}
```

### 3.3 小窓・大窓（2 列 × 8 行）と「→→→」の描画

`ime_view_window()` の戻り値 `win`（0〜3）に応じて、小窓（5 件＋必要なら「→→→」行）または大窓（16 件・2 列 × 8 行）を描画します。大窓では左列の長い候補が右列へはみ出さないよう、**列ごとに `gfx_clip()` を掛けて最後に全画面へ戻す**のがポイントです。

```c
static void draw_ime_window(const sgx_api_t *api, int status_y) {
    bool v   = ime_has_view(api);
    int  n   = v ? api->ime_view_count() : api->ime_candidate_count();
    if (n <= 0) return;
    int  sel = v ? api->ime_view_selected() : api->ime_selected_candidate();
    int  win = v ? api->ime_view_window() : 1;
    if (win == 0) return;

    bool big  = (win == 3);
    int  per  = big ? SGX_IME_BIG_N : (v ? SGX_IME_SMALL_N : 8);
    int  base = (sel >= 0 ? (sel / per) * per : 0);
    bool more = !big && v && (n > SGX_IME_SMALL_N);
    int  rows = big ? 8 : (per + (more ? 1 : 0));

    int bx = 8, bw = 624, bh = rows * 17 + 8, by = status_y - 4 - bh;
    draw_box(bx, by, bw, bh);

    int colw = big ? (bw / 2) : bw;
    for (int k = 0; k < per; k++) {
        int idx = base + k;
        if (idx >= n) break;
        int col = big ? (k / 8) : 0;
        int row = big ? (k % 8) : k;
        int cx = bx + 4 + col * colw;
        int cy = by + 4 + row * 17;
        const char *txt = v ? api->ime_view_item(idx) : api->ime_candidate(idx);
        bool hi = (idx == sel && win != 2);
        api->gfx_clip(SGX_GFX_FB, cx, cy, cx + colw - 8, cy + 17);
        draw_candidate_row(cx, cy, k + 1, txt, hi);
    }
    if (more) {
        int cy = by + 4 + per * 17;
        api->gfx_clip(SGX_GFX_FB, bx + 4, cy, bx + bw - 4, cy + 17);
        draw_more_row(bx + 4, cy, sel + 1, n, win == 2); /* "->->-> sel/n" */
    }
    api->gfx_clip(SGX_GFX_FB, 0, 0, 640, 480);           /* restore clip */
}
```

### 3.4 よくある落とし穴とチェックリスト

- **終了・画面切替時の後始末**: IME が組成中のまま別ビューへ移ったり終了したりする場合は `api->ime_cancel()` を呼ぶか、事前に `ime_key(SGX_KEY_IME, ...)` で確定処理を行ってください。
- **USB キーボードの `Shift+←`/`→`**: ファーム側（`src/sgx/sgx.c`）が `ime_key()` 内で Shift 押下状態を自動検出し、文節伸縮キーへ変換して渡します。アプリ側で特別な修飾キー加工は不要です。
- **1 行入力欄（ダイアログ等）への組み込み**: Fumit の binder 題名編集のように、短い入力欄でもメインループと同じ順序（`ime_key` 最優先 → `Enter`/`Esc`/`BS` → 通常文字）を守ればそのまま文節変換・候補窓が使えます。
