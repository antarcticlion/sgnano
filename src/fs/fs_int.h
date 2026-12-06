// exFAT・NTFS の中で共有するもの（2026-10-09）。fsvol.h の決まりを参照
#ifndef SGNANO_FS_FS_INT_H
#define SGNANO_FS_FS_INT_H

#include "fs/fsvol.h"
#include "fs/fstime.h"

#include <string.h>

#define FS_SEC 512u
#define FS_BLK_SECS                                                            \
    8u // キャッシュの 1 ブロック = 8 セクタ = 4KB（LBA を 8 にそろえる）
#define FS_BLK_BYTES (FS_BLK_SECS * FS_SEC)
#define FS_REC_BYTES                                                           \
    4096u // MFT のレコード・INDX ブロックを組み立てる SRAM の受け場（ボリュームごと）
#define FS_NAME_MAX 768u   // UTF-8 の名前（UTF-16 で 255 文字）
#define FS_EXT_MAX 8192u   // 1 ファイルのエクステントの数の上限（PSRAM）
#define FS_STREAM_SECS 32u // ストリームの 1 回の読み出し（16KB、SRAM の受け場）
#define FS_SPARSE 0xFFFFFFFFu // エクステントの LBA がこれなら疎（0 で埋める）

enum { FS_PENDING, FS_MORE, FS_DONE, FS_ERR, FS_STOP };

// ディレクトリ・ファイルの手がかり（ファイルシステムごとに意味が違う）
typedef struct {
    uint64_t size;
    uint32_t a,
        b; // exFAT: a = 最初のクラスタ、b = NoFatChain。NTFS: a = MFT の番号
    uint8_t dir;
    // exFAT: この項目の組の場所（85h の項目のクラスタとその中のバイト位置、入っているディレクトリが NoFatChain か）。
    // ディレクトリを伸ばすとき、その大きさを書き直すのに使う。ルートは ent_clus = 0（2026-10-09）
    uint32_t ent_clus, ent_off;
    uint8_t ent_nofat;
    // 一覧に載せる属性（USBFAT_ATTR_* の形）と日時（UTC の秒、src/fs/fstime.h）。2026-10-16
    uint8_t attr;
    uint32_t mtime, ctime, atime;
} fs_node_t;

// 列挙・エクステントづくりの「どこまで進んだか」（ファイルシステムごとに意味が違う。やり直しても同じ結果になるよう、
// 成功して進んだときだけ書き換える）
typedef struct {
    uint32_t a, b, c, d;
    uint64_t e;
    uint8_t phase;
} fs_cur_t;

typedef struct {
    uint32_t lba, n;
} fs_ext_t; // n セクタ。lba = FS_SPARSE なら 0

// 列挙で 1 項目ごとに呼ぶ。1 = 続ける、0 = やめる
typedef int (*fs_ent_cb)(fsvol_t *v, const char *name, unsigned len,
                         const fs_node_t *n);

typedef struct {
    int (*mount_step)(fsvol_t *v);
    void (*root)(fsvol_t *v, fs_node_t *n);
    int (*enum_step)(fsvol_t *v, const fs_node_t *dir, fs_cur_t *c,
                     fs_ent_cb cb);
    int (*extents_step)(fsvol_t *v, const fs_node_t *f,
                        fs_cur_t *c); // v->ext・v->n_ext・v->resident を作る
    // 書き込み（無ければ読み出し専用）。親のディレクトリ（v->node）と名前（v->w_name）が決まってから呼ばれる
    int (*write_step)(fsvol_t *v);
    int (*delete_step)(fsvol_t *v);
    void (*write_end)(
        fsvol_t *v); // 書き込み・消すのが終わった・失敗した: 作業領域を返す
    // 空きクラスタを数える（2026-10-18）。c->e に数を足していき、数え終えたら FS_DONE
    int (*free_step)(fsvol_t *v, fs_cur_t *c);
} fs_ops_t;

enum {
    FS_WK_FILE,
    FS_WK_MKDIR,
    FS_WK_RENAME,
    FS_WK_ATTR
}; // OP_WRITE の中身（2026-10-11。属性を変えるは 2026-10-16）
enum {
    OP_NONE,
    OP_MOUNT,
    OP_LOOKUP_LIST,
    OP_LIST,
    OP_LOOKUP_STREAM,
    OP_EXTENTS,
    OP_STREAM,
    OP_LOOKUP_WRITE,
    OP_WRITE,
    OP_DELETE,
    OP_FREE
};

struct fsvol {
    bool used, mounted;
    uint8_t slot, type, msc, daddr, lun;
    const fs_ops_t *ops;
    uint32_t part_lba;
    uint64_t part_secs;
    const char *err;
    char label[40];
    // 読み出し（1 つずつ。完了は fs_io_cb が印を付ける）
    volatile bool io_on, io_done, io_ok;
    uint32_t io_lba, io_n,
        io_us; // io_us: 頼んだ時刻（µs。完了の受け口で割り算をしない）
    uint8_t *io_dst;
    const uint8_t *io_src; // 書き込みの出し元（再発行用。2026-11-19）
    bool io_probed;        // この転送でダミーリードを済ませた
    bool io_probe_on, io_probe_done,
        io_probe_ok; // ダミーリードの途中・完了・結果
    uint32_t io_probe_us;
    bool io_retry_pending; // ダミーリードのあと、機器が塞がっていて出し直す
    int io_kind;           // 0 = キャッシュへ、1 = ストリーム
    uint8_t *bounce;       // キャッシュを埋める受け場（SRAM 4KB）
    uint8_t *rec;          // MFT のレコード・INDX を組み立てる（SRAM 4KB）
    char *name;            // 名前（SRAM FS_NAME_MAX）
    // ジオメトリ（共通）
    uint32_t clus_shift; // 1 クラスタのセクタ数の log2
    // exFAT
    uint32_t fat_lba, heap_lba, root_clus, clus_count;
    // NTFS
    uint32_t mft_rec_bytes, idx_rec_bytes;
    fs_ext_t *mft_ext;
    unsigned n_mft_ext; // $MFT の並び（PSRAM）
    uint64_t mft_lcn;
    uint64_t
        mftmirr_lcn; // $MFTMirr（レコード 0〜3 の写し。$Volume を直したら写しも直す）
    // 操作（1 つずつ）
    int op;
    fs_cur_t cur;
    fs_node_t node; // いま見ているディレクトリ・ファイル
    char path[256]; // 残りのパス
    unsigned path_pos;
    bool found;
    usbfat_list_t *list_out;
    usbfat_write_done_fn list_done;
    // ストリーム
    const usbfat_stream_t *st;
    // 置き場の一覧だけ（fs_extents、2026-10-24。st は NULL）
    usbfat_extents_t *x_res;
    usbfat_extent_t *x_out;
    unsigned x_max;
    usbfat_write_done_fn x_done;
    fs_ext_t *ext;
    unsigned n_ext; // エクステント（PSRAM）
    uint8_t resident[1024];
    unsigned n_resident;
    bool is_resident;
    uint64_t st_left; // 残りのバイト数
    // 受け場 2 つ（SRAM 16KB x 2、続けて取る）。読み終えたら完了の受け口（SRAM）が次を頼む（2026-10-09、読み出しを USB の速さに）
    uint8_t *st_buf; // 2 つぶんの先頭（返すときはこれを返す）
    uint8_t *sb[2];
    volatile uint32_t sb_bytes[2];
    volatile uint8_t
        sb_state[2]; // 0 = 空き、1 = 読んでいる、2 = 読めた（渡していない）
    uint32_t st_issued,
        st_deliv;      // 頼んだ数・渡した数（受け場は数 % 2。読む順に渡す）
    uint64_t iss_left; // まだ頼んでいないバイト数
    unsigned iss_i;
    uint32_t iss_off; // 次に頼むエクステントと、その中のセクタ
    volatile bool
        nx_valid; // 次に頼む読み出し（アプリ時間に用意し、完了の受け口が使う）
    uint32_t nx_lba, nx_cnt, nx_bytes;
    volatile bool st_ioerr;
    uint8_t io_buf; // 読んでいる受け場
    volatile bool st_paused, st_resume, st_cancel;
    uint8_t *
        free_on_io; // 読み出しの途中で打ち切った受け場（届いてから返す。USB がまだ書くので）
    bool closing; // 閉じた。読み出しが届いてから返す
    // 書き込み（exFAT、2026-10-09）
    bool
        wdel; // OP_LOOKUP_WRITE のあと: true = 消す、false = 書く（w_kind で作る・名前を変えるも）
    uint8_t w_kind; // FS_WK_*（2026-10-11）
    uint8_t
        w_attr; // 属性を変える: 新しい印（USBFAT_ATTR_CHANGE の分。USBFAT_ATTR_KEEP ならそのまま。2026-10-16）
    uint32_t w_mtime, w_ctime,
        w_atime;      // 日時も変える（UTC の秒。0 ならそのまま）
    uint32_t w_stamp; // 書く日時（UTC の秒。操作を始めたときの時計）
    const char *w_new;
    unsigned
        w_new_len; // 名前の変更: 新しい名前（v->path の中、古いパスの 0 の後ろ）
    const char *w_name;
    unsigned w_name_len; // 最後の段の名前（v->path の中）
    uint64_t w_size;
    fs_pull_fn w_pull;
    usbfat_write_done_fn w_done;
    void *
        xw; // ファイルシステムごとの作業領域（app_alloc。書いている間 USB が読むので、途中で失敗したら届いてから返す）
    uint32_t bm_clus,
        bm_bytes; // exFAT: 割り当てのビットマップ（85h ではなくルートの 81h）
    uint32_t up_clus,
        up_bytes; // exFAT: 大文字表（82h）。名前のハッシュに使う（書くたびに、名前の文字の分だけ引く）
    // NTFS の書き込み（2026-10-09）
    uint16_t *upcase; // $UpCase（PSRAM 128KB。最初に書くときに読む）
    bool nt_checked;  // $Volume・$LogFile を確かめた
    bool
        upcase_ok; // $UpCase を読み終えた（読んでいる途中は upcase があっても使わない）
    const char *nt_refuse; // 書かない理由（確かめた結果）
    char nt_reason[192];   // 上と同じ（長い理由を組み立てる置き場。2026-11-09）
    // 空き容量（2026-10-18）
    uint64_t free_bytes;
    usbfat_write_done_fn free_done;
};

// キャッシュ: lba から n セクタ（ブロックをまたいでよい）を dst へ。足りなければ読み出しを頼んで false
bool fsc_read(fsvol_t *v, uint32_t lba, unsigned n, uint8_t *dst);
// 書く（書き通し: キャッシュにあればそこも書き換える）。読み出し・書き込みの途中なら false（あとでやり直す）。
// src は書き終わるまで変えないこと
bool fsc_write(fsvol_t *v, uint32_t lba, uint32_t n, const uint8_t *src);
// 1 セクタを指す（PSRAM のキャッシュの中。次の fsc_* までの間だけ有効）。無ければ頼んで NULL
const uint8_t *fsc_sector(fsvol_t *v, uint32_t lba);

// 名前（UTF-16LE -> UTF-8）。書いたバイト数
unsigned fs_utf16_to_utf8(const uint8_t *u16, unsigned chars, char *out,
                          unsigned max);
// 名前（UTF-8 -> UTF-16）。文字の数（max を越える・壊れた UTF-8 なら 0）
unsigned fs_utf8_to_utf16(const char *s, unsigned len, uint16_t *out,
                          unsigned max);
// 名前を比べる（完全に一致か、ASCII の大文字小文字だけ違う）
bool fs_name_eq(const char *a, unsigned alen, const char *b, unsigned blen);

static inline uint16_t fs_rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static inline uint32_t fs_rd32(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}
static inline uint64_t fs_rd64(const uint8_t *p) {
    return (((uint64_t)fs_rd32(p) | ((uint64_t)fs_rd32((p + 4)) << 32)));
}

// 割り当てのビットマップの先頭 nbits ビットの 0 を数える（exFAT の割り当て表と NTFS の $Bitmap が同じ形。
// ビットが 1 = 使用、0 = 空き。2026-10-28 に exfat.c / ntfs.c の同じ走査をまとめた）。
// 32 ビットずつ読む速い道は、p の整列を仮定しないよう memcpy で読む。
static inline uint32_t fs_count_free_bits(const uint8_t *p, uint32_t nbits) {
    uint32_t used = 0;
    for (uint32_t i = 0; (i < nbits);) {
        if (((!(i & 31u)) && ((i + 32u) <= nbits))) {
            uint32_t w;
            memcpy((&w), (p + (i / 8u)), 4);
            used += (uint32_t)__builtin_popcount(w);
            i += 32u;
            continue;
        }
        used += (((p[(i / 8u)] >> (i & 7u)) & 1u));
        i++;
    }
    return ((nbits - used));
}

extern const fs_ops_t fs_exfat_ops, fs_ntfs_ops;

#endif
