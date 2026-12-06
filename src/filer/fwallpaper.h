// ファイラーの壁紙読み込み・描画（2026-11-24）。
// S:/SystemSettings/SystemSettings.cfg の wallpaper= / wallpaper_dim= を参照し、
// 起動直後・モード 2 フレームバッファ再取得時・設定変更時に FB ページ 0 へ PNG を描画する。
// 未設定時は黒地。減光度合い（0〜100%、既定 50%）を適用して文字の視認性を保つ。
#ifndef SGNANO_FILER_FWALLPAPER_H
#define SGNANO_FILER_FWALLPAPER_H

#include <stdbool.h>

void fwp_request(void); // 壁紙の再描画を要求する（次の filer_work で実行）
void fwp_on_drive_change(
    void);           // USB ドライブが増えたとき（未到達だった壁紙を再試行）
bool fwp_want(void); // filer_work が呼ぶべきか
void fwp_work(void); // 壁紙を読み込んで FB ページ 0 へ描画（filer_work から）

#endif
