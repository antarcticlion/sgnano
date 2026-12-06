// 音楽ファイルの頭と尻から、長さと飛び先を読む（2026-11-18、積み残し #75）。
// MP3 は ID3v2 を飛ばして最初の MPEG フレームを探し、Xing / Info / VBRI があれば
// フレーム数と TOC をそのまま使う。無ければ頭の窓を走査して CBR か VBR かを見分け、
// CBR は大きさとビットレートから、VBR は窓の平均フレーム長から見積もる。
// OGG は最後のページの granule position（総標本数）を読む。
// ここはファームの外（ホスト）でも組めるように、読み出しは関数の口だけにしてある。
#ifndef MUSIC_META_H
#define MUSIC_META_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// len バイトを off から dst へ読む。0 = 読めた、負 = 読めない。
typedef int (*music_meta_read_fn)(void *user, uint32_t off, uint8_t *dst,
                                  uint32_t len);

typedef struct {
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t
        frame_samples; // 1 フレームの標本数（MPEG1 は 1152、MPEG2/2.5 は 576）
    uint32_t frame_bytes;  // 頭のフレームの大きさ（パディング込み）
    uint32_t bitrate_kbps; // 頭のフレームのビットレート
    uint32_t audio_start;  // 最初の MPEG フレームの位置（ID3v2 の後ろ）
    uint32_t
        audio_end; // 音の終わり（ID3v1 などを除く。分からなければファイルの終わり）
    uint32_t scan_frames; // 頭の窓で数えたフレーム（Xing の情報フレームは除く）
    uint32_t scan_bytes;  // そのフレームのバイト数の和
    uint32_t xing_frames; // Xing / Info / VBRI の総フレーム数（0 = 無い）
    uint32_t xing_bytes;  // 同じくオーディオのバイト数（0 = 無い）
    bool has_toc;         // Xing の TOC（100 個）がある
    bool vbr;             // 窓の中でビットレートが変わった
    bool complete;        // 窓が曲の終わりまで届いた（scan_frames が総数）
    uint8_t toc[100];
} music_mp3_meta_t;

// MPEG-1 / 2 / 2.5 の Layer III のフレームヘッダを読む。false = ヘッダでない。
bool music_mp3_parse_header(const uint8_t *h, uint32_t *frame_bytes,
                            uint32_t *frame_samples, uint32_t *sample_rate,
                            uint32_t *bitrate_kbps, uint32_t *channels);

// ファイルの頭の窓（buf はオフセット 0 から）を読み、MP3 の情報を返す。
bool music_mp3_meta_scan(const uint8_t *buf, uint32_t len, uint64_t file_size,
                         music_mp3_meta_t *out);

// 長さ（ミリ秒）。exact = ヘッダ（Xing / VBRI / 走査し切ったフレーム / CBR）から求めた。
uint32_t music_mp3_length_ms(const music_mp3_meta_t *m, uint64_t file_size,
                             bool *exact);

// target_ms へ飛ぶときにデコードを始めるファイル位置を返す。
// frame_at はその位置のフレーム番号の下限（Xing TOC は 1% 刻みなので少し手前）。
uint32_t music_mp3_seek_offset(const music_mp3_meta_t *m, uint64_t file_size,
                               uint32_t target_ms, uint64_t *frame_at);

// OGG の最後のページの granule position（総標本数）を出す。tail は作業用（64KB 以上を勧める）。
// 標本の速さは呼び手が知っている（デコーダを開いてからミリ秒に直す）。
// false = ページが見つからない（長さ不明）。
bool music_ogg_length(music_meta_read_fn read, void *user, uint32_t size,
                      uint8_t *tail, uint32_t tail_cap, uint64_t *samples);

#ifdef __cplusplus
}
#endif
#endif
