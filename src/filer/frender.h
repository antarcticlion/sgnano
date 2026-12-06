// ファイラー: 選んだ VGM/VGZ を 96kHz/24bit WAV に書き出す（2026-11-09、ユーザー指示: Alt+F8）。
// 書き出しは音楽の口（music_render_wav）を別のタスクで回し、進み具合を窓に出す。ESC で止める。
#ifndef SGNANO_FILER_FRENDER_H
#define SGNANO_FILER_FRENDER_H

#include <stdbool.h>

bool frender_start(const char *in_path, const char *out_path,
                   const char **why); // 断ったら false と理由
bool frender_active(void);
void frender_app_time(void);
bool frender_take_dirty(
    void); // 窓を描き直す必要がある（進みが変わった。1 度だけ true）
void frender_draw(void);
bool frender_key(int key); // 窓が開いている間のキー（true = 取った）
bool frender_closed(
    void); // 閉じた（1 度だけ true。ファイラーは一覧を読み直す）
bool frender_result(
    char *out,
    unsigned
        n); // 閉じたときの「WAV 書き出し: ... 合計 ...」を 1 度だけ返す（2026-11-09）

#endif
