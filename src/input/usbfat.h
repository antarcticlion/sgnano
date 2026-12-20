// USB メモリの FAT からファイルを読む（2026-10-04）。
//
// 一覧（usbmsc.c の `usbmsc_fat_open`）は1セクタずつ読むが、ファイルの中身は**連続したクラスタをまとめて**
// 最大 16KB ずつ（アリーナの空きしだい）READ(10) で読む。USB メモリのデータ段は epx で読む（usbfix.c）ので、まとめて読むほど速い。
// 今のところ、ルートディレクトリで**いちばん大きいファイル**の先頭（最大 4MB）を読み、速さと CRC32 を出す
// （epx のオン・オフで CRC32 が一致すれば、まとめ読みも epx も正しく読めている）。
// すべて非同期（TinyUSB の完了コールバックで進む）。呼ぶのは core0 の冷たい経路だけ。
#ifndef SGNANO_INPUT_USBFAT_H
#define SGNANO_INPUT_USBFAT_H

#include <stdbool.h>
#include <stdint.h>

void usbfat_read_largest(
    void); // 1台目のルートでいちばん大きいファイルを読む（Ctrl-F）
bool usbfat_busy(void);
// 読み書きする先: false = USB メモリ（既定）/ true = フロッピー（usbufi.c、FAT12）。読み書きしていないときだけ変えられる
void usbfat_use_floppy(bool on);
// いま選んでいる読み書きの先（2026-11-04、同じ機器の中のコピーを見分けるため）。part_lba は usbfat_use_part_lba で
// 指定した値（指定していなければ UINT32_MAX）。書き込み・読み出しの最中は変わらない
void usbfat_get_target(bool *floppy, unsigned *idx, uint32_t *part_lba);
void usbfat_device_gone(
    uint8_t
        daddr); // 機器が外れた（tuh_msc_umount_cb などから）: 読み書きの途中なら取りやめる

// 拡張子（3文字、大文字。例 "PNG"）が合うファイルをルートと1段下のフォルダから集め、n 番目（数で割った余り）を
// 丸ごと読み込む。置き場所は alloc(size) で受け取る（PSRAM など。NULL なら諦める）。終わったら done を呼ぶ
// （USB の処理の中から呼ばれるので、表示資源は書き換えないこと）。始められなければ false
typedef void (*usbfat_load_done_fn)(bool ok, uint8_t *data, uint32_t size,
                                    const char *name);
bool usbfat_load_nth(const char *ext, unsigned n,
                     uint8_t *(*alloc)(uint32_t size),
                     usbfat_load_done_fn done);
// パスで選んで丸ごと読み込む。パスは名前を / でつなぐ（例 "sgnano files/Long name test.txt"）。名前は長い名前（UTF-8）でも
// 8.3 の名前（別名 "LONGNA~1.TXT" も）でもよく、英字の大文字・小文字は区別しない（2026-10-05）
bool usbfat_load_name(const char *path, uint8_t *(*alloc)(uint32_t size),
                      usbfat_load_done_fn done);

// ファイルを書く（2026-10-04、サブディレクトリは 2026-10-05）。FAT12 / FAT16 / FAT32。同じ名前があれば中身を置き換え、
// 無ければ新しく作る。path は usbfat_load_name と同じ（途中のフォルダはあるものに限る）。8.3 で書けて大文字だけの名前は
// 短い名前だけ、それ以外は長い名前（LFN）と短い名前の別名（"BASIS~N.EXT"）を作る。data は書き終わるまで変えないこと
// （PSRAM でもよい）。終わったら done（USB の処理の中から呼ばれる）。
// 書く順番と、途中で止まったときの扱いは usbfat_write.inc の冒頭
typedef void (*usbfat_write_done_fn)(bool ok, const char *why);
bool usbfat_write_file(const char *path, const uint8_t *data, uint32_t size,
                       usbfat_write_done_fn done);
// 流し書き（2026-10-09、コピーのため）: 中身を pull(dst, max) で少しずつ引き取る（写した数を返す。0 = まだ無い。
// そのときは待ち、usbfat_poll() がやり直す）。pull は USB の処理の中からも呼ばれる。ほかは usbfat_write_file と同じ
bool usbfat_write_stream(const char *path, uint32_t size,
                         uint32_t (*pull)(uint8_t *dst, uint32_t max),
                         usbfat_write_done_fn done);
// 流し書きを打ち切る（done(false, "cancelled")）。データを書いている間に効く（FAT・項目はまだ書いていないので、ディスクは元のまま）
void usbfat_write_cancel(void);
// フォルダの深さの上限（2026-12-19 ユーザー決定）。シェルなどはパスを 32 段まで（ファイルの名前も 1 段）
// しか解けないので、中にファイルを置ける 31 段までに揃える。FAT・exFAT・NTFS とも作るときに断る
// （もうある深いフォルダは、今までどおり開ける）
#define USBFAT_DIR_DEPTH_MAX 31u
static inline bool usbfat_dir_too_deep(const char *path) {
    unsigned n = 0;
    for (const char *p = path; (*p != '\0'); p++) {
        if (((*p != '/') && ((p == path) || (p[-1] == '/'))))
            n++;
    }
    return (n > USBFAT_DIR_DEPTH_MAX);
}
// フォルダを作る（親はあるものに限る）。同じ名前のフォルダがあれば何もせず成功。深すぎれば false
bool usbfat_mkdir(const char *path, usbfat_write_done_fn done);
// 消す（2026-10-05）。フォルダは中が空のときだけ。長い名前（LFN）の項目も消す。読み取り専用のファイルは断る
bool usbfat_delete(const char *path, usbfat_write_done_fn done);
// 同じフォルダの中で名前を変える（newname は名前だけ。パスは付けない。長い名前でよい）。新しい名前があれば断る
// （大文字小文字だけの変更はできる）。新しい項目を書いてから、古い項目（長い名前の項目も）を消す
bool usbfat_rename(const char *path, const char *newname,
                   usbfat_write_done_fn done);

// ---- ファイラーのための口（2026-10-05）----
extern bool
    usbfat_quiet; // true で、うまくいった操作の経過を出さない（失敗は出す）
extern uint32_t
    usbfat_chunk_limit; // 1回の読み出しの上限（0 = 32KB。1KB 以上の2のべき乗。2026-10-31 に 4KB から下げた）
void usbfat_use_msc(
    unsigned
        idx); // 読み書きする先を USB メモリの idx 台目に（usbmsc_get の番号）。区画は表の最初のもの
#define USBFAT_SYS                                                             \
    0xFEu // usbfat_use_msc(USBFAT_SYS) = システムのドライブ S:（内蔵フラッシュ、src/storage/sysdisk.c。2026-10-24）
// 仮想 FDD イメージ（src/storage/vimg.c、2026-12-06）: 0xF0..0xF3 の 4 スロット
#define USBFAT_VIMG_BASE 0xF0u
#define USBFAT_VIMG_MAX 4u
#define USBFAT_IS_VIMG(idx)                                                    \
    ((((idx) >= USBFAT_VIMG_BASE) &&                                           \
      ((idx) < (USBFAT_VIMG_BASE + USBFAT_VIMG_MAX))))
extern const char *
    usbfat_refused; // 始めなかった訳（システムのフォルダを消そうとした など。読んだら NULL にする）
void usbfat_use_part_lba(uint32_t lba);
void usbfat_forget_mount(
    void); // 覚えているボリュームの形を捨てる（区画を調べ直すとき。2026-11-08）
bool usbfat_sync(
    usbfat_write_done_fn
        done); // SYNCHRONIZE CACHE(10) で書き込みを確定させる（2026-11-08）
// コマンドの時間切れを見る（アプリのループから毎回）。返らないコマンドを取り下げ、操作を失敗で終える（2026-10-09）
void usbfat_poll(void);
// 起動時に名前・一覧の作業領域（SRAM）を取っておく（2026-11-13、#78: ほかが SRAM を使い切ってもストレージが動くように）
#define USBFAT_NAMEWORK_RESV 4096u
void usbfat_reserve(void);
extern bool
    usbfat_timed_out; // 時間切れで打ち切った（読んだら下ろす） // usbfat_use_msc のあとに: その区画（先頭の LBA）を読み書きする（usbpart の一覧から。2026-10-09）

// フォルダの一覧。path は "" でルート、"DIR/SUB" で中のフォルダ（長い名前でよい）。"." と ".." とボリュームラベルは除く。
// 名前（UTF-8、長い名前があればそれ。無ければ 8.3 で、Windows NT の小文字の印も見る）は pool に詰め、項目は ents に。
// 入りきらなければ truncated を立ててそこまで。終わったら done（USB の処理の中から呼ばれる）
// 属性（FAT の 1 バイトの並び。exFAT・NTFS もこの形にそろえて載せる。2026-10-16）
#define USBFAT_ATTR_RO 0x01 // 読み出し専用（書き込み・消す・名前の変更を断る）
#define USBFAT_ATTR_HIDDEN 0x02
#define USBFAT_ATTR_SYSTEM 0x04
#define USBFAT_ATTR_DIR 0x10
#define USBFAT_ATTR_ARCHIVE 0x20
#define USBFAT_ATTR_CHANGE                                                     \
    (USBFAT_ATTR_RO | USBFAT_ATTR_HIDDEN | USBFAT_ATTR_SYSTEM |                \
     USBFAT_ATTR_ARCHIVE) // 変えられる印
// 日時は 1970 年からの UTC の秒（0 = 分からない。src/fs/fstime.h）。mtime = 書いた、ctime = 作った、atime = 最後に開いた
typedef struct {
    uint32_t size;
    uint16_t name_off;
    uint8_t name_len, attr;
    uint32_t mtime, ctime, atime;
} usbfat_dirent_t;
typedef struct {
    usbfat_dirent_t *ents;
    unsigned max, n;
    char *pool;
    unsigned pool_size, pool_used;
    bool truncated;
} usbfat_list_t;
bool usbfat_list(const char *path, usbfat_list_t *out,
                 usbfat_write_done_fn done);
// 置き場の一覧（2026-10-24、Doom の WAD のように大きいファイルを好きな位置から読むため）: ファイルの鎖を 1 度たどり、続いたセクタの並び
// （機器の LBA。区画の先頭も足した値）にまとめる。max より細かく分かれていれば失敗。読むのは usbfat_raw_read（ボリュームを開き直さない）
typedef struct {
    uint32_t lba, secs;
} usbfat_extent_t;
// first_clus / last_clus / clus_bytes / attr は FAT のときだけ（2026-11-20、結合の鎖つなぎ。exFAT・NTFS と大きさ 0 は 0）
typedef struct {
    uint32_t size;
    unsigned n;
    uint32_t first_clus, last_clus, clus_bytes;
    uint8_t attr;
} usbfat_extents_t;
bool usbfat_extents(const char *path, usbfat_extents_t *res,
                    usbfat_extent_t *ext, unsigned max,
                    usbfat_write_done_fn done);
bool usbfat_raw_read(uint32_t lba, uint32_t n, uint8_t *dst,
                     usbfat_write_done_fn done);
// 結合の鎖つなぎ（2026-11-20、#79。src/filer/fsplit.c）:
//   usbfat_unlink   = ファイルの項目だけを消し、クラスタの鎖は解放しない（あとでほかのファイルの鎖へつなぐ）。フォルダは断る
//   usbfat_fat_link = FAT の項目 from[i] を to[i] に書き換える（2 つの FAT とも）。from[i] は鎖の終わり（EOC）でなければ断る
//                     （同じ値がもう入っていればそのまま: やり直し）。from / to は呼び手が終わるまで持つこと
//   usbfat_set_size = ファイルの大きさ（短い名前の項目の 28〜31 バイト）を書き換える。属性・日時はそのまま
bool usbfat_unlink(const char *path, usbfat_write_done_fn done);
bool usbfat_fat_link(const uint32_t *from, const uint32_t *to, unsigned n,
                     usbfat_write_done_fn done);
bool usbfat_set_size(const char *path, uint32_t size,
                     usbfat_write_done_fn done);
// 機器の LBA へそのまま書く（2026-11-06、SGX のブロックストア）。置き場の一覧の中だけ。S: と「機器を選んでいない」は断る
bool usbfat_raw_write(uint32_t lba, uint32_t n, const uint8_t *src,
                      usbfat_write_done_fn done);
// 流し書き（usbfat_write_stream）の引き取りの中から、同じ機器のセクタを読む（2026-10-24、分割と結合）。読み終えるまで引き取りは 0 を返すこと
bool usbfat_stream_side_read(uint32_t lba, uint32_t n, uint8_t *dst,
                             usbfat_write_done_fn done);
// 同じく、読み出し元の機器を明示する（別の機器の FAT どうしの大きいコピー。2026-11-04）。
// floppy = フロッピー、idx = usbmsc の番号（USBFAT_SYS も可）、part_lba は使わない（lba は機器の絶対値）
bool usbfat_stream_side_read_from(bool floppy, unsigned idx, uint32_t part_lba,
                                  uint32_t lba, uint32_t n, uint8_t *dst,
                                  usbfat_write_done_fn done);
// 空き容量（2026-10-18）: 数え終えたら done（アプリ時間の外、USB の完了の中で呼ばれることがある）。バイト数は usbfat_free_result()
bool usbfat_free(usbfat_write_done_fn done);
uint64_t usbfat_free_result(void);
uint64_t usbfat_total_result(void);
uint8_t usbfat_fat_bits(void);
// 属性を変える（2026-10-16）。attr の USBFAT_ATTR_CHANGE の印をそのとおりにする（フォルダの印は変えない）。ファイルもフォルダも
bool usbfat_set_attr(const char *path, uint8_t attr, usbfat_write_done_fn done);
// 属性と日時を変える（2026-10-16、コピーで元の属性と日時を残すため）。attr = USBFAT_ATTR_KEEP なら属性はそのまま、日時（UTC の秒）は 0 ならそのまま
#define USBFAT_ATTR_KEEP 0xFFu
bool usbfat_set_meta(const char *path, uint8_t attr, uint32_t mtime,
                     uint32_t ctime, uint32_t atime, usbfat_write_done_fn done);

// ストリーム読み出し: ファイルを読んだ分ずつ data(p, n) に渡す（USB の処理の中から呼ばれる。SRAM の関数にすること）。
// data の戻り値: 0 = 打ち切り、1 = 続ける、2 = 止める（受け手が詰まった。usbfat_stream_resume() で再開）。
// 始まったら start(大きさ)、終わったら end(ok)。大きさは start で分かる
typedef struct {
    void (*start)(uint32_t size);
    int (*data)(const uint8_t *p, uint32_t n);
    void (*end)(bool ok);
} usbfat_stream_t;
bool usbfat_stream(const char *path, const usbfat_stream_t *s);
void usbfat_stream_resume(void);
void usbfat_stream_cancel(void); // 止めている読み出しを終わらせる（end(false)）

#endif
