// EmbFont16 ROM（フラッシュ末尾4MB）からグリフを読み出す（旧名 EmbUniFont。https://github.com/antarcticlion/EmbFont16）
//
// ROM の仕様は EmbFont16 の docs/rom_format.md（フォーマット版数 2.0。2026-11-16 に 1.0 から移った: ブロックテーブルが
// 0x1000 -> 0x2000、名前の表が 0x3000 -> 0x4000）に従う。要点:
//   - U+0000〜U+3FFFF の 1bpp ビットマップ。セル高16ドット固定、幅は全角16/半角8
//   - 256文字ごとの「ブロック」に区切り、ブロックテーブル（8B/件）→ レコード（36B/件）の2段階索引
//   - 整数はすべてリトルエンディアン
//
// 配置: 16MB フラッシュの末尾 4MB（XIP で 0x10C00000〜0x10FFFFFF）。
//   EmbFont16Uni.uf2 を BOOTSEL で書き込むと（SWD なら scripts/flash_chunks.sh --bin .../EmbFont16Uni.bin 0xC00000）、この位置に入る（UF2 の対象アドレスで確認済み）。
//
// 注意: フォント ROM の読み出しはフラッシュ(XIP)アクセスであり、QMI を PSRAM と奪い合う。
//   表示中のライン処理から直接呼ばないこと。テキスト面は別途 SRAM 上のビットマップに展開しておき、
//   ライン合成では SRAM だけを参照する（text.c を参照）。
#ifndef SGNANO_VIDEO_FONT_H
#define SGNANO_VIDEO_FONT_H

#include <stdbool.h>
#include <stdint.h>

#define FONT_ROM_BASE 0x10C00000u // フラッシュ末尾4MB（XIP アドレス）
#define FONT_ROM_SIZE 0x00400000u
#define FONT_CELL_HEIGHT 16u
// EmbFont16 に無い字・範囲外（U+3FFFF より上）を出すときの規定文字。
// U+FFFD（置換文字）→ '?' → '〓'(U+3013) → 空白 の順に試す。
#define FONT_FALLBACK_CP 0xFFFDu

// ROM のマジック・版数を確認する。以降の読み出しが有効かどうかを返す
bool font_init(void);
bool font_available(void);

// 収録文字数（ヘッダの char_count）。font_init() が失敗していれば 0
uint32_t font_char_count(void);

// コードポイント cp のグリフを取り出す。
//   rows[0..15] にセル内16行分を入れる（bit15 が左端。半角は上位8ビットのみ有効）
//   戻り値: true = 見つかった。*half に 1=半角(8ドット) / 0=全角(16ドット) を入れる
// 見つからない場合は rows をゼロで埋めて false を返す。
bool font_get_glyph(uint32_t cp, uint16_t rows[FONT_CELL_HEIGHT], bool *half);
// 表示用: 無い字・範囲外は FONT_FALLBACK_CP などの規定文字へ落とす。
// 見つかったら true（rows/half は規定文字のもの）。どれも無ければ false（rows は 0）。
bool font_get_glyph_fallback(uint32_t cp, uint16_t rows[FONT_CELL_HEIGHT],
                             bool *half);

// 文字の幅のフラグだけを引く（グリフは写さない）。true = 半角（1セル）/ false = 全角（2セル）。
// 収録されていない文字は半角（font_get_glyph と同じ）。ASCII は ROM を引かずに半角。フラッシュを読むのでアプリ時間に呼ぶ（2026-10-09）
bool font_is_half(uint32_t cp);

// 起動ログ用
void font_print_info(void);

#endif
