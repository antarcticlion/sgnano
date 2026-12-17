// USB ストレージを 1 セクタ 512 バイトの機器として読み書きする（2026-10-17）。msc512.h を参照。
// 完了の受け口から次のコマンドを出すので SRAM（ファイルごと。FB を表示したまま USB の完了で動く）
#if !defined(PICO_ON_DEVICE) ||                                                \
    !PICO_ON_DEVICE // ホストの試し（test_fs・test_part・test_fat_write など）: 関所が無いので、そのまま写す
#include <string.h>
#define render_qmi_copy(d, s, n) memcpy((d), (s), (n))
#else
#include "video/render.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#endif
#include "input/msc512.h"
#include "psram/psram.h"
#include "mem/appmem.h"
#include <string.h>

#define SEC 512u

// 受け場（SRAM）。いちどに 1 つの操作だけ（TinyUSB の大容量記憶も 1 台に 1 コマンドずつ）。
// (1) 機器のセクタが大きいとき、端の半端なセクタ（1 セクタ）、(2) 呼び手の置き場が PSRAM のとき、まとめて読み書きする分を区切って
// （2026-10-23、ユーザー指示: PSRAM を USB の受け場にしない。かならず一度 SRAM で受けてから写す）
static uint8_t *m5_bounce; // 必要になったときだけ SRAM から取る（2026-10-30）
static bool
    m5_bounce_reserved; // 起動時に先に取った（2026-11-09。msc512_release でも返さない）

static inline bool in_psram(const void *p) {
#ifdef MSC512_HOST_BOUNCE_ALL
    (void)p;
    return true; // ホストの試し: 受け場を通る道を確かめる（ホストのメモリは PSRAM の番地にならない）
#endif
    const uintptr_t a = (uintptr_t)p;
    return ((((a >= PSRAM_CACHED_BASE) &&
              (a < (PSRAM_CACHED_BASE + PSRAM_SIZE_BYTES))) ||
             ((a >= PSRAM_NOCACHE_BASE) &&
              (a < (PSRAM_NOCACHE_BASE + PSRAM_SIZE_BYTES)))));
}

static struct {
    volatile bool busy;
    bool write;
    uint8_t daddr, lun;
    uint8_t *buf; // 呼び手の置き場（読み = 書き込み先、書き = 読み出し元）
    uint32_t lba, left; // 512 単位
    unsigned k;         // 機器の 1 セクタ = 512 x k
    uint32_t blk;       // いま扱っている機器のセクタ
    unsigned off, cnt;  // 半端のとき: セクタの中の位置と数（512 単位）
    uint8_t phase;      // 0 = まとめて、1 = 半端の読み、2 = 半端の書き
    bool bounce; // 呼び手の置き場が PSRAM: まとめて読み書きする分も受け場を通す
    uint32_t gen; // 転送の世代（タイムアウト後に遅れて来た完了を捨てる）
    tuh_msc_complete_cb_t cb;
    uintptr_t arg;
} m5;

// 【2026-11-08】「空いているか見る -> busy を立てる」の間に USB のタスクが割り込むと、2 台の転送が同時に走る。
// RP2350 の HCD はバルクを 1 本ずつしか扱えないので、完了が返らず 30 秒で止まる。印を立てるまでを排他にする
static bool m5_claim(void) {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    const uint32_t s = save_and_disable_interrupts();
    const bool ok = (!m5.busy);
    if (ok)
        m5.busy = true;
    restore_interrupts(s);
    return ok;
#else
    if (m5.busy)
        return false;
    m5.busy = true;
    return true;
#endif
}

unsigned msc512_factor(uint32_t bs) {
    if ((bs == SEC))
        return 1u;
    if (((bs == 1024u) || (bs == 2048u)))
        return ((bs / SEC)); // 4096 は受け場が足りないので扱わない
    return 0u;
}
static tuh_msc_complete_cb_t
    m5_sync_cb;              // SYNCHRONIZE CACHE の受け口（下で使う）
static uint32_t m5_sync_gen; // SYNCHRONIZE CACHE の世代
bool msc512_busy(void) {
    return m5.busy;
}
void msc512_debug(uint8_t *daddr, uint32_t *lba, uint32_t *left) {
    if (daddr)
        *daddr = m5.daddr;
    if (lba)
        *lba = m5.lba;
    if (left)
        *left = m5.left;
}
void msc512_abort(void) {
    m5.gen++; // 遅れて来る完了を捨てる
    m5_sync_gen++;
    m5.busy = false;
    m5.cb = NULL;
    m5.arg = 0;
    m5_sync_cb = NULL;
}

static bool m5_step(void);

static void m5_finish(uint8_t daddr, tuh_msc_complete_data_t const *cbd) {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    watchdog_update(); // 長い転送の完了でもウォッチドッグを撫でる（2026-11-19）
#endif
    tuh_msc_complete_data_t d = (*cbd);
    d.user_arg = m5.arg;
    const tuh_msc_complete_cb_t cb = m5.cb;
    m5.busy = false;
    m5.cb = NULL;
    m5.arg = 0; // 遅れて来た完了で古い受け口を呼ばない
    if (cb)
        cb(daddr, (&d));
}

static bool m5_done(uint8_t daddr, tuh_msc_complete_data_t const *cbd) {
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    watchdog_update(); // 1 コマンドごと（大きいコピーで 2 秒を超えない）
#endif
    if ((cbd->user_arg != (uintptr_t)m5.gen))
        return true; // タイムアウト前の転送の完了: 何もしない
    if ((cbd->csw->status != 0)) {
        m5_finish(daddr, cbd);
        return true;
    }                      // 失敗: 呼び手へそのまま
    if ((m5.phase == 0)) { // まとめて読み書きした（cnt にまとめた数、512 単位）
        if ((m5.bounce && (!m5.write)))
            render_qmi_copy(
                m5.buf, m5_bounce,
                (m5.cnt * SEC));  // 受け場から呼び手の置き場（PSRAM）へ
    } else if ((m5.phase == 1)) { // 半端のセクタを読んだ
        if ((!m5.write))
            render_qmi_copy(m5.buf, (m5_bounce + (m5.off * SEC)),
                            (m5.cnt * SEC));
        else { // 書く: 変えて書き戻す
            render_qmi_copy((m5_bounce + (m5.off * SEC)), m5.buf,
                            (m5.cnt * SEC));
            m5.phase = 2;
            // 完了の世代を渡す。0 だと m5_done が古い完了として捨て、部分セクタの書き込みが終わらない
            if ((!tuh_msc_write10(m5.daddr, m5.lun, m5_bounce, m5.blk, 1,
                                  m5_done, m5.gen))) {
                msc_csw_t fail_csw = (*cbd->csw);
                fail_csw.status = 1u;
                tuh_msc_complete_data_t fail_cbd = (*cbd);
                fail_cbd.csw = (&fail_csw);
                m5_finish(daddr, (&fail_cbd));
            }
            return true;
        }
    }
    m5.buf += ((m5.cnt * SEC));
    m5.lba += m5.cnt;
    m5.left -= m5.cnt;
    if ((!m5.left)) {
        m5_finish(daddr, cbd);
        return true;
    }
    if ((!m5_step())) {
        msc_csw_t fail_csw = (*cbd->csw);
        fail_csw.status = 1u;
        tuh_msc_complete_data_t fail_cbd = (*cbd);
        fail_cbd.csw = (&fail_csw);
        m5_finish(daddr, (&fail_cbd));
    }
    return true;
}

// 次の 1 コマンドを出す
static bool m5_step(void) {
    const unsigned k = m5.k;
    m5.blk = ((m5.lba / k));
    m5.off = ((m5.lba % k));
    if (((m5.off == 0u) &&
         (m5.left >= k))) { // 機器のセクタにそろっている: まとめて
        uint32_t nb = ((m5.left / k));
        if ((nb > 0xFFFFu))
            nb = 0xFFFFu;
        if ((m5.bounce && (nb > (MSC512_BOUNCE / (SEC * k)))))
            nb = ((MSC512_BOUNCE / (SEC * k))); // 受け場に入る分ずつ
        m5.cnt = ((nb * k));
        m5.phase = 0;
        uint8_t *p = ((m5.bounce ? m5_bounce : m5.buf));
        if ((m5.bounce && m5.write))
            render_qmi_copy(
                m5_bounce, m5.buf,
                (m5.cnt * SEC)); // 呼び手の置き場（PSRAM）から受け場へ
        return ((m5.write ? tuh_msc_write10(m5.daddr, m5.lun, p, m5.blk,
                                            (uint16_t)nb, m5_done, m5.gen)
                          : tuh_msc_read10(m5.daddr, m5.lun, p, m5.blk,
                                           (uint16_t)nb, m5_done, m5.gen)));
    }
    m5.cnt = ((k - m5.off)); // 半端: このセクタの中の分だけ
    if ((m5.cnt > m5.left))
        m5.cnt = m5.left;
    m5.phase = 1;
    return tuh_msc_read10(m5.daddr, m5.lun, m5_bounce, m5.blk, 1, m5_done,
                          m5.gen);
}

static bool m5_start(bool write, uint8_t daddr, uint8_t lun, void *buf,
                     uint32_t lba, uint16_t n, tuh_msc_complete_cb_t cb,
                     uintptr_t arg) {
    const unsigned k = msc512_factor(tuh_msc_get_block_size(daddr, lun));
    const bool bounce = in_psram(buf);
    // 【2026-11-08】512 バイトの機器で SRAM の置き場でも、近道をせずに m5 を通す。近道は m5.busy を立てないので、
    // G: の読み出しと A: の書き込みが同時に走り、RP2350 の HCD（バルクが 1 本）で完了が返らなくなっていた
    if (((!k) || (!n)))
        return false;
    if ((!m5_claim()))
        return false;
    if ((!tuh_msc_ready(daddr))) {
        m5.busy = false;
        return false;
    }
    if ((((k != 1u) || bounce) && (!m5_bounce))) {
        // 上の端から（2026-11-07）: 下から取ると、ファイラーの一覧の置き場を返したあとの空きの真ん中に残り、
        // 50KB の空きが 35KB と 15KB に割れて一覧の置き場が取り直せなかった（「一覧のためのメモリが足りません」）
        m5_bounce = app_alloc_high(MSC512_BOUNCE, 4, "msc512 bounce");
        if ((!m5_bounce)) {
            m5.busy = false;
            return false;
        }
    }
    m5.write = write;
    m5.daddr = daddr;
    m5.lun = lun;
    m5.buf = (uint8_t *)buf;
    m5.bounce = bounce;
    m5.lba = lba;
    m5.left = n;
    m5.k = k;
    m5.cb = cb;
    m5.arg = arg;
    m5.gen++;
    if ((!m5_step())) {
        m5.busy = false;
        return false;
    }
    return true;
}

bool msc512_read(uint8_t daddr, uint8_t lun, void *buf, uint32_t lba,
                 uint16_t n, tuh_msc_complete_cb_t cb, uintptr_t arg) {
    return m5_start(false, daddr, lun, buf, lba, n, cb, arg);
}

// SYNCHRONIZE CACHE(10): 書き込みを機器の媒体へ確定させる（2026-11-08。コピーの区切りで呼ぶ保険）。
// データ段は無い。m5.busy でほかの MSC と直列にする
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
static msc_cbw_t m5_sync_cbw;
static uintptr_t m5_sync_arg;
static bool
__not_in_flash_func(m5_sync_done)(uint8_t daddr,
                                  tuh_msc_complete_data_t const *cbd) {
    if ((cbd->user_arg != (uintptr_t)m5_sync_gen))
        return true; // 古い完了
    m5.busy = false;
    const tuh_msc_complete_cb_t cb = m5_sync_cb;
    m5_sync_cb = NULL;
    tuh_msc_complete_data_t d = (*cbd);
    d.user_arg = m5_sync_arg;
    if (cb)
        cb(daddr, (&d));
    return true;
}
bool msc512_sync(uint8_t daddr, uint8_t lun, tuh_msc_complete_cb_t cb,
                 uintptr_t arg) {
    if ((!m5_claim()))
        return false;
    if ((!tuh_msc_ready(daddr))) {
        m5.busy = false;
        return false;
    }
    memset((&m5_sync_cbw), 0, sizeof m5_sync_cbw);
    m5_sync_cbw.signature = MSC_CBW_SIGNATURE;
    m5_sync_cbw.tag = 0x53594E43u; // "SYNC"
    m5_sync_cbw.total_bytes = 0;
    m5_sync_cbw.dir = 0;
    m5_sync_cbw.lun = lun;
    m5_sync_cbw.cmd_len = 10;
    m5_sync_cbw.command[0] = 0x35; // SYNCHRONIZE CACHE(10)
    m5_sync_cb = cb;
    m5_sync_arg = arg;
    m5_sync_gen++;
    if ((!tuh_msc_scsi_command(daddr, (&m5_sync_cbw), NULL, m5_sync_done,
                               m5_sync_gen))) {
        m5.busy = false;
        m5_sync_cb = NULL;
        return false;
    }
    return true;
}
#else
bool msc512_sync(uint8_t daddr, uint8_t lun, tuh_msc_complete_cb_t cb,
                 uintptr_t arg) {
    (void)daddr;
    (void)lun;
    (void)cb;
    (void)arg;
    return false; // ホストの試しでは使わない
}
#endif
bool msc512_write(uint8_t daddr, uint8_t lun, const void *buf, uint32_t lba,
                  uint16_t n, tuh_msc_complete_cb_t cb, uintptr_t arg) {
    return m5_start(true, daddr, lun, (void *)buf, lba, n, cb, arg);
}

// 使っていないときは受け場を SRAM へ返す（Python のローレゾ面のため。2026-10-30）。
// ただし起動時に先に取ったものは返さない（返すと次の USB で取れないことがある。2026-11-09）
void msc512_release(void) {
    if (m5_bounce_reserved)
        return;
    if (((!m5.busy) && m5_bounce)) {
        app_free(m5_bounce);
        m5_bounce = NULL;
    }
}

// 起動時に 4KB の受け場を先に取る（ファイラーの一覧・fs の作業場より前）
void msc512_reserve(void) {
    if ((!m5_bounce))
        m5_bounce = app_alloc_high(MSC512_BOUNCE, 4, "msc512 bounce");
    if (m5_bounce)
        m5_bounce_reserved = true;
}
