// 音楽の口（2026-11-07、ユーザー指示: VGM / VGZ と MP3 / OGG のインタフェースを ABI に出す。あとで mruby・MicroPython・SG BASIC にも）。
// ファイルを 1 曲、裏のタスク（M33BEATOS の "music"、優先度 9 = 言語のタスクと同じ。アプリ・USB より下）で鳴らす。形式は中身から見分ける:
//   MP3 / Ogg Vorbis（サブプロジェクト sgnano-audio のデコーダ）・WAV（PCM 8 / 16 / 24 / 32 ビット、24-in-32 を含む）: ポート 0 のストリームへ本来の速さで
//   VGM / VGZ（vgm_engine.c）: チップごとにポート 0 から順に（最大 4）、44.1kHz で
// 呼び手は SGX・言語のタスク（関所の中で動く。FB を出したままでも、取得の間は待たされるだけ）。プログラムが終わるときに止める
#ifndef MUSIC_H
#define MUSIC_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { MUSIC_IDLE = 0, MUSIC_PLAYING, MUSIC_PAUSED, MUSIC_ENDED, MUSIC_ERROR };
enum {
    MUSIC_FMT_NONE = 0,
    MUSIC_FMT_MP3,
    MUSIC_FMT_OGG,
    MUSIC_FMT_WAV,
    MUSIC_FMT_VGM
};
#define MUSIC_F_NOCOPY                                                         \
    0x0100u // music_play_mem: 呼び手の置き場（PSRAM）を写さずに使う。止めるまで返さないこと（2026-11-13）
#define MUSIC_F_LOOP                                                           \
    0x0001u // くり返す（VGM はループの点からいつまでも、ほかは頭から）。無ければ VGM は 2 回まわして終わる

typedef struct {
    uint8_t state;  // MUSIC_*
    uint8_t format; // MUSIC_FMT_*
    uint8_t voices; // 使っているポートの数（0 から順に）
    uint8_t loops;  // まわった回数
    uint32_t rate;  // 標本の速さ（VGM は 44100）
    uint32_t chips; // VGM のチップ（vgm_engine.h の VGM_CHIP_*）
    uint32_t pos_ms,
        len_ms; // 経過・長さ（長さが分からなければ 0。VGM は 2 回まわしの長さ）
    uint16_t load_pct; // 作るのにかかった時間 / 曲の時間（%）
    uint16_t underruns;
    char title[96], game[96], system[64],
        author[64]; // VGM の GD3（UTF-8）。ほかはファイルの名前を title に
    char
        error[64]; // state = MUSIC_ERROR のとき、または music_play が断った理由
} music_info_t;

void music_init(void); // 起動時に 1 回（ロックを作る）
int music_play(const char *abs_path, unsigned flags);
int music_play_mem(
    const void *data, uint32_t len,
    unsigned
        flags); // メモリの VGM / VGZ（中身は写す。2026-11-13、Doom の OPL2）  // 0 = 始めた、負 = 断った（理由は music_info の error）。鳴っていれば止めてから
void music_stop(void);
bool music_is_paged(
    void); // ページで引いて鳴らしている（止めるのは別のタスクから。2026-11-16）
void music_pause(bool pause);
#define MUSIC_VOL_MAX 254u // 音量の上限（127 = 100%、254 = 200%。2026-11-14）
void music_volume(unsigned vol); // 0..254（既定 127 = 100%）
int music_seek(
    uint32_t
        ms); // 曲の頭からの位置へ飛ぶ（MP3 / OGG / WAV。VGM は -1）。音楽のタスクが次に作るときに飛ぶ
void music_info(music_info_t *out);
void music_debug_print(void);
// VGM / VGZ を 44.1kHz・16 ビット・ステレオの PCM として渡す（SGX ABI 5.7、2026-11-15。wav2mp3.sgx が MP3 にする）
int music_pcm_open(
    const char *path, uint32_t *frames,
    uint32_t *rate); // 0 = 開いた、負 = だめ（理由は music_info の error）
int music_pcm_read(int16_t *stereo, unsigned frames); // 作った数（0 = 終わり）
unsigned music_pcm_render(
    int16_t *stereo,
    unsigned frames);       // 中身（オーバーレイを呼ぶ所の名前をそろえる）
void music_pcm_close(void); // PCM の口を閉じる（プログラムの終わり）
bool music_active(void);    // 裏のタスクが動いている

// S:/SystemSettings/Music.cfg を読み直す（ABI 4.5）。0 = 読めた、負 = 読めない（今の値のまま）。
// YM2203 の SSG（ym2203_ssg=0..200）と SN76489（sn76489=0..200）の大きさを、鳴っている VGM にも次の塊から効かせる
int music_settings_reload(void);
unsigned music_ssg_pct(void); // いまの YM2203 SSG の大きさ（%）
unsigned music_sn_pct(void);  // いまの SN76489 の大きさ（%、ABI 4.6）
uint32_t music_voice_chip(
    unsigned
        port); // そのボイス（出力ポート）のチップ（SGX_VGM_* と同じビット、ABI 4.6）

// 鳴らした PCM の直近（左, 右）を out へ写す（ABI 4.9）。戻り値は写したフレーム数（足りなければあるだけ）。
// frames は 1〜4096。スペクトログラムのように、最新の窓だけを見たい呼び手のため。
unsigned music_tap(int16_t *out, unsigned frames);

// VGM/VGZ を 96kHz/24bit ステレオ WAV に書き出す（ABI 4.7）。out_path は S:/A:/G: などの絶対パス。
// 0 = 終わった、負 = 失敗（時間がかかる。書き出し中は music_render_progress が 0..100）。
int music_render_wav(const char *in_path, const char *out_path);
unsigned music_render_progress(void);
void music_render_cancel(
    void); // 書き出しを止める（次の引き取りで終わる。半端なファイルは呼び手が消す）
const char *music_render_error(
    void); // 直前の書き出しの失敗の理由（画面に出す。NULL = 無い）

#ifdef __cplusplus
}
#endif
#endif
