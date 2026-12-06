// ファイラー: いま見えている画面（FB・ローレゾ・テキスト・カーソルを合成したもの）を PNG で保存する。
// 2026-10-29 に Alt+PrintScreen へ一本化。説明は fshot.c
#ifndef SGNANO_FILER_FSHOT_H
#define SGNANO_FILER_FSHOT_H

#include <stdbool.h>

bool fshot_start(
    const char *cwd,
    const char **
        why); // アプリ時間に。cwd = いまのフォルダ（"A:/dir"）。画面の写しを始める
bool fshot_start_ex(
    const char *cwd, bool silent,
    const char *
        *why); // silent=true: 実行中アプリ用（進捗窓を出さず画面を汚さない）
bool fshot_active(void);
void fshot_app_time(void); // アプリ時間に毎フレーム: 組み立てる
bool fshot_take_dirty(void);
void fshot_draw(void); // 窓とプログレスバー
bool fshot_result(
    bool *ok, char *text,
    unsigned n); // 終わったら 1 度だけ true（FB を戻して置き場を返す）
extern volatile bool
    fshot_want;        // filer_work はこれを見てから fshot_work を呼ぶ
void fshot_work(void); // 開始後の長い仕事（書く。中で app_yield）

#endif
