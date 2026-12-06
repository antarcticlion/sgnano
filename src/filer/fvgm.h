// ファイラーの VGM / VGZ プレイヤー（2026-11-09、ユーザー指示: ファームにビルトイン）。
// 外部の vgmplay.sgx（ファームの音楽の口を呼ぶだけの SGX）の代わりに、ファイラーの中で同じ music_* を使って窓を出す。
// Space 一時停止、+/- 音量、m Music.cfg の再読込、ESC / q で止めて閉じる。鳴らす間は FB を隠す（SMF プレイヤーと同じ）。
#ifndef SGNANO_FILER_FVGM_H
#define SGNANO_FILER_FVGM_H

#include <stdbool.h>
#include <stdint.h>

bool fvgm_open(const char *path, const char *name, uint32_t size,
               const char **why); // path は絶対パス
bool fvgm_active(void);
bool fvgm_mode7(
    void); // モード 7 のスペクトログラム中（ファイラーは一覧を描かない）
bool fvgm_key(int key); // 開いている間はキーを全部取る
void fvgm_app_time(void);
bool fvgm_take_dirty(void);
void fvgm_draw(void);
bool fvgm_closed(void); // 閉じた（1 度だけ true。ファイラーは一覧を読み直す）

#endif
