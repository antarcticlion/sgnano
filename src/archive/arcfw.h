// 圧縮と書庫のファームの口（2026-11-17）。src/archive/arc.h の層を、ファイラーのドライブ（rbfs）と PSRAM の作業場につなぐ。
// SGX ABI 5.12（arc_*）、シェルのコマンド、ファイラー、言語の口がここを呼ぶ。どれも呼んだタスクの中で終わるまで戻らない
// （Ruby・SGX と同じく、ファイルの読み書きは rbfs の同期の口）。FB を出したままアプリ時間の外で走らせるときは、
// 呼び手が取得の間を待たせる（render_park_on。プログラムの実行中はもとからそう）か、FB を隠すこと（PSRAM に書くので）。
#ifndef SGNANO_ARCFW_H
#define SGNANO_ARCFW_H
#include <stdbool.h>
#include <stdint.h>
#include "archive/arc.h"

// 進み具合と止める頼み（NULL でよい）。in / out は今の処理のバイト、name は今の項目（NULL のことがある）。false を返すと止める
typedef bool (*arcfw_tick_fn)(void *u, uint64_t in, uint64_t out,
                              const char *name);

typedef struct {
    char name[260];
    uint64_t size, csize;
    uint32_t mtime, crc;
    uint16_t method;
    uint8_t attr;
    bool is_dir, truncated; // truncated: 名前が 259 バイトに入らず切った
} arcfw_entry_t;

// 誤りは arc.h の ARC_E*（負）。ファイルの誤りは ARC_EIO にまとめ、理由は arcfw_last_why()
const char *arcfw_last_why(void);
// 作業場の見積もりの上限（PSRAM の空きから少し残した大きさ）
size_t arcfw_mem_limit(void);

int arcfw_mem(bool compress, arc_fmt_t fmt, int level, const void *src,
              uint32_t n, void *dst, uint32_t cap, uint32_t *out_n);
// 1 つのファイルを圧縮・伸張する（.gz .bz2 .xz .lzma .zlib）。伸張で fmt < 0 なら頭のバイトと名前から決める
int arcfw_file(bool compress, int fmt, int level, const char *in_abs,
               const char *out_abs, arcfw_tick_fn tick, void *tu);
// 書庫の項目を順に fn へ。fn が負を返したら止める
typedef int (*arcfw_list_fn)(void *u, const arcfw_entry_t *e);
int arcfw_list(const char *abs, arcfw_list_fn fn, void *u);
// 展開する。only = NULL で全部、名前ならその項目（フォルダならその下も）。フォルダは作る。同じ名前は置き換える
// flags: ARCFW_X_FLAT = フォルダを作らず名前だけで dest に置く
#define ARCFW_X_FLAT 1u
int arcfw_extract(const char *abs, const char *dest_dir, const char *only,
                  unsigned flags, arcfw_tick_fn tick, void *tu,
                  unsigned *files_out);
// 書庫を作る。kind = ARC_KIND_ZIP / ARC_KIND_7Z / ARC_KIND_TAR、method は ZIP の方式か tar の重ね（STORE GZIP BZIP2 XZ LZMA）。
// paths はファイルかフォルダ（フォルダは中身ごと）。書庫の中の名前は、それぞれの最後の名前から下
int arcfw_create(const char *abs, int kind, arc_fmt_t method, int level,
                 const char *const *paths, unsigned n, arcfw_tick_fn tick,
                 void *tu, unsigned *items_out);
// 書庫の名前から kind と method を決める（.zip .7z .tar .tar.gz .tgz .tar.bz2 .tbz2 .tar.xz .txz .tar.lzma）。分からなければ false
bool arcfw_kind_of(const char *name, int *kind, arc_fmt_t *method);

#endif
