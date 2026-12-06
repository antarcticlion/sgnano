// ドライブ文字の固定（2026-11-16、ユーザー指示。積み残し #81）。表は S:/SystemSettings/DriveLetters.cfg。
// - 見かけた大容量記憶の機器を区画ごとに 1 行ずつ、そのとき振った文字で「無効」として書き足す（同じ VID:PID・シリアル・区画の行が
//   あれば何もしない。シリアルの無い機器は容量で見分ける）。行の数に上限は設けない（FDRVFIX_ROWS まで）
// - 頭の印が「有効」の行だけが文字を固定する（つながっていなくても、その文字はほかの機器に回さない）。有効は 8 行まで（FDRVFIX_ON_MAX）
// - 有効にするのは手で: ファイラーのドライブの窓の F2（有効・無効）/ F3（文字を決めて有効）か、ファイルの頭の 0 / 1 を書き替えて Ctrl+R
#ifndef SGNANO_FDRVFIX_H
#define SGNANO_FDRVFIX_H

#include <stdbool.h>
#include <stdint.h>

#define FDRVFIX_ON_MAX 8u // 有効にできる行
#define FDRVFIX_ROWS 64u  // 表の行（見かけた区画）
#define FDRVFIX_PART_ANY                                                       \
    0xFFu // 区画の無い機器（CD・FDD・区画の表の無い USB メモリ）

typedef struct {
    bool on;      // 有効（文字を固定する）
    char letter;  // 'A'〜'Z'（S を除く）。0 = 空きの行
    uint8_t kind; // filer.c の DRV_*
    uint16_t vid, pid;
    uint8_t part;    // 区画の番号（FDRVFIX_PART_ANY = 区画なし）
    uint32_t blocks; // 機器の容量（ブロック数。シリアルの無い機器を見分ける）
    char serial[40]; // USB のシリアル番号（"" = 無い）
} fdrvfix_t;

void fdrvfix_start(void); // 読み直しを頼む（起動・Ctrl+R）
bool fdrvfix_want(void);
void fdrvfix_work(void); // 読む・書く（fio の裏の仕事。rbfs を同期で呼ぶ）
// 有効の行の文字（無ければ 0）。serial が NULL（まだ読んでいない）なら VID:PID と容量で仮に
char fdrvfix_match(uint8_t kind, uint16_t vid, uint16_t pid, const char *serial,
                   uint32_t blocks, uint8_t part);
bool fdrvfix_reserved(
    char letter); // 有効の行が使っている文字か（つながっていなくても）
int fdrvfix_find(uint8_t kind, uint16_t vid, uint16_t pid, const char *serial,
                 uint32_t blocks, uint8_t part); // 行の番号（-1 = 無い）
void fdrvfix_note(
    const fdrvfix_t
        *f); // 無ければ無効の行として書き足す（書くのは fio の裏の仕事で）
const fdrvfix_t *fdrvfix_at(unsigned i); // 行（letter = 0 は空き）
// 行 i を有効・無効に（letter が 0 でなければ文字も替える）。0 = できた、-1 = 有効が 8 つ埋まっている、-2 = その文字は別の有効の行が使っている
int fdrvfix_enable(unsigned i, bool on, char letter);

#endif
