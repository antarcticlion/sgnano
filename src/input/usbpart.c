// USB ストレージの区画を一覧にする（2026-10-09）。usbpart.h を参照。
// 【2026-10-09 改】ファイルごとフラッシュに置く（SRAM が足りずテスト用アプリのローレゾ面が開けなくなったため）。USB の完了
// コールバック（アプリ時間の外）では「届いた・成否」の印を付けるだけ（usbpart_got、__not_in_flash_func）。解析と次のコマンドは
// usbpart_poll()（アプリ時間）で行う。
// 段: 容量（READ CAPACITY。失敗したら REQUEST SENSE で「注意」を読み捨ててもう一度）-> セクタ0 -> （GPT）ヘッダ・項目のセクタ / （MBR）拡張区画の EBR の鎖 -> 区画ごとに先頭のセクタ（と ext の superblock）
#include <stdio.h>
#include "input/usbpart.h"
#include "input/usbmsc.h"
#include "input/msc512.h"
#include "input/usbata.h"
#include "mem/appmem.h"
#include "mem/vmem.h"

#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"

#define SEC 512u
#define EBR_MAX 16u // 論理区画の鎖をたどる上限（壊れた表で回り続けないよう）
#define GPT_SECS_MAX                                                           \
    32u // GPT の項目を読むセクタ数の上限（128 項目 x 128 バイト）
#define STEP_TIMEOUT_MS                                                        \
    8000u // 1つのコマンドが返らなければ打ち切る（中の HDD の電源が切れた USB-SATA 変換器は NAK を返し続ける）

enum { ST_NONE, ST_SCAN, ST_DONE };
enum {
    STEP_MBR,
    STEP_GPT_HDR,
    STEP_GPT_ENT,
    STEP_EBR,
    STEP_VBR,
    STEP_EXT,
    STEP_CAP,
    STEP_SENSE,
    STEP_CAP2
};

// 区画の表（約 1.6KB）は PSRAM に置く（2026-10-10。SRAM はテスト用アプリが使い切っている）。読み書きするのは usbpart_poll の中
// （アプリ時間）とファイラー（アプリ時間）だけ。USB の完了（usbpart_got）は S にしか書かない
typedef struct {
    uint8_t state, daddr, scheme, n;
    usbpart_t part[USBPART_MAX];
} part_dev_t;
static part_dev_t *D; // [USBMSC_MAX]。初めての usbpart_poll で取る

static struct {
    bool active;
    uint8_t msc, daddr, lun, step;
    uint8_t *buf;           // 512 B（SRAM、app_alloc）
    uint32_t ext_base, ebr; // 拡張区画の先頭・いま読む EBR
    unsigned ebr_count;
    uint32_t gpt_lba, gpt_secs, gpt_esize, gpt_i;
    unsigned probe; // ファイルシステムを見ている区画
    volatile bool
        got; // コマンドの完了が届いた（usbpart_got が立てる。usbpart_poll が処理する）
    volatile bool got_ok;
#ifdef PICO_ON_DEVICE
    volatile uint8_t got_status;
    volatile uint32_t got_residue;
#endif
    scsi_read_capacity10_resp_t cap;
    uint32_t ms;          // いまのコマンドを出した時刻
    uint32_t retry_at;    // 次の出し直しの時刻（口が塞がっているとき）
    unsigned retry_count; // 出し直した回数（続けて失敗したら立て直す）
    uint8_t step_retry;   // 同じ段を読み直した回数（短い失敗をやり過ごす）
    uint32_t last_lba;    // いま読んでいる LBA（読み直しに使う）
    uint8_t sense[18];
    unsigned
        k; // 機器の 1 セクタ = 512 x k（MO の 2048 バイトなら 4。表の LBA・大きさは機器のセクタの単位、2026-10-17）
    bool
        retry; // 読み出しを出せなかった（USB の口が塞がっていた）: usbpart_poll が出し直す（2026-10-17）
    uint32_t retry_lba;
} S;

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t rd32(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}

static bool
__not_in_flash_func(usbpart_got)(uint8_t daddr,
                                 tuh_msc_complete_data_t const *cb) {
    (void)daddr;
    if ((!S.active))
        return true;
    S.got_ok = ((cb->csw->status == 0));
#ifdef PICO_ON_DEVICE
    S.got_status = cb->csw->status;
    S.got_residue = cb->csw->data_residue;
#endif
    S.got = true;
    return true;
}

// 走査を終える。バッファを返し、区画の表を「読めた」として公開する。
// 「読めなかった」で終えるときは下の finish_no_media / finish_unreadable を使う
// （容量を 0 にして、ファイラー側が古い区画を開かないようにする）。
// 1 セクタの受け場は起動時に取っておく（2026-11-13、#78: ほかが SRAM を使い切ってもドライブを見つけられるように）。返さない
static uint8_t *part_buf;
void usbpart_reserve(void) {
    if ((!part_buf))
        part_buf = app_alloc_high(SEC, 4, "partition scan");
}
static void buf_drop(void) {
    if ((S.buf && (S.buf != part_buf)))
        app_free(S.buf);
    S.buf = NULL;
}
static void finish(void) {
    D[S.msc].state = ST_DONE;
    buf_drop();
    S.active = false;
}

// 媒体が無い（HDD の電源が切れている等）: 容量 0 のまま終える。BOT は立て直さない
// （機器が本当に消えているだけなので、リセットしても意味が無い）。
static void finish_no_media(void) {
    usbmsc_set_capacity(S.msc, 0, SEC);
    finish();
}

// 読めない（時間切れ・同じ段のやり直しが尽きた）: BOT を立て直し、区画 0 個で終える。
// 次のポーリングで、機器がまだいれば最初から読み直す。
static void finish_unreadable(void) {
    usbata_bot_reset(S.daddr);
    usbmsc_set_capacity(S.msc, 0, SEC);
    D[S.msc].n = 0;
    finish();
}

// 容量を読む段か（READ CAPACITY / REQUEST SENSE のやり直し）。read_done の分岐を読みやすくする。
static bool step_is_capacity(uint8_t step) {
    return (
        (((step == STEP_CAP) || (step == STEP_SENSE)) || (step == STEP_CAP2)));
}

static void read_sec(uint32_t lba, uint8_t step) {
    S.step = step;
    S.ms = to_ms_since_boot(get_absolute_time());
    S.last_lba = lba;
    // 【2026-10-17】出せなければ（ほかの機器の転送で口が塞がっている）、あとで出し直す。以前はここまでの分で終えていて、HDD と USB メモリを
    // 両方つなぐと、区画の表を読んだあと区画の頭を読めず、USB メモリのファイルシステムが「?」のまま開けなかった（HDD の一覧の読み出しと重なる）。
    // 出し直しても返らなければ、時間切れ（STEP_TIMEOUT_MS）で終える
    S.retry = (!msc512_read(S.daddr, S.lun, S.buf, lba, 1, usbpart_got,
                            0)); // lba は 512 単位
    S.retry_lba = lba;
    S.retry_at = ((S.ms + 20u));
    if ((!S.retry))
        S.retry_count = 0;
#ifdef PICO_ON_DEVICE // 実機の診断のログ
    if (S.retry)
        printf(
            "[part] msc%u addr %u: read of %lu not started (block size %lu, ready %d, msc512 busy %d)\n",
            (unsigned)S.msc, (unsigned)S.daddr, (unsigned long)lba,
            (unsigned long)tuh_msc_get_block_size(S.daddr, S.lun),
            (int)tuh_msc_ready(S.daddr), (int)msc512_busy());
#endif
}

// 区画を足す。lba・sectors は 512 単位（表から読んだ値は addd で k 倍してから）
static void add(uint32_t lba, uint64_t sectors, uint8_t mbr_type,
                const char *label) {
    if (((D[S.msc].n >= USBPART_MAX) || (!sectors)))
        return;
    usbpart_t *p = (&D[S.msc].part[(D[S.msc].n++)]);
    memset(p, 0, sizeof *p);
    p->lba = lba;
    p->sectors = sectors;
    p->mbr_type = mbr_type;
    if (label) {
        size_t l = strlen(label);
        if ((l >= sizeof p->label))
            l = ((sizeof p->label - 1u));
        memcpy(p->label, label, l); // 末尾の 0 は memset 済み
    }
}

static void addd(uint32_t lba, uint64_t sectors, uint8_t mbr_type,
                 const char *label) { // 機器のセクタの単位で
    add((lba * S.k), (sectors * S.k), mbr_type, label);
}

// FAT のブートセクタらしいか（1 セクタ 512〜2048 バイト。MO は 2048、2026-10-17）
static bool fat_vbr(const uint8_t *b) {
    const uint16_t bps = rd16((b + 11));
    return (((((((b[0] == 0xEB) && (b[2] == 0x90)) || (b[0] == 0xE9)) &&
               (((bps == 512u) || (bps == 1024u)) || (bps == 2048u))) &&
              b[13]) &&
             ((b[16] == 1) || (b[16] == 2))));
}

// ---- 区画ごとのファイルシステム ----
static void probe_next(void) {
    if ((S.probe >= D[S.msc].n)) {
        finish();
        return;
    }
    read_sec(D[S.msc].part[S.probe].lba, STEP_VBR);
}

static void copy_label(char *dst, unsigned max, const uint8_t *src,
                       unsigned n) {
    unsigned k = 0;
    for (unsigned i = 0; ((i < n) && ((k + 1u) < max)); (i++))
        dst[(k++)] =
            ((((src[i] >= 0x20u) && (src[i] < 0x7Fu)) ? (char)src[i] : ' '));
    while ((k && (dst[(k - 1)] == ' ')))
        k--;
    dst[k] = 0;
}

// 区画の先頭セクタ（VBR）からファイルシステムを見分ける。
// exFAT / NTFS は OEM 名、FAT は BPB の形とクラスタ数、それ以外は ext の superblock を読む。
static void got_vbr(const uint8_t *b) {
    usbpart_t *p = (&D[S.msc].part[S.probe]);
    if ((!memcmp((b + 3), "EXFAT   ", 8)))
        p->fs = PFS_EXFAT;
    else if ((!memcmp((b + 3), "NTFS    ", 8)))
        p->fs = PFS_NTFS;
    else if (fat_vbr(b)) {
        // FAT: クラスタ数で 12 / 16 / 32（usbfat.c と同じ決め方）。値は BPB のセクタ（bps）の単位
        const uint32_t bps = rd16((b + 11));
        const uint32_t rsvd = rd16((b + 14)), nfats = b[16],
                       root_secs =
                           (((((rd16((b + 17)) * 32u) + bps) - 1u) / bps));
        const uint32_t fatsz =
            ((rd16((b + 22)) ? rd16((b + 22)) : rd32((b + 36))));
        const uint32_t total =
            ((rd16((b + 19)) ? rd16((b + 19)) : rd32((b + 32))));
        const uint32_t meta = (((rsvd + (nfats * fatsz)) + root_secs));
        const uint32_t clusters =
            (((total > meta) ? ((total - meta) / b[13]) : 0u));
        p->fs = (((clusters < 4085u)
                      ? PFS_FAT12
                      : ((clusters < 65525u) ? PFS_FAT16 : PFS_FAT32)));
        const bool f32 = ((rd16((b + 22)) == 0));
        const unsigned sig = ((f32 ? 66u : 38u)), lab = ((f32 ? 71u : 43u));
        if (((b[sig] == 0x29u) && memcmp((b + lab), "NO NAME    ", 11)))
            copy_label(p->label, sizeof p->label, (b + lab), 11);
    } else {          // ext は先頭から 1024 バイト目の superblock を見る
#ifdef PICO_ON_DEVICE // 実機の診断のログ（ホストの試しは出力を読むので出さない）
        printf(
            "[part] msc%u partition %u at %lu: not FAT/exFAT/NTFS: %02x %02x %02x %.8s bps=%u spc=%u nfats=%u sig=%02x%02x\n",
            (unsigned)S.msc, (unsigned)S.probe, (unsigned long)p->lba, b[0],
            b[1], b[2], ((const char *)b + 3), (unsigned)rd16((b + 11)), b[13],
            b[16], b[510], b[511]);
#endif
        read_sec((p->lba + 2u), STEP_EXT);
        return;
    }
    S.probe++;
    probe_next();
}

static void got_ext(const uint8_t *b) {
    usbpart_t *p = (&D[S.msc].part[S.probe]);
    if ((rd16((b + 56)) == 0xEF53u)) { // s_magic
        const uint32_t compat = rd32((b + 92)), incompat = rd32((b + 96));
        p->fs =
            (((incompat & 0x0040u)
                  ? PFS_EXT4
                  : ((compat & 0x0004u) ? PFS_EXT3
                                        : PFS_EXT2))); // extents / has_journal
        if (b[120])
            copy_label(
                p->label, sizeof p->label, (b + 120),
                16); // ボリュームラベルがあれば GPT の区画名より優先（FAT と同じ）
    }
    S.probe++;
    probe_next();
}

// ---- MBR・EBR ----
static bool is_extended(uint8_t t) {
    return ((((t == 0x05u) || (t == 0x0Fu)) || (t == 0x85u)));
}

static void got_ebr(const uint8_t *b) {
    if (((b[510] != 0x55u) || (b[511] != 0xAAu))) {
        S.probe = 0;
        probe_next();
        return;
    }
    const uint8_t *e0 = ((b + 446)), *e1 = ((b + 462));
    if ((e0[4] && (!is_extended(e0[4]))))
        addd((S.ebr + rd32((e0 + 8))), rd32((e0 + 12)), e0[4],
             NULL); // 論理区画（この EBR から相対）
    if ((((is_extended(e1[4]) && rd32((e1 + 8))) &&
          ((++S.ebr_count) < EBR_MAX)) &&
         (D[S.msc].n < USBPART_MAX))) {
        S.ebr = ((S.ext_base +
                  rd32((e1 + 8)))); // 次の EBR（拡張区画の先頭から相対）
        read_sec((S.ebr * S.k), STEP_EBR);
        return;
    }
    S.probe = 0;
    probe_next();
}

static bool looks_like_vbr(const uint8_t *b) {
    return (((fat_vbr(b) || (!memcmp((b + 3), "EXFAT   ", 8))) ||
             (!memcmp((b + 3), "NTFS    ", 8))));
}

static void got_mbr(const uint8_t *b) {
    const usbmsc_t *m = usbmsc_get(S.msc);
    if (((looks_like_vbr(b) || (b[510] != 0x55u)) ||
         (b[511] != 0xAAu))) { // 区画の表が無い: 全体が1つ
        D[S.msc].scheme = PSCHEME_NONE;
        add(0, usbmsc_secs512(m), 0, NULL);
        if ((!D[S.msc].n)) {
            finish();
            return;
        }
        S.probe = 0;
        got_vbr(b); // いま読んだセクタがそのままブートセクタ
        return;
    }
    for (unsigned k = 0; (k < 4); (k++))
        if ((b[((446 + (k * 16)) + 4)] == 0xEEu)) { // GPT の保護用 MBR
            D[S.msc].scheme = PSCHEME_GPT;
            read_sec(S.k, STEP_GPT_HDR); // 機器のセクタ 1
            return;
        }
    D[S.msc].scheme = PSCHEME_MBR;
    S.ext_base = 0;
    for (unsigned k = 0; (k < 4); (k++)) {
        const uint8_t *e = (((b + 446) + (k * 16)));
        if ((!e[4]))
            continue;
        if (is_extended(e[4])) {
            if ((!S.ext_base))
                S.ext_base = rd32((e + 8));
            continue;
        }
        addd(rd32((e + 8)), rd32((e + 12)), e[4], NULL);
    }
    if (S.ext_base) {
        S.ebr = S.ext_base;
        S.ebr_count = 0;
        read_sec((S.ebr * S.k), STEP_EBR);
        return;
    }
    S.probe = 0;
    probe_next();
}

// ---- GPT ----
static void got_gpt_hdr(const uint8_t *b) {
    if ((memcmp(b, "EFI PART", 8) || rd32((b + 76)))) {
        S.probe = 0;
        probe_next();
        return;
    }
    const uint32_t esize = rd32((b + 84)), count = rd32((b + 80));
    if ((((esize < 128u) || (esize > SEC)) || (esize & (esize - 1u)))) {
        S.probe = 0;
        probe_next();
        return;
    }
    S.gpt_lba = rd32((b + 72));
    S.gpt_esize = esize;
    S.gpt_secs = (((((count * esize) + SEC) - 1u) / SEC));
    if ((S.gpt_secs > GPT_SECS_MAX))
        S.gpt_secs = GPT_SECS_MAX;
    S.gpt_i = 0;
    read_sec((S.gpt_lba * S.k), STEP_GPT_ENT);
}

// GPT の区画名（UTF-16LE、36 文字）を UTF-8 に
static void gpt_name(const uint8_t *e, char *out, unsigned max) {
    unsigned k = 0;
    for (unsigned i = 0; (i < 36); (i++)) {
        const uint16_t c = rd16(((e + 56) + (i * 2u)));
        if ((!c))
            break;
        if ((c < 0x80u)) {
            if (((k + 1u) >= max))
                break;
            out[(k++)] = (char)c;
        } else if ((c < 0x800u)) {
            if (((k + 2u) >= max))
                break;
            out[(k++)] = (char)(0xC0u | (c >> 6));
            out[(k++)] = (char)(0x80u | (c & 0x3Fu));
        } else {
            if (((k + 3u) >= max))
                break;
            out[(k++)] = (char)(0xE0u | (c >> 12));
            out[(k++)] = (char)(0x80u | ((c >> 6) & 0x3Fu));
            out[(k++)] = (char)(0x80u | (c & 0x3Fu));
        }
    }
    out[k] = 0;
}

static void got_gpt_ent(const uint8_t *b) {
    bool any = false;
    for (uint32_t o = 0; ((o + S.gpt_esize) <= SEC); (o += S.gpt_esize)) {
        const uint8_t *e = ((b + o));
        bool used = false;
        for (unsigned i = 0; (i < 16); (i++))
            if (e[i]) {
                used = true;
                break;
            }
        if ((!used))
            continue;
        any = true;
        if (rd32((e + 36)))
            continue; // 2TB を超える位置から始まる（READ(10) では読めない）
        const uint64_t first = rd32((e + 32)),
                       last = (((uint64_t)rd32((e + 40)) |
                                ((uint64_t)rd32((e + 44)) << 32)));
        char name[24];
        gpt_name(e, name, sizeof name);
        if ((!strcmp(name, "Basic data partition")))
            name[0] =
                0; // Windows が付ける決まった名前は出さない（どの区画も同じ）
        addd((uint32_t)first, ((last >= first) ? ((last - first) + 1u) : 0u), 0,
             name);
    }
    // 項目は前に詰めて並ぶのがふつう。空のセクタが来たら、そこで終える
    if (((any && ((++S.gpt_i) < S.gpt_secs)) && (D[S.msc].n < USBPART_MAX))) {
        read_sec(((S.gpt_lba * S.k) + S.gpt_i), STEP_GPT_ENT);
        return;
    }
    S.probe = 0;
    probe_next();
}

// 容量を読み直す（2026-10-09）。USB-SATA 変換器は中の HDD を入れ替えてもつながったままなので、マウントのときの値は当てにならない。
// 入れ替えた直後は「注意（unit attention）」で一度失敗するので、REQUEST SENSE で読み捨ててからもう一度。それでも駄目なら媒体なし
static void read_cap(uint8_t step) {
    S.step = step;
    S.ms = to_ms_since_boot(get_absolute_time());
    if ((!tuh_msc_read_capacity(S.daddr, S.lun, (&S.cap), usbpart_got, 0)))
        finish();
}
static void cap_done(bool ok) {
    if ((S.step == STEP_SENSE)) {
        read_cap(STEP_CAP2);
        return;
    }
    if ((!ok)) {
        if ((S.step == STEP_CAP)) {
            S.step = STEP_SENSE;
            S.ms = to_ms_since_boot(get_absolute_time());
            if ((!tuh_msc_request_sense(S.daddr, S.lun, S.sense, usbpart_got,
                                        0)))
                finish();
            return;
        }
        finish_no_media(); // 媒体が無い（HDD の電源が切れている）: 区画は 0 個
        return;
    }
    const uint32_t last = tu_ntohl(S.cap.last_lba),
                   bsize = tu_ntohl(S.cap.block_size);
    const uint8_t k = msc512_factor(
        bsize); // 512・1024・2048 B/セクタ（MO は 2048、2026-10-17）
    if ((k && (last > 0u))) {
        const uint32_t blocks =
            ((last == 0xFFFFFFFFu) ? 0xFFFFFFFFu : (last + 1u));
        usbmsc_set_capacity(S.msc, blocks, bsize);
        S.k = k;
    } else {
        // 2026-12-14: 0411:00A8 等が再 READ_CAPACITY で異常値（bsize=0x1F000000 等）を
        // 返したとき、マウント時の正常なジオメトリを壊さずそのまま使う。
        const usbmsc_t *m = usbmsc_get(S.msc);
        const uint8_t mk = ((m && m->block_count) ? msc512_factor(m->block_size) : 0u);
        if ((!mk)) {
            finish();
            return;
        }
        printf("[part] msc%u: bad re-cap (last=%08lx bsize=%08lx), keeping %lu x %lu\n",
               S.msc, (unsigned long)last, (unsigned long)bsize,
               (unsigned long)m->block_count, (unsigned long)m->block_size);
        S.k = mk;
    }
    read_sec(0, STEP_MBR);
}

// 届いた完了を処理する（usbpart_poll から、アプリ時間）。
// 容量の段（READ CAPACITY / REQUEST SENSE）は cap_done へ、それ以外は got_* へ振り分ける。
// 失敗した段は同じ LBA で最大 3 回までやり直し、それでも駄目なら次へ進む
// （MBR が読めなければ区画 0 個で終える）。
static void read_done(bool ok) {
    if (step_is_capacity(S.step)) {
        cap_done(ok);
        return;
    }
    if ((!ok)) {      // 読めなかった段は少しやり直し、それでも駄目なら飛ばす
#ifdef PICO_ON_DEVICE // 実機の診断のログ（ホストの試しは出力を読むので出さない）
        printf(
            "[part] msc%u addr %u: step %u failed (partition %u, retry %u/3, csw=%u res=%lu)\n",
            (unsigned)S.msc, (unsigned)S.daddr, (unsigned)S.step,
            (unsigned)S.probe, (unsigned)S.step_retry,
            (unsigned)S.got_status, (unsigned long)S.got_residue);
#endif
        if (((S.step_retry < 3u) && (!step_is_capacity(S.step)))) {
            S.step_retry++;
            read_sec(S.last_lba, S.step); // 同じ段をもう一度
            return;
        }
        S.step_retry = 0;
        if (((S.step == STEP_VBR) || (S.step == STEP_EXT))) {
            S.probe++;
            probe_next();
        } else if ((S.step == STEP_MBR))
            finish();
        else {
            S.probe = 0;
            probe_next();
        }
        return;
    }
    S.step_retry = 0;
    switch (S.step) {
    case STEP_MBR:
        got_mbr(S.buf);
        break;
    case STEP_GPT_HDR:
        got_gpt_hdr(S.buf);
        break;
    case STEP_GPT_ENT:
        got_gpt_ent(S.buf);
        break;
    case STEP_EBR:
        got_ebr(S.buf);
        break;
    case STEP_VBR:
        got_vbr(S.buf);
        break;
    case STEP_EXT:
        got_ext(S.buf);
        break;
    default:
        finish();
        break;
    }
}

// ---- 外向き ----
// 区画の走査を 1 段進める。アプリ時間からだけ呼ぶ（USB の完了コールバックは印を付けるだけ）。
// 順番:
//   1. 抜かれた・挿し直された機器の結果を捨てる
//   2. 届いた完了を処理する（次のコマンドもここから出る）
//   3. 口が塞がって出せなかった読み出しを、空くまで出し直す（積み残し 44）
//   4. 走査中の機器が消えた・時間切れなら、区画 0 個で終える
//   5. 手が空いていれば、まだ調べていない機器の走査を始める
void usbpart_poll(bool io_idle) {
    usbmsc_poll(); // 時間切れの MSC を立て直す（2026-11-04）
    if ((!D)) {    // 初めて: PSRAM から取る（返さない）
        D = pmem_alloc((USBMSC_MAX * sizeof *D), 4, VMEM_HEAP_HIGH,
                       "partitions");
        if ((!D))
            return;
        memset(D, 0, (USBMSC_MAX * sizeof *D));
    }
    for (unsigned i = 0; (i < USBMSC_MAX);
         (i++)) { // 抜かれた・挿し直された機器の結果は捨てる
        const usbmsc_t *m = usbmsc_get(i);
        if (((!m) || (!m->connected))) {
            if ((!(S.active && (S.msc == i))))
                D[i].state = ST_NONE;
            continue;
        }
        if ((((D[i].state != ST_NONE) && (D[i].daddr != m->daddr)) &&
             (!(S.active && (S.msc == i)))))
            D[i].state = ST_NONE;
    }
    if ((S.active && S.got)) {
        S.got = false;
        read_done(S.got_ok);
    } // 届いた完了を処理（次のコマンドもここから出す）
    if ((S.active && S.retry)) {
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        // 口が塞がっている間は待つ。待っている間に時間切れにして「区画なし」にしない（2026-11-05、積み残し 44）。
        // ファイラーがほかのドライブの一覧を読んでいる間は io_idle が false になる。
        if (((!io_idle) || ((int32_t)(now - S.retry_at) < 0))) {
            S.ms = now;
            return;
        }
        S.ms = now;
        if (msc512_read(S.daddr, S.lun, S.buf, S.retry_lba, 1, usbpart_got,
                        0)) {
            S.retry = false;
            S.retry_count = 0;
        } else {
            S.retry_at = ((now + 20u));
            if (((++S.retry_count) >=
                 100u)) { // 約2秒出し直しても駄目: BOT を立て直して次の機会に
                finish_unreadable();
                return;
            }
        }
    }
    if (S.active) {
        const usbmsc_t *m = usbmsc_get(S.msc);
        if ((((!m) || (!m->connected)) || (m->daddr != S.daddr))) {
            buf_drop();
            S.active = false;
            D[S.msc].state = ST_NONE;
        } else if (
            ((!S.retry) &&
             ((to_ms_since_boot(get_absolute_time()) - S.ms) >
              STEP_TIMEOUT_MS))) { // 返らない: 取り下げて、区画 0 個で終える
            finish_unreadable();
        }
        return;
    }
    if ((!io_idle))
        return;
    // 【2026-10-17】機器がつながってから 3 秒は始めない。起動時はハブの先の機器が続けて列挙される。そこへ MO（止まった円盤が回り始めるまで
    // 数秒 NAK を返す）の読み出しが重なると、RP2350 のホストは制御とバルクで 1 本の口（epx）を使うので列挙の制御転送が出られず、
    // 列挙の失敗・ホストの作り直しが続いた
    extern volatile uint32_t usbhost_last_mount_ms;
    if (((to_ms_since_boot(get_absolute_time()) - usbhost_last_mount_ms) <
         3000u))
        return;
    for (unsigned i = 0; (i < USBMSC_MAX); (i++)) {
        const usbmsc_t *m = usbmsc_get(i);
        if (((((!m) || (!m->connected)) || (D[i].state != ST_NONE)) ||
             (!tuh_msc_ready(m->daddr))))
            continue;
        S.buf = ((part_buf ? part_buf : app_alloc(SEC, 4, "partition scan")));
        if ((!S.buf))
            return;
        S.active = true;
        S.got = false;
        S.retry = false;
        S.retry_count = 0;
        S.step_retry = 0;
        S.msc = (uint8_t)i;
        S.daddr = m->daddr;
        S.lun = m->lun;
        D[i].state = ST_SCAN;
        D[i].daddr = m->daddr;
        D[i].n = 0;
        D[i].scheme = PSCHEME_NONE;
        // 2026-12-14: マウント時に既に正常なジオメトリ（block_count > 0 かつ 512/1024/2048 B）が
        // 取れている場合は不要な再 READ_CAPACITY を送らず直接 MBR を読む（0411:00A8 等が再 READ_CAPACITY で
        // BOT 同期ズレを起こして ready=0 / 0 blocks になるのを防ぐ）。
        const uint8_t mk = (m->block_count ? msc512_factor(m->block_size) : 0u);
        if (mk) {
            S.k = mk;
            read_sec(0, STEP_MBR);
        } else {
            read_cap(STEP_CAP);
        }
        return;
    }
}

// 走査し終えた区画の表を返す。まだ走査中・未走査なら -1。
// 返した配列は次に usbpart_rescan するまで有効（PSRAM の D を指す）。
int usbpart_get(unsigned msc, const usbpart_t **parts, uint8_t *scheme) {
    if ((((!D) || (msc >= USBMSC_MAX)) || (D[msc].state != ST_DONE)))
        return -1;
    *parts = D[msc].part;
    *scheme = D[msc].scheme;
    return D[msc].n;
}

// もう一度調べ直す。走査中の機器は、いまの走査を終えてから次のポーリングで始める。
void usbpart_rescan(unsigned msc) {
    if (((D && (msc < USBMSC_MAX)) && (!(S.active && (S.msc == msc)))))
        D[msc].state = ST_NONE;
}
bool usbpart_busy(void) {
    return S.active;
}

const char *usbpart_fs_name(uint8_t fs) {
    static const char *const n[] = {"?",    "FAT12", "FAT16", "FAT32", "exFAT",
                                    "NTFS", "ext2",  "ext3",  "ext4"};
    return (((fs < (sizeof n / sizeof n[0])) ? n[fs] : "?"));
}
