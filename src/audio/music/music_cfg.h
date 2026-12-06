// 音楽の MIX の設定（2026-11-08）。S:/SystemSettings/Music.cfg を読み、YM2203 の SSG と SN76489 の大きさを決める。
// 設定は ABI 4.5 の music_settings_reload からいつでも読み直せる（鳴っている VGM にも次の塊から効く）。
#ifndef MUSIC_CFG_H
#define MUSIC_CFG_H
#include <stdbool.h>

#define MUSIC_CFG_PATH "S:/SystemSettings/Music.cfg"

void music_cfg_init(void); // 起動時: 既定値（SSG 76%、SN76489 50%）を入れる
int music_cfg_reload(
    void); // ファイルを読む（読み取りだけ）。0 = 読めた、負 = 読めない（今の値のまま）
void music_cfg_ensure_default(
    void); // S: に無ければ見本を書く。**ファイラーのアプリ時間からだけ呼ぶ**
unsigned music_cfg_ssg_pct(void); // いまの YM2203 SSG の大きさ（%）
unsigned music_cfg_sn_pct(void);  // いまの SN76489 の大きさ（%）
unsigned music_cfg_vgm_gain(
    void); // 1 本に混ぜた VGM 全体の固定ゲイン（0〜100。既定 80。2026-11-10）

#endif
