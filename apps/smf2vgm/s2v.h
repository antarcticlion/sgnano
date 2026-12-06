// SMF（標準 MIDI ファイル）-> VGM の変換の中身（2026-11-14、scripts/smf2vgm.py を C に移した）。
// 実機の SGX（apps/smf2vgm/main_sgx.c）とホストの試し（scripts/host_smf2vgm/）が同じものを使う。
// 出力は Python 版とバイト単位で同じにする（scripts/test_smf2vgm_c.py が比べる）。浮動小数点の計算は
// Python と同じ順で倍精度で行い、round は Python と同じ「偶数への丸め」。
//
// 段取り（メモリを小さくするため、曲のイベントは並べて持たず、パスのたびに SMF から時刻の順に取り出す）:
//   s2v_open    SMF と SF2 の目次（pdta）を読み、使う標本をバンクに置く（標本は読まない）。出力の大きさを数える
//   s2v_emit    VGM を頭から書き出す（ROM は SF2 から読みながら作る）。何度呼んでも同じバイト列
#ifndef S2V_H
#define S2V_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ---- 下回り（ファイルを好きな位置から読む・知らせ・止め）----
typedef struct {
    void *(*open)(const char *path,
                  uint32_t *size); // 読むために開く（NULL = 開けない）
    int (*read)(void *h, uint32_t off, void *dst, uint32_t len); // 0 = 読めた
    void (*close)(void *h);
    void (*msg)(const char *s); // 進み具合・注意（改行つき）
    bool (*cancel)(void);       // true = 止める（NULL 可）
} s2v_plat_t;

typedef enum {
    S2V_C352 = 0,
    S2V_C140,
    S2V_SEGAPCM,
    S2V_YM2151,
    S2V_AUTO
} s2v_chip_t;

#define S2V_MAX_SF2 4

typedef struct {
    s2v_chip_t chip;
    const char
        *sf2[S2V_MAX_SF2]; // 先のファイルに bank/program があればそれを使う
    unsigned nsf2;
    const char *title, *author; // title が NULL なら SMF の名前（拡張子を除く）
    const char *date,
        *converter; // GD3 の日付と変換器の名前（NULL なら Python 版と同じ文字）
    bool loop;
    double tail; // 最後のイベントの後にリリースを残す秒（既定 2.0）
    bool compact;
    int layers, max_sample, max_banks;
    bool resample;
    double env_ms, env_max_ms; // 既定 3 / 50
    int volume_step;           // 既定 1
    bool
        no_layer_gain; // --layers で捨てた層の音量を残した層に足さない（2026-11-14）
    int rom_budget; // 標本の合計の上限（バイト、0 = 無し）。超えたら損の小さい標本から間引く（2026-11-14）
} s2v_opts_t;

void s2v_default_opts(s2v_opts_t *o);

typedef struct s2v s2v_t;

// 出力の受け手（0 = 受けた。ほかは止める）
typedef int (*s2v_sink_t)(void *ctx, const uint8_t *p, uint32_t n);

// 開く。失敗は NULL（理由は err）
s2v_t *s2v_open(const s2v_plat_t *plat, const char *midi_path,
                const s2v_opts_t *opts, char *err, size_t err_len);
uint32_t s2v_size(const s2v_t *s); // 出力（非圧縮の VGM）のバイト数
int s2v_emit(s2v_t *s, s2v_sink_t sink, void *ctx, char *err,
             size_t err_len); // 0 = 書けた
void s2v_close(s2v_t *s);

// 結果（s2v_emit の後）
const char *s2v_chip_name(const s2v_t *s);
uint32_t s2v_samples(const s2v_t *s);
unsigned s2v_voices(const s2v_t *s);
unsigned s2v_steals(const s2v_t *s);
uint32_t s2v_rom_bytes(const s2v_t *s);

#endif
