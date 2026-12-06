// C64 の SID の曲（.sid）のプレイヤー（2026-11-22、SPEC_sidplay.md）。
// ヘッダ（PSID / RSID）の読み取りと、曲の情報。
#ifndef SIDPLAY_SIDFILE_H
#define SIDPLAY_SIDFILE_H

#include <stdbool.h>
#include <stdint.h>

#define SID_MAX_SONGS 256

typedef struct {
    bool rsid;
    uint16_t version;
    uint16_t data_offset;
    uint16_t load; // 0 ならデータの頭 2 バイトが読み込む番地
    uint16_t init;
    uint16_t play;
    uint16_t songs;
    uint16_t start_song; // 1 から
    uint32_t speed;      // 曲ごとの 1 = CIA
    uint16_t flags;      // v2〜: bit0 MUS, bit2-3 clock, bit4-7 SID の型
    uint8_t start_page, pages;
    uint8_t sid2, sid3;   // 頭の生の値（番地 / 16。0 = 無し）
    uint16_t sid_addr[3]; // 実際の番地（0xD400 / 0xD420 など。使わない所は 0）
    char title[34], author[34], released[34]; // UTF-8 に直したもの
    uint16_t data_len;                        // 実際に読み込むバイト数
    uint16_t load_addr;  // load が 0 のときにデータの頭から読んだ番地
    const uint8_t *data; // 読み込む中身（ファイルの中を指す）
} sid_file_t;

// file の中身から頭を読む。誤りなら false を返し、err に理由を入れる。
bool sidfile_parse(const uint8_t *file, uint32_t size, sid_file_t *o, char *err,
                   unsigned err_n);

// 印からクロック（1 = PAL, 2 = NTSC）と SID の型（1 = 6581, 2 = 8580）を決める。
// 0 / 3 は「どちらでも」なので、既定（PAL / 6581）を返す。
int sidfile_clock(const sid_file_t *f); // 1 = PAL, 2 = NTSC
int sidfile_model(const sid_file_t *f); // 1 = 6581, 2 = 8580

// 2SID / 3SID（PSID v3 / v4、RSID v3 / v4）。idx は 0 = 1 台目。
unsigned sidfile_sid_count(const sid_file_t *f);
uint16_t sidfile_sid_addr(const sid_file_t *f, unsigned idx); // 0xD400 から
int sidfile_model_n(const sid_file_t *f, unsigned idx); // 1 = 6581, 2 = 8580

// 曲 n（1 から）の速さ。true = CIA。
bool sidfile_song_is_cia(const sid_file_t *f, unsigned song);

#endif
