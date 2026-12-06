// 圧縮と書庫の層（2026-11-17、ユーザー指示: ZIP / 7z / gzip / bzip2 / xz / tar をファームで扱う）
//
// 部品はコピーレフトでないものだけ（2026-11-16 ユーザー指示）:
//   deflate = miniz（MIT）、bzip2 = libbzip2 1.0.8（BSD 系）、LZMA / LZMA2 / xz / 7z = LZMA SDK 26.06（パブリックドメイン）、
//   tar と ZIP の入れ物・CRC は自前。
//
// 形はどれも「読み手から読み、書き手へ書く」流し（arc_in_t -> arc_out_t）。ファイルでもメモリでも、ほかの層を重ねてもよい
// （tar.gz の展開 = gzip の伸張の書き手に tar の読み解きを差す、tar.gz の作成 = tar を作る読み手を gzip の圧縮に差す）。
// 作業場は env->alloc から取る（ファームでは PSRAM のキャッシュの窓）。SRAM も静的な変数も使わない（CRC の表はフラッシュの定数）。
// 長い処理は env->tick を 64KB ごとくらいに呼ぶ。false を返したら ARC_ECANCEL で止まる。
// ホストでもそのまま組める（scripts/host_arc/、scripts/test_archive.py）。
#ifndef SGNANO_ARC_H
#define SGNANO_ARC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    ARC_OK = 0,
    ARC_EIO = -1,     // 読み手・書き手が失敗した
    ARC_ENOMEM = -2,  // 作業場が取れない（mem_limit に入らない）
    ARC_EDATA = -3,   // 中身が壊れている・CRC が合わない
    ARC_EUNSUP = -4,  // その形式・方式は扱わない
    ARC_ECANCEL = -5, // tick が止めた
    ARC_EINVAL = -6,  // 引数がおかしい
    ARC_ENOENT = -7,  // 書庫にその名前が無い
};
const char *arc_strerror(int e);

typedef enum {
    ARC_STORE = 0, // そのまま
    ARC_DEFLATE,   // 生の deflate（RFC 1951。ZIP の方式 8）
    ARC_ZLIB,      // zlib（RFC 1950）
    ARC_GZIP,      // gzip（RFC 1952、.gz。伸張は続いた複数のメンバーも）
    ARC_BZIP2,     // .bz2
    ARC_LZMA,      // LZMA の単独の形（.lzma、13 バイトの頭）
    ARC_XZ,        // .xz（LZMA2、CRC64。伸張は BCJ などのフィルタも）
    ARC_FMT_COUNT
} arc_fmt_t;

typedef struct {
    void *(*alloc)(void *u, size_t n); // 作業場。NULL で失敗
    void (*free)(void *u, void *p);    // p は NULL でもよい
    void *u;
    bool (*tick)(void *tu, uint64_t in_bytes,
                 uint64_t out_bytes); // NULL でもよい。false で止める
    void *tu;
    size_t
        mem_limit; // 作業場の上限（0 = 決めない）。圧縮はこれに入る辞書・ブロックを選ぶ
    int32_t
        tz_offset; // ZIP の DOS の日時（その土地の時刻）に直すときの差（秒、日本は 9 * 3600）
    size_t
        max_block; // 1 度に取れる塊の上限（0 = 決めない）。LZMA は作業場の大半を 1 つの塊で取るので、段はこれにも入るものを選ぶ
} arc_env_t;

typedef struct {
    long (*read)(void *u, void *dst, size_t n);
    void *u;
} arc_in_t; // >0 読んだ数、0 終わり、<0 誤り
typedef struct {
    int (*write)(void *u, const void *src, size_t n);
    void *u;
} arc_out_t; // 0 よい、<0 誤り
typedef struct {
    int (*pread)(void *u, uint64_t off, void *dst, size_t n);
    uint64_t size;
    void *u;
} arc_ra_t; // n バイト全部か誤り

// ---- 1 つの流しの圧縮・伸張 ----
// level は 0〜9（0 = 速い、9 = よく縮む。STORE では見ない）。作業場の目安は arc_mem_compress / arc_mem_decompress
int arc_compress(arc_fmt_t fmt, int level, const arc_env_t *env, arc_in_t in,
                 arc_out_t out);
int arc_decompress(arc_fmt_t fmt, const arc_env_t *env, arc_in_t in,
                   arc_out_t out);
size_t arc_mem_compress(
    arc_fmt_t fmt, int level,
    size_t
        mem_limit); // 実際に使う大きさの目安（mem_limit に合わせて縮めたあと）
// 頭のバイトから形を当てる（gzip・bzip2・xz・7z・ZIP・tar・LZMA の単独の形）。当たらなければ -1
enum { ARC_KIND_7Z = 100, ARC_KIND_ZIP, ARC_KIND_TAR };
int arc_detect(const uint8_t *head, size_t n);
// 名前から（.gz .tgz .bz2 .tbz .tbz2 .xz .txz .lzma .tlz .zip .7z .tar）。tar の重ねは *tar = true。当たらなければ -1
int arc_detect_name(const char *name, bool *tar);

// メモリどうしの便利な口（dst に入らなければ ARC_EINVAL、*dst_len に要る大きさは返さない）
int arc_compress_mem(arc_fmt_t fmt, int level, const arc_env_t *env,
                     const void *src, size_t n, void *dst, size_t cap,
                     size_t *dst_len);
int arc_decompress_mem(arc_fmt_t fmt, const arc_env_t *env, const void *src,
                       size_t n, void *dst, size_t cap, size_t *dst_len);

// ---- CRC（LZMA SDK と同じもの。表はフラッシュ） ----
uint32_t arc_crc32(uint32_t crc, const void *p, size_t n); // crc = 0 で始める

// ---- 書庫の項目 ----
#define ARC_NAME_MAX 512
typedef struct {
    char name
        [ARC_NAME_MAX]; // UTF-8、区切りは '/'。フォルダは末尾に '/' を付けない
    uint64_t size;      // 伸張したあとの大きさ
    uint64_t csize;  // 書庫の中の大きさ（分からなければ 0。7z のソリッドは 0）
    uint32_t mtime;  // UTC の秒（1970 から）。0 = 無い
    uint32_t crc;    // 0 = 無い
    uint16_t method; // ZIP の方式の番号など（表示用）
    bool is_dir;
    bool encrypted; // 暗号は扱わない（展開は ARC_EUNSUP）
    uint8_t attr;   // FAT の属性（R=1 H=2 S=4 A=0x20。無ければ 0）
} arc_entry_t;

// ---- tar（ustar。長い名前は GNU の ././@LongLink と pax の path= を読む。書くときは 100 バイトを越えたら pax） ----
// 読み解き: tar の流しを書き手として受け、項目ごとに on_entry を呼ぶ。on_entry が書き手を返せばその中身を流す（NULL なら読み飛ばす）。
// on_entry が負を返したら止める（その値を返す）。arc_tar_reader_out で arc_out_t を作り、伸張の行き先にしてよい
typedef int (*arc_tar_entry_fn)(
    void *u, const arc_entry_t *e,
    arc_out_t *data); // *data を埋めれば中身が来る。0 = 続ける
typedef int (*arc_tar_end_fn)(
    void *u, const arc_entry_t *e); // 中身の終わり（data を埋めたときだけ）
typedef struct arc_tar_reader arc_tar_reader_t;
arc_tar_reader_t *arc_tar_reader_new(const arc_env_t *env,
                                     arc_tar_entry_fn on_entry,
                                     arc_tar_end_fn on_end, void *u);
arc_out_t arc_tar_reader_out(arc_tar_reader_t *r);
int arc_tar_reader_finish(
    arc_tar_reader_t *r); // 流しの終わりで呼ぶ（途中で切れていれば ARC_EDATA）
void arc_tar_reader_free(arc_tar_reader_t *r);
// 作り手: next が次の項目と中身の読み手を返す（1 = あり、0 = 終わり、負 = 誤り）。中身の読み手は e->size ちょうどを返すこと。
// arc_tar_writer_in が tar の流しの読み手になる（圧縮の入力にしてよい）
typedef int (*arc_tar_next_fn)(void *u, arc_entry_t *e, arc_in_t *data);
typedef struct arc_tar_writer arc_tar_writer_t;
arc_tar_writer_t *arc_tar_writer_new(const arc_env_t *env, arc_tar_next_fn next,
                                     void *u);
arc_in_t arc_tar_writer_in(arc_tar_writer_t *w);
int arc_tar_writer_error(
    const arc_tar_writer_t *w); // 読み手が負を返したときの理由
void arc_tar_writer_free(arc_tar_writer_t *w);

// ---- ZIP（読み: 無圧縮・deflate・bzip2（12）・LZMA（14）、ZIP64、UTF-8 の名前と CP437。書き: 無圧縮・deflate・bzip2・LZMA、
//      4GB を越えるものは ZIP64） ----
typedef struct arc_zip arc_zip_t;
int arc_zip_open(arc_zip_t **z, const arc_env_t *env,
                 arc_ra_t ra); // 中央の目次を読む
unsigned arc_zip_count(const arc_zip_t *z);
int arc_zip_entry(const arc_zip_t *z, unsigned i, arc_entry_t *e);
int arc_zip_find(const arc_zip_t *z, const char *name);       // 無ければ -1
int arc_zip_extract(arc_zip_t *z, unsigned i, arc_out_t out); // CRC も確かめる
int arc_zip_extract_all(arc_zip_t *z, arc_tar_entry_fn on_entry,
                        arc_tar_end_fn on_end, void *u);
void arc_zip_close(arc_zip_t *z);
// 書き手: 書き手 out へ順に書く。項目の頭に大きさと CRC を書くので、2 回とおす書き方ができる:
//   1 回目は rec = NULL で数えるだけの書き手に書き、arc_zip_writer_take_rec で記録を受け取る。2 回目はその記録を渡して本物の書き手に。
//   out がその場の書き直し（patch）をできるなら 1 回でよい（メモリへ書くとき）
typedef struct {
    uint32_t crc;
    uint64_t csize;
} arc_zip_rec_t;
typedef int (*arc_patch_fn)(
    void *u, uint64_t off, const void *src,
    size_t n); // 書いた所を書き直す（できなければ NULL）。u は書き手の u
typedef struct arc_zip_writer arc_zip_writer_t;
int arc_zip_writer_new(arc_zip_writer_t **w, const arc_env_t *env,
                       arc_out_t out, arc_patch_fn patch,
                       const arc_zip_rec_t *rec, unsigned rec_n);
int arc_zip_writer_add(
    arc_zip_writer_t *w, const arc_entry_t *e, arc_fmt_t fmt, int level,
    arc_in_t data); // fmt: STORE DEFLATE BZIP2 LZMA。フォルダは data を見ない
int arc_zip_writer_finish(arc_zip_writer_t *w); // 中央の目次と終わりを書く
const arc_zip_rec_t *arc_zip_writer_rec(const arc_zip_writer_t *w, unsigned *n);
void arc_zip_writer_free(arc_zip_writer_t *w);

// ---- 7z（読み: LZMA・LZMA2・無圧縮・BCJ / ARM などのフィルタ、ソリッド。書き: LZMA のソリッド 1 ブロック） ----
// 展開は、伸張したブロック（ソリッドなら全部のファイル）をいったん作業場に置く（LZMA SDK の SzArEx_Extract）。
// ただし 1 つの LZMA / LZMA2 / 無圧縮だけのブロックは流しで伸張する（作業場は辞書だけ）
typedef struct arc_7z arc_7z_t;
int arc_7z_open(arc_7z_t **z, const arc_env_t *env, arc_ra_t ra);
unsigned arc_7z_count(const arc_7z_t *z);
int arc_7z_entry(const arc_7z_t *z, unsigned i, arc_entry_t *e);
int arc_7z_find(const arc_7z_t *z, const char *name);
int arc_7z_extract(arc_7z_t *z, unsigned i, arc_out_t out);
// 全部を順に（ソリッドのブロックを 1 回だけ伸張する）。on_entry / on_end は tar の読み解きと同じ決まり
int arc_7z_extract_all(arc_7z_t *z, arc_tar_entry_fn on_entry,
                       arc_tar_end_fn on_end, void *u);
void arc_7z_close(arc_7z_t *z);
// 作り手: 項目は tar の作り手と同じ next で順に受け取り、中身を全部つないで 1 つの LZMA の流し（ソリッド 1 ブロック）にする。
// 目次は最後に書く。頭の 32 バイト（目次の位置と CRC）は最後に分かるので、patch できる書き手なら書き直す。できなければ 2 回とおす:
//   1 回目は start_in = NULL で数えるだけの書き手に書き、start_out に 32 バイトを受け取る。2 回目はそれを start_in に渡す
int arc_7z_write(const arc_env_t *env, arc_out_t out, arc_patch_fn patch,
                 int level, arc_tar_next_fn next, void *u,
                 const uint8_t *start_in, uint8_t *start_out);

// ---- どの形でも（ファーム・シェル・ファイラーが使う入口） ----
// name（拡張子）と頭のバイトから形を決め、項目を順に on_entry に知らせる（*data を埋めれば中身が来る）。
// ZIP・7z・tar（.tar.gz .tgz .tar.bz2 .tar.xz .tar.lzma も）と、1 つだけの圧縮（.gz .bz2 .xz .lzma。項目は 1 つで、名前は拡張子を落としたもの、
// 大きさは 0 = 分からない）。項目を見るだけなら data を埋めない（ZIP・7z は中身を伸張しない。tar の重ねは流しなので全部伸張する）
int arc_walk(const arc_env_t *env, arc_ra_t ra, const char *name,
             arc_tar_entry_fn on_entry, arc_tar_end_fn on_end, void *u);
// 書庫を作る。kind = ARC_KIND_ZIP（方式 zip_method）・ARC_KIND_7Z・ARC_KIND_TAR（tar_fmt で重ねる: STORE = .tar、GZIP、BZIP2、XZ、LZMA）。
// 項目は next で受け取る。1 つだけの圧縮（.gz など）は arc_compress を使う。
// 2 回とおし: patch の無い書き手（ファイル）に ZIP・7z を書くときは、1 回目は memo->pass = 1 で数えるだけの書き手に、2 回目は memo->pass = 2 で
// 本物の書き手に（next は同じ並びをもう一度返すこと）。memo は arc_memo_free で返す。patch があれば memo->pass = 0 で 1 回
// （pass 0 も記録を取るので、貯めきれなかったら同じ memo で pass 2 に進める）
typedef struct {
    int pass;
    arc_zip_rec_t *rec;
    unsigned rec_n;
    uint8_t start7z[32];
    const arc_env_t *env;
} arc_memo_t;
int arc_create(const arc_env_t *env, int kind, arc_fmt_t method, int level,
               arc_out_t out, arc_patch_fn patch, arc_tar_next_fn next, void *u,
               arc_memo_t *memo);
bool arc_create_needs_two_pass(int kind);
void arc_memo_free(arc_memo_t *memo);

#ifdef __cplusplus
}
#endif
#endif
