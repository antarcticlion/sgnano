// NEC PC-9801SX 互換エミュレータ SGX フロントエンド（2026-12-06）。
// 386SX / EGC 16色 / uPD7220 GDC / バスマウス / 軽量 22.05kHz YM2608B (86)・
// YM2203 (26K) + 86 PCM / FDD 2台 R/W / 多形式 HDD 2台 R/W /
// DOS INT 2Fh ネットワークドライブ / .e98 設定 / 引数なしファイル選択。
//
// 使い方:
//   pc98emu.sgx                     (引数なし: 共通ファイル選択画面を起動)
//   pc98emu.sgx <config.e98>        (.e98 設定ファイルで起動)
//   pc98emu.sgx [-26k|-86] [-net Z=A:/dir] <fdd_or_hdd_image>
// 終了: F12 キー
#include "cfg98.h"
#include "disk98.h"
#include "netdrv98.h"
#include "opna_synth.h"
#include "pc98.h"
#include "sgx_api.h"
#include "storage/vimg_fmt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;
extern uint16_t pc98_jis_to_ucs2(uint8_t vram_lo, uint8_t vram_hi);

#define PC98_AUDIO_RATE 22050u
#define PC98_AUDIO_CHUNK 256u
#define PC98_AUDIO_HW_CAP 2047u
#define PC98_AUDIO_TARGET_BUF 1408u
#define PC98_SRAM_KEEP 16384u // ファーム・テキスト面用に常に残す連続 SRAM
#define PC98_ARENA_ALIGN(n) ((((n) + 63u) & (~63u)))

// FDD スロット (RAM キャッシュ + Raw/FDI 即時書き戻し)
typedef struct {
  bool present;
  uint8_t *mem;
  sgx_file_t *fp;
  uint32_t data_off;
  uint32_t sectors;
  uint16_t sec_size;
  bool read_only;
  bool can_writeback;
} sgx98_fd_t;

// HDD スロット (ストリーミング ra_read / ra_write、大容量対応)
typedef struct {
  bool present;
  sgx_file_t *fp;
  disk98_hdd_info_t info;
  bool read_only;
} sgx98_hd_t;

// ネットワークドライブ ファイルハンドル (読込は ra_read、書込はメモリバッファ)
typedef struct {
  char path[NETDRV98_PATH_MAX];
  sgx_file_t *fp;
  uint8_t *wbuf;
  uint32_t wcap;
  uint32_t size;
  bool dirty;
} sgx98_netfh_t;

typedef struct {
  netdrv98_dirent_t *out;
  uint32_t max_out;
  uint32_t count;
} sgx98_netlist_t;

static sgx98_fd_t g_fd[2];
static sgx98_hd_t g_hd[2];
static netdrv98_t g_net;
static bool g_net_active = false;
static uint8_t g_io_scratch[8192]; // .e98 / HDD ヘッダ読込共用（malloc 回避）
static uint8_t *g_net_pool = NULL;
static uint32_t g_net_pool_cap = 0u;
static uint32_t g_net_pool_pos = 0u;

static bool g_gfx_mode_on = false;
static bool g_pegc_on = false; // PEGC 256色（モード 3）で表示中
static bool g_last_text_on = true;
static bool g_display_blanked = false;
static bool g_status_drawn = false;
static uint32_t g_last_tcell_cp[2000];
static uint32_t g_last_tcell_attr[2000];
static int16_t g_pcm_buf[(PC98_AUDIO_CHUNK * 2u)];
static uint16_t g_last_pal[16];
static bool g_force_gfx_redraw[2] = {true, true};
static uint32_t *g_fb_shadow[2] = {NULL, NULL};
static bool g_fb_shadow_valid[2] = {false, false};
static uint8_t g_last_disp_bank = 0xFFu;
static volatile bool g_audio_stop = false;
static bool g_synth_in_sram = false;
static int32_t g_mouse_prev_x = 0;
static int32_t g_mouse_prev_y = 0;
static bool g_mouse_inited = false;

static void *synth_alloc_cb(uint32_t sz) {
#if defined(__arm__)
  if ((sgx->sram_largest() >= (sz + PC98_SRAM_KEEP))) {
    void *p = sgx->sram_alloc(sz, 8u);
    if (p) {
      g_synth_in_sram = true;
      return p;
    }
  }
#endif
  g_synth_in_sram = false;
  return sgx->psram_alloc(sz, 64u);
}

static void synth_free_cb(void *p) {
  if ((!p)) {
    return;
  }
  if (g_synth_in_sram) {
    sgx->sram_free(p);
    g_synth_in_sram = false;
  } else {
    sgx->psram_free(p);
  }
}

static void *net_alloc_cb(uint32_t sz) {
  uint32_t need = PC98_ARENA_ALIGN(sz);
  if ((g_net_pool && ((g_net_pool_pos + need) <= g_net_pool_cap))) {
    void *p = ((g_net_pool + g_net_pool_pos));
    g_net_pool_pos += need;
    return p;
  }
  return malloc(sz);
}

static void net_free_cb(void *p) {
  if ((!p)) {
    return;
  }
  if ((g_net_pool &&
       (((uint8_t *)p >= g_net_pool) &&
        ((uint8_t *)p < (g_net_pool + g_net_pool_cap))))) {
    return; // 単一アリーナ一括解放で回収される
  }
  free(p);
}

static void pc98_audio_worker(void *arg) {
  pc98_synth_t *s = (pc98_synth_t *)arg;
  while (((!g_audio_stop) && (!sgx->stop_requested()))) {
    if ((!pc98_synth_worker_step(s))) {
      sgx->sleep_us(1000u);
    }
  }
}

static void advance_audio_samples(pc98_machine_t *pc, pc98_synth_t *synth,
                                  uint32_t samples) {
  uint32_t left = samples;
  while ((left > 0u)) {
    uint32_t to_irq =
        pc98_opna_samples_to_next_irq((&pc->opna), PC98_AUDIO_RATE);
    uint32_t step = ((((to_irq > 0u) && (to_irq < left)) ? to_irq : left));
    if ((synth && pc98_synth_is_async(synth))) {
      pc98_synth_advance(synth, step);
    }
    bool irq12_en = (((pc->pic[1].imr & 0x10u) == 0u));
    bool fired = pc98_opna_tick_samples(pc, step, PC98_AUDIO_RATE);
    left -= step;
    if ((fired && irq12_en)) {
      // Timer A/B 発報サンプル時刻を固定したまま、常駐ドライバ (PMD86 等) が
      // status クリアと IRQ 12 IMR 復帰を終えるまで全チャネル書込を完走させる
      uint32_t budget = 64000u;
      while (((budget > 0u) && (((pc->opna.status & 0x03u) != 0u) ||
                                ((pc->pic[1].imr & 0x10u) != 0u)))) {
        uint32_t ran = pc98_run(pc, 512u);
        if (((ran == 0u) || pc->cpu.halted)) {
          break;
        }
        budget = (((ran < budget) ? (budget - ran) : 0u));
      }
    }
  }
}

static void pump_audio(pc98_machine_t *pc, const pc98_synth_t *synth,
                       bool *audio_ok, uint32_t *idle_chunks) {
  bool active = pc98_opna_audio_active((&pc->opna));
  if ((active && (!(*audio_ok)))) {
    (*audio_ok) = ((sgx->stream_open(0u, PC98_AUDIO_RATE) == 0));
    (*idle_chunks) = 0u;
  }
  if ((*audio_ok)) {
    bool is_async = ((synth && pc98_synth_is_async(synth)));
    if (active) {
      (*idle_chunks) = 0u;
      for (uint32_t ch = 0u; (ch < 8u); (ch++)) {
        uint32_t sp = sgx->stream_space(0u);
        uint32_t n = sp;
        if ((n > PC98_AUDIO_CHUNK)) {
          n = PC98_AUDIO_CHUNK;
        }
        if (is_async) {
          uint32_t avail = pc98_synth_pcm_avail(synth);
          if ((avail < n)) {
            n = avail;
          }
          if ((n < 64u)) {
            break;
          }
        } else if ((n < PC98_AUDIO_CHUNK)) {
          break;
        }
        pc98_opna_mix((&pc->opna), g_pcm_buf, n, PC98_AUDIO_RATE);
        (void)sgx->stream_write(0u, g_pcm_buf, n);
        if (pc->opna.pcm86_irq_pending) {
          pc->opna.pcm86_irq_pending = false;
          pc98_raise_irq(pc, 12u);
          (void)pc98_run(pc, 12000u);
        }
      }
    } else {
      if (is_async) {
        uint32_t avail = pc98_synth_pcm_avail(synth);
        uint32_t sp = sgx->stream_space(0u);
        uint32_t n = (((avail < sp) ? avail : sp));
        if ((n > PC98_AUDIO_CHUNK)) {
          n = PC98_AUDIO_CHUNK;
        }
        if ((n > 0u)) {
          pc98_opna_mix((&pc->opna), g_pcm_buf, n, PC98_AUDIO_RATE);
          (void)sgx->stream_write(0u, g_pcm_buf, n);
          return;
        }
        if ((pc98_synth_pipe_depth(synth) > 0u)) {
          return;
        }
      }
      memset(g_pcm_buf, 0, sizeof(g_pcm_buf));
      while ((sgx->stream_space(0u) >= PC98_AUDIO_CHUNK)) {
        (void)sgx->stream_write(0u, g_pcm_buf, PC98_AUDIO_CHUNK);
        (*idle_chunks)++;
        if (((*idle_chunks) >= 48u)) {
          sgx->stream_close(0u);
          (*audio_ok) = false;
          (*idle_chunks) = 0u;
          break;
        }
      }
    }
  }
}

// ---- FDD 読み書きコールバック（Raw / FDI は即時ファイル書き戻し）----
static bool sgx98_fd_rd(void *ctx, uint32_t lba, uint8_t *buf, uint16_t ssz) {
  const sgx98_fd_t *d = (const sgx98_fd_t *)ctx;
  if ((((!d->present) || (lba >= d->sectors)) || (ssz != d->sec_size))) {
    return false;
  }
  memcpy(buf, (d->mem + (lba * (uint32_t)ssz)), ssz);
  return true;
}

static bool sgx98_fd_wr(void *ctx, uint32_t lba, const uint8_t *buf,
                        uint16_t ssz) {
  sgx98_fd_t *d = (sgx98_fd_t *)ctx;
  if (((((!d->present) || d->read_only) || (lba >= d->sectors)) ||
       (ssz != d->sec_size))) {
    return false;
  }
  memcpy((d->mem + (lba * (uint32_t)ssz)), buf, ssz);
  if ((d->can_writeback && d->fp)) {
    uint32_t off = ((d->data_off + (lba * (uint32_t)ssz)));
    (void)sgx->ra_write(d->fp, off, buf, (uint32_t)ssz);
  }
  return true;
}

// ---- HDD 読み書きコールバック（512B 境界 RMW 対応）----
static bool sgx98_hd_rd(void *ctx, uint32_t lba, uint8_t *buf, uint16_t ssz) {
  sgx98_hd_t *d = (sgx98_hd_t *)ctx;
  if (((((!d->present) || (!d->fp)) || (lba >= d->info.total_sectors)) ||
       (ssz != d->info.sec_size))) {
    return false;
  }
  uint32_t off = ((d->info.data_off + (lba * (uint32_t)ssz)));
  return ((sgx->ra_read(d->fp, off, buf, (uint32_t)ssz) == 0));
}

static bool sgx98_hd_wr(void *ctx, uint32_t lba, const uint8_t *buf,
                        uint16_t ssz) {
  sgx98_hd_t *d = (sgx98_hd_t *)ctx;
  if ((((((!d->present) || (!d->fp)) || d->read_only) ||
        (lba >= d->info.total_sectors)) ||
       (ssz != d->info.sec_size))) {
    return false;
  }
  uint32_t off = ((d->info.data_off + (lba * (uint32_t)ssz)));
  if ((((off & 511u) == 0u) && ((ssz & 511u) == 0u))) {
    return ((sgx->ra_write(d->fp, off, buf, (uint32_t)ssz) == 0));
  }
  // 256B セクタや 512B 非整列ヘッダ (.thd 等) は 512B 単位で RMW
  uint32_t blk = ((off & (~511u)));
  uint32_t sub = ((off & 511u));
  uint8_t sec512[512];
  if ((sgx->ra_read(d->fp, blk, sec512, 512u) != 0)) {
    return false;
  }
  memcpy((sec512 + sub), buf, ssz);
  return ((sgx->ra_write(d->fp, blk, sec512, 512u) == 0));
}

// ---- ネットワークドライブ SGX VFS アダプタ ----
static bool sgx_net_stat(void *user, const char *path, bool *is_dir,
                         uint32_t *size, uint8_t *attr) {
  (void)user;
  sgx_stat_t st;
  if ((sgx->stat(path, (&st)) != 0)) {
    return false;
  }
  if (is_dir) {
    (*is_dir) = st.is_dir;
  }
  if (size) {
    (*size) = st.size;
  }
  if (attr) {
    (*attr) = st.attr;
  }
  return true;
}

static void sgx_net_list_cb(const sgx_dirent_t *d, void *user) {
  sgx98_netlist_t *nl = (sgx98_netlist_t *)user;
  if ((((!d) || (!d->name)) || (nl->count >= nl->max_out))) {
    return;
  }
  netdrv98_dirent_t *e = (&nl->out[nl->count]);
  memset(e, 0, sizeof(*e));
  (void)snprintf(e->name, sizeof(e->name), "%s", d->name);
  e->size = d->size;
  e->is_dir = d->is_dir;
  e->attr = d->attr;
  nl->count++;
}

static uint32_t sgx_net_list(void *user, const char *dir,
                             netdrv98_dirent_t *out, uint32_t max_out) {
  (void)user;
  sgx98_netlist_t nl;
  nl.out = out;
  nl.max_out = max_out;
  nl.count = 0u;
  (void)sgx->list(dir, sgx_net_list_cb, (&nl));
  return nl.count;
}

static bool sgx_net_flush_fh(sgx98_netfh_t *f) {
  if (((!f) || (!f->dirty))) {
    return true;
  }
  if (f->fp) {
    sgx->ra_close(f->fp);
    f->fp = NULL;
  }
  const uint8_t *src = ((f->wbuf ? f->wbuf : (const uint8_t *)""));
  int rc = sgx->write_file(f->path, src, f->size);
  if ((rc == 0)) {
    f->dirty = false;
    return true;
  }
  return false;
}

static bool sgx_net_ensure_wbuf(sgx98_netfh_t *f, uint32_t need) {
  if ((!f->wbuf)) {
    uint32_t cap = (((need > f->size) ? need : f->size));
    if ((cap < 4096u)) {
      cap = 4096u;
    }
    uint8_t *b = (uint8_t *)malloc(cap);
    if ((!b)) {
      return false;
    }
    memset(b, 0, cap);
    if (((f->size > 0u) && f->fp)) {
      (void)sgx->ra_read(f->fp, 0u, b, f->size);
    }
    f->wbuf = b;
    f->wcap = cap;
    return true;
  }
  if ((need <= f->wcap)) {
    return true;
  }
  uint32_t ncap = f->wcap;
  while ((ncap < need)) {
    ncap = ((ncap * 2u));
    if ((ncap > ((1024u * 1024u)))) {
      ncap = need;
      break;
    }
  }
  uint8_t *nb = (uint8_t *)realloc(f->wbuf, ncap);
  if ((!nb)) {
    return false;
  }
  memset((nb + f->wcap), 0, (ncap - f->wcap));
  f->wbuf = nb;
  f->wcap = ncap;
  return true;
}

static void *sgx_net_open(void *user, const char *path, bool create, bool trunc,
                          uint32_t *size_out) {
  (void)user;
  sgx98_netfh_t *f = (sgx98_netfh_t *)calloc(1u, sizeof(*f));
  if ((!f)) {
    return NULL;
  }
  (void)snprintf(f->path, sizeof(f->path), "%s", path);
  if (create) {
    if ((sgx->write_file(path, "", 0u) != 0)) {
      free(f);
      return NULL;
    }
    f->size = 0u;
    f->dirty = true;
    if (size_out) {
      (*size_out) = 0u;
    }
    return f;
  }
  int err = 0;
  f->fp = sgx->ra_open(path, (&err));
  if ((!f->fp)) {
    free(f);
    return NULL;
  }
  f->size = ((trunc ? 0u : sgx->ra_size(f->fp)));
  if (trunc) {
    f->dirty = true;
  }
  if (size_out) {
    (*size_out) = f->size;
  }
  return f;
}

static void sgx_net_close(void *user, void *fh) {
  (void)user;
  sgx98_netfh_t *f = (sgx98_netfh_t *)fh;
  if ((!f)) {
    return;
  }
  (void)sgx_net_flush_fh(f);
  if (f->fp) {
    sgx->ra_close(f->fp);
  }
  free(f->wbuf);
  free(f);
}

static int32_t sgx_net_read(void *user, void *fh, uint32_t off, uint8_t *dst,
                            uint32_t len) {
  (void)user;
  sgx98_netfh_t *f = (sgx98_netfh_t *)fh;
  if (((!f) || (off >= f->size))) {
    return 0;
  }
  uint32_t avail = ((f->size - off));
  if ((len > avail)) {
    len = avail;
  }
  if (f->wbuf) {
    memcpy(dst, (f->wbuf + off), len);
    return (int32_t)len;
  }
  if ((!f->fp)) {
    return 0;
  }
  if ((sgx->ra_read(f->fp, off, dst, len) != 0)) {
    return -1;
  }
  return (int32_t)len;
}

static int32_t sgx_net_write(void *user, void *fh, uint32_t off,
                             const uint8_t *src, uint32_t len,
                             uint32_t *new_size) {
  (void)user;
  sgx98_netfh_t *f = (sgx98_netfh_t *)fh;
  if ((!f)) {
    return -1;
  }
  uint32_t end = ((off + len));
  if ((!sgx_net_ensure_wbuf(f, end))) {
    return -1;
  }
  memcpy((f->wbuf + off), src, len);
  if ((end > f->size)) {
    f->size = end;
  }
  f->dirty = true;
  if (new_size) {
    (*new_size) = f->size;
  }
  return (int32_t)len;
}

static bool sgx_net_trunc(void *user, const char *path, void **fh_io,
                          uint32_t new_size) {
  (void)user;
  (void)path;
  sgx98_netfh_t *f = (sgx98_netfh_t *)(*fh_io);
  if ((!f)) {
    return false;
  }
  if (((new_size > 0u) && (!sgx_net_ensure_wbuf(f, new_size)))) {
    return false;
  }
  f->size = new_size;
  f->dirty = true;
  return sgx_net_flush_fh(f);
}

static bool sgx_net_remove(void *user, const char *path) {
  (void)user;
  return ((sgx->remove(path) == 0));
}

static bool sgx_net_mkdir(void *user, const char *path) {
  (void)user;
  return ((sgx->mkdir(path) == 0));
}

static bool sgx_net_rename(void *user, const char *old_p, const char *new_p) {
  (void)user;
  return ((sgx->rename(old_p, new_p) == 0));
}

// ---- 高速テキスト・グラフィック描画（行単位 dirty + セル差分 + バッチ）----
static uint16_t pal4_to_rgb555(const pc98_video_t *v, uint8_t idx) {
  return sgx->rgb(((unsigned)v->pal_rgb[idx][0] * 17u),
                  ((unsigned)v->pal_rgb[idx][1] * 17u),
                  ((unsigned)v->pal_rgb[idx][2] * 17u));
}

static const uint16_t g_p4_lut[16] = {
    0x0000u, 0x0100u, 0x1000u, 0x1100u, 0x0001u, 0x0101u, 0x1001u, 0x1101u,
    0x0010u, 0x0110u, 0x1010u, 0x1110u, 0x0011u, 0x0111u, 0x1011u, 0x1111u,
};

static void invalidate_text_cache(void) {
  for (uint32_t i = 0u; (i < 2000u); (i++)) {
    g_last_tcell_cp[i] = 0xFFFFFFFFu;
    g_last_tcell_attr[i] = 0xFFFFFFFFu;
  }
  g_status_drawn = false;
}

static uint32_t append_utf8(char *dst, uint32_t pos, uint32_t cp) {
  if ((cp < 0x80u)) {
    dst[pos] = (char)cp;
    return ((pos + 1u));
  }
  if ((cp < 0x800u)) {
    dst[pos] = (char)(0xC0u | (cp >> 6));
    dst[(pos + 1u)] = (char)(0x80u | (cp & 0x3Fu));
    return ((pos + 2u));
  }
  dst[pos] = (char)(0xE0u | (cp >> 12));
  dst[(pos + 1u)] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
  dst[(pos + 2u)] = (char)(0x80u | (cp & 0x3Fu));
  return ((pos + 3u));
}

static inline uint32_t pack_clut4_word(const uint16_t *lut, uint8_t p0,
                                       uint8_t p1, uint8_t p2, uint8_t p3) {
  uint32_t lo =
      (uint32_t)(((lut[(p0 >> 4)] | (lut[(p1 >> 4)] << 1)) |
                  (lut[(p2 >> 4)] << 2)) |
                 (lut[(p3 >> 4)] << 3));
  uint32_t hi =
      (uint32_t)(((lut[(p0 & 15u)] | (lut[(p1 & 15u)] << 1)) |
                  (lut[(p2 & 15u)] << 2)) |
                 (lut[(p3 & 15u)] << 3));
  return ((lo | (hi << 16)));
}

static void render_pc98(pc98_machine_t *pc) {
  pc98_video_t *v = (&pc->vid);
  const bool want_256 = ((v->pegc_256 || v->native_256));
  // 遠隔コマンド（STAT/LIST など）が FB を隠したまま戻らないことがある。
  // 毎フレーム、ゲストの表示状態に合わせて FB の表示を戻す（2026-12-10）。
  {
    const bool fb_show =
        (((v->gfx_on || want_256) && (!v->display_off)));
    sgx->set_fb_visible(fb_show);
  }
  // 0x68 の 0x0E/0x0F（DISP ENABLE）。パレットを黒にして画面を消す。
  // VRAM は触らないので、表示を戻したときにゲストの描いた内容がそのまま出る。
  if (v->display_off) {
    if ((!g_display_blanked)) {
      g_display_blanked = true;
      sgx->set_text_visible(false);
      for (int i = 0; (i < 256); (i++)) {
        sgx->fb_palette(i, 0u);
      }
      g_last_text_on = (!v->text_on);
      g_last_disp_bank = 0xFFu;
      g_force_gfx_redraw[0] = true;
      g_force_gfx_redraw[1] = true;
      invalidate_text_cache();
      v->tvram_dirty_rows = 0x01FFFFFFu;
      v->text_dirty = true;
      v->gfx_dirty = true;
    }
    return;
  }
  if (g_display_blanked) {
    g_display_blanked = false;
    sgx->set_text_visible(v->text_on);
    v->pegc_pal_dirty = true;
    g_last_text_on = (!v->text_on);
    g_last_disp_bank = 0xFFu;
    g_force_gfx_redraw[0] = true;
    g_force_gfx_redraw[1] = true;
    invalidate_text_cache();
    v->tvram_dirty_rows = 0x01FFFFFFu;
    v->text_dirty = true;
    v->gfx_dirty = true;
  }
  if (((v->gfx_on != g_gfx_mode_on) && (!want_256))) {
    if (v->gfx_on) {
      // モード 4: 640x480 CLUT4 (16色) + テキスト面（2 ページ）
      {
        const char *merr =
            sgx->set_mode(((4u | SGX_MODE_NO_LR) | SGX_MODE_CLOSE_PLANES));
        if (merr) {
          merr = sgx->set_mode(4u);
          if (merr) {
            printf("pc98emu: set_mode(4) = %s\n", merr);
          }
        }
      }
      sgx->set_fb_visible(true);
      sgx->set_write_page(0);
      sgx->fb_clear(0u);
      if ((sgx->fb_pages() >= 2)) {
        sgx->set_write_page(1);
        sgx->fb_clear(0u);
        sgx->set_write_page(0);
      }
      sgx->set_disp_page(0);
      sgx->text_clear((0x07u | 0x0400u));
      g_force_gfx_redraw[0] = true;
      g_force_gfx_redraw[1] = true;
      g_last_disp_bank = 0xFFu;
    } else {
      (void)sgx->set_mode((1u | SGX_MODE_CLOSE_PLANES));
      sgx->text_clear(0x07u);
    }
    g_gfx_mode_on = v->gfx_on;
    g_last_text_on = (!v->text_on); // 必ず text_visible を再同期
    invalidate_text_cache();
    v->tvram_dirty_rows = 0x01FFFFFFu;
    v->text_dirty = true;
    v->gfx_dirty = true;
  }

  // PEGC 256色（モード 3、CLUT8）の切替（2026-12-08）。表示はゲストが
  // リニア FB（0xF00000）へ直接描くので、GVRAM の変換は行わない。
  if ((want_256 != g_pegc_on)) {
    if (want_256) {
      (void)sgx->set_mode(((3u | SGX_MODE_NO_LR) | SGX_MODE_CLOSE_PLANES));
      sgx->set_fb_visible(true);
      pc->pegc_fb[0] = (uint8_t *)sgx->fb_page(0);
      pc->pegc_fb[1] =
          (((sgx->fb_pages() >= 2) ? (uint8_t *)sgx->fb_page(1)
                                   : pc->pegc_fb[0]));
      sgx->set_write_page(0);
      sgx->fb_clear(0u);
      if ((sgx->fb_pages() >= 2)) {
        sgx->set_write_page(1);
        sgx->fb_clear(0u);
        sgx->set_write_page(0);
      }
      sgx->set_disp_page(0);
      v->pegc_pal_dirty = true;
      g_last_disp_bank = 0xFFu;
      g_pegc_on = true;
      g_gfx_mode_on = v->gfx_on;
    } else {
      pc->pegc_fb[0] = NULL;
      pc->pegc_fb[1] = NULL;
      g_pegc_on = false;
      if (v->gfx_on) {
        {
          const char *merr =
              sgx->set_mode(((4u | SGX_MODE_NO_LR) | SGX_MODE_CLOSE_PLANES));
          if (merr) {
            merr = sgx->set_mode(4u);
            if (merr) {
              printf("pc98emu: set_mode(4b) = %s\n", merr);
            }
          }
        }
        sgx->set_fb_visible(true);
        sgx->set_write_page(0);
        sgx->fb_clear(0u);
        if ((sgx->fb_pages() >= 2)) {
          sgx->set_write_page(1);
          sgx->fb_clear(0u);
          sgx->set_write_page(0);
        }
        sgx->set_disp_page(0);
        g_force_gfx_redraw[0] = true;
        g_force_gfx_redraw[1] = true;
        g_last_disp_bank = 0xFFu;
      } else {
        (void)sgx->set_mode((1u | SGX_MODE_CLOSE_PLANES));
        sgx->text_clear(0x07u);
      }
      g_gfx_mode_on = v->gfx_on;
      g_last_text_on = (!v->text_on);
      invalidate_text_cache();
      v->tvram_dirty_rows = 0x01FFFFFFu;
      v->text_dirty = true;
      v->gfx_dirty = true;
    }
  }
  // PEGC のパレット（0xA8/0xAA/0xAC/0xAE で変わったら sgnano へ反映）
  if ((want_256 && v->pegc_pal_dirty)) {
    for (int i = 0; (i < 256); (i++)) {
      const uint16_t c = sgx->rgb((unsigned)v->pegc_pal[i][0],
                                  (unsigned)v->pegc_pal[i][1],
                                  (unsigned)v->pegc_pal[i][2]);
      sgx->fb_palette(i, c);
    }
    v->pegc_pal_dirty = false;
  }
  // PEGC の表示ページ（0xA4 の表示バンク = FB ページ）
  if (want_256) {
    int page = (((v->pegc_single) ? 0 : (int)(v->disp_bank & 1u)));
    if ((page >= sgx->fb_pages()))
      page = 0;
    if ((g_last_disp_bank != (uint8_t)page)) {
      g_last_disp_bank = (uint8_t)page;
      sgx->set_disp_page(page);
    }
    // 400 ライン（0x9A8=0）では、モード 3 の下 80 行は表示しない。
    // PEGC のバンク書き込みが 400 行を越えても、画面には出さない。
    if (((v->pegc_line == 0u) && (pc->pegc_fb[page] != NULL))) {
      memset((pc->pegc_fb[page] + (640u * 400u)), 0, (640u * 80u));
    }
  }

  // テキスト面 ON/OFF 切替 (OFF 時は Core 0 のテキスト合成自体を停止)
  if ((v->text_on != g_last_text_on)) {
    g_last_text_on = v->text_on;
    sgx->set_text_visible(v->text_on);
    if (v->text_on) {
      invalidate_text_cache();
      v->tvram_dirty_rows = 0x01FFFFFFu;
      v->text_dirty = true;
    }
  }

  if ((v->text_dirty && v->text_on)) {
    uint32_t bg_flag = ((v->gfx_on ? 0x0400u : 0u));
    uint8_t rows = (((v->lines_mode != 0u) ? 20u : 25u));
    uint32_t dirty_mask = v->tvram_dirty_rows;
    char run_buf[248];

    for (uint8_t r = 0u; (r < rows); (r++)) {
      if ((((dirty_mask >> r) & 1u) == 0u)) {
        continue;
      }
      uint32_t row_base = (((uint32_t)r * 80u));
      uint8_t c = 0u;
      uint32_t run_len = 0u;
      uint8_t run_col = 0u;
      uint32_t run_attr = 0u;

      while ((c < 80u)) {
        uint32_t cell_i = ((row_base + (uint32_t)c));
        uint32_t off = ((cell_i * 2u));
        uint8_t lo = v->tvram[off];
        uint8_t hi = v->tvram[(off + 1u)];
        uint8_t at = v->tvram[(0x2000u + off)];
        uint32_t attr = (((uint32_t)((at >> 5) & 7u) | bg_flag));
        if (((at & 0x04u) != 0u)) {
          attr |= 0x0800u; // TATTR_REVERSE
        }
        if (((at & 0x08u) != 0u)) {
          attr |= 0x2000u; // TATTR_UNDER
        }
        if (((v->cur_visible && (c == v->cur_x)) && (r == v->cur_y))) {
          attr ^= 0x0800u;
        }
        uint32_t cp = 0x20u;
        uint8_t width = 1u;
        if ((hi == 0u)) {
          if (((lo >= 0x20u) && (lo < 0x7Fu))) {
            cp = (uint32_t)lo;
          } else if (((lo >= 0xA1u) && (lo <= 0xDFu))) {
            cp = ((0xFF61u + (uint32_t)(lo - 0xA1u)));
          }
        } else if ((((lo & 0x80u) == 0u) && ((c + 1u) < 80u))) {
          cp = (uint32_t)pc98_jis_to_ucs2(lo, hi);
          width = 2u;
        }

        bool same = (((g_last_tcell_cp[cell_i] == cp) &&
                      (g_last_tcell_attr[cell_i] == attr)));
        if (same) {
          if ((run_len > 0u)) {
            run_buf[run_len] = '\0';
            (void)sgx->text_puts(run_col, r, run_buf, run_attr);
            run_len = 0u;
          }
          c = (uint8_t)(c + width);
          continue;
        }
        if (((run_len > 0u) &&
             ((attr != run_attr) || (run_len >= (sizeof(run_buf) - 4u))))) {
          run_buf[run_len] = '\0';
          (void)sgx->text_puts(run_col, r, run_buf, run_attr);
          run_len = 0u;
        }
        if ((run_len == 0u)) {
          run_col = c;
          run_attr = attr;
        }
        run_len = append_utf8(run_buf, run_len, cp);
        g_last_tcell_cp[cell_i] = cp;
        g_last_tcell_attr[cell_i] = attr;
        if ((width == 2u)) {
          g_last_tcell_cp[(cell_i + 1u)] = 0xFFFFFFFEu;
          g_last_tcell_attr[(cell_i + 1u)] = attr;
        }
        c = (uint8_t)(c + width);
      }
      if ((run_len > 0u)) {
        run_buf[run_len] = '\0';
        (void)sgx->text_puts(run_col, r, run_buf, run_attr);
      }
    }
    if ((!g_status_drawn)) {
      (void)sgx->text_puts(0u, 27u,
                           (pc->opna.is_opna
                                ? "pc98emu (386SX/EGC/GDC/YM2608B)  F12: exit"
                                : "pc98emu (386SX/EGC/GDC/YM2203)  F12: exit"),
                           (0x06u | bg_flag));
      g_status_drawn = true;
    }
    v->tvram_dirty_rows = 0u;
    v->text_dirty = false;
  }

  if ((v->gfx_on && (!want_256))) {
    uint8_t bank = ((v->disp_bank & 1u));
    int fb_idx = (((sgx->fb_pages() >= 2) ? (int)bank : 0));
    bool force_pal = ((g_force_gfx_redraw[0] && g_force_gfx_redraw[1]));
    for (int i = 0; (i < 16); (i++)) {
      uint16_t c = pal4_to_rgb555(v, (uint8_t)i);
      if ((force_pal || (c != g_last_pal[i]))) {
        g_last_pal[i] = c;
        sgx->fb_palette(i, c);
      }
    }
    bool force = g_force_gfx_redraw[fb_idx];
    uint32_t any_dirty = 0u;
    uint32_t *dblk = v->dirty_blk[bank];
    for (int wi = 0; (wi < 64); (wi++)) {
      any_dirty |= dblk[wi];
    }
    if ((force || (any_dirty != 0u))) {
      uint8_t *fb = (uint8_t *)sgx->fb_page(fb_idx);
      if (fb) {
        const uint8_t *gv =
            ((v->gvram + ((uint32_t)bank * PC98_GVRAM_BANK_SIZE)));
        const uint8_t *gp0 = gv;
        const uint8_t *gp1 = ((gv + 32768u));
        const uint8_t *gp2 = ((gv + 65536u));
        const uint8_t *gp3 = ((gv + 98304u));
        uint32_t *dst32 = (uint32_t *)((void *)fb);
        uint32_t *sh = g_fb_shadow[fb_idx];
        bool sh_ok = (((sh != NULL) && g_fb_shadow_valid[fb_idx]));
        // 32B の変換 LUT をスタック（キャッシュ常駐）へコピーして参照高速化
        uint16_t p4_lut[16];
        memcpy(p4_lut, g_p4_lut, sizeof(p4_lut));
        uint32_t scroll_b = ((((uint32_t)v->gdc_g.scroll_addr * 2u) & 0x7FFFu));
        if (((!force) && (scroll_b == 0u))) {
          // 16B ブロック差分変換（GVRAM と CLUT4 FB は off=y*80+bx で一致）
          for (uint32_t wi = 0u; (wi < 64u); (wi++)) {
            uint32_t bits = dblk[wi];
            while ((bits != 0u)) {
              uint32_t bi = (uint32_t)__builtin_ctz(bits);
              bits &= ((bits - 1u));
              uint32_t off0 = ((((wi << 5) | bi) << 4));
              if ((off0 >= 32000u)) {
                break;
              }
              uint32_t off1 = ((off0 + 16u));
              if ((off1 > 32000u)) {
                off1 = 32000u;
              }
              for (uint32_t o = off0; (o < off1); (o++)) {
                uint32_t w = pack_clut4_word(p4_lut, gp0[o], gp1[o], gp2[o],
                                             gp3[o]);
                if (((!sh_ok) || (sh[o] != w))) {
                  dst32[o] = w;
                  if (sh) {
                    sh[o] = w;
                  }
                }
              }
            }
          }
        } else {
          for (uint32_t y = 0u; (y < 400u); (y++)) {
            uint32_t row_off = ((((y * 80u) + scroll_b) & 0x7FFFu));
            uint32_t fb_row = ((y * 80u));
            for (uint32_t bx = 0u; (bx < 80u); (bx++)) {
              uint32_t so = (((row_off + bx) & 0x7FFFu));
              uint32_t fo = ((fb_row + bx));
              uint32_t w = pack_clut4_word(p4_lut, gp0[so], gp1[so], gp2[so],
                                           gp3[so]);
              if (((!sh_ok) || (sh[fo] != w))) {
                dst32[fo] = w;
                if (sh) {
                  sh[fo] = w;
                }
              }
            }
          }
          if (sh) {
            g_fb_shadow_valid[fb_idx] = true;
          }
        }
        g_force_gfx_redraw[fb_idx] = false;
        memset(dblk, 0, sizeof(v->dirty_blk[0]));
      }
    }
    if ((g_last_disp_bank != (uint8_t)fb_idx)) {
      g_last_disp_bank = (uint8_t)fb_idx;
      sgx->set_disp_page(fb_idx);
    }
    v->gfx_dirty = false;
  }
}

static void post_feed_pipo(uint32_t *pos, uint32_t *phase) {
  // PC-9801 起動音「ピポッ」: 2000Hz (100ms) -> 1000Hz (100ms) + 無音 113ms
  static const uint32_t k_pi_end = 2205u;
  static const uint32_t k_po_end = 4410u;
  static const uint32_t k_tot_samp = 6912u;
  while (((*pos) < k_tot_samp)) {
    uint32_t sp = sgx->stream_space(0u);
    if ((sp < 64u)) {
      break;
    }
    uint32_t rem = ((k_tot_samp - (*pos)));
    uint32_t n = (((sp < rem) ? sp : rem));
    if ((n > PC98_AUDIO_CHUNK)) {
      n = PC98_AUDIO_CHUNK;
    }
    for (uint32_t i = 0u; (i < n); (i++)) {
      uint32_t s = (((*pos) + i));
      int16_t v = 0;
      if ((s < k_po_end)) {
        uint32_t freq = (((s < k_pi_end) ? 2000u : 1000u));
        (*phase) += freq;
        if (((*phase) >= PC98_AUDIO_RATE)) {
          (*phase) -= PC98_AUDIO_RATE;
        }
        int32_t amp = 4600;
        if ((s < 32u)) {
          amp = (((amp * (int32_t)(s + 1u)) / 32));
        } else if ((s >= (k_po_end - 32u))) {
          amp = (((amp * (int32_t)(k_po_end - s)) / 32));
        }
        v = (int16_t)((((*phase) < (PC98_AUDIO_RATE / 2u)) ? amp : (-amp)));
      }
      g_pcm_buf[(i * 2u)] = v;
      g_pcm_buf[((i * 2u) + 1u)] = v;
    }
    (void)sgx->stream_write(0u, g_pcm_buf, n);
    (*pos) += n;
  }
}

static bool run_pc98_post(pc98_machine_t *pc) {
  // PC-9801 電源投入演出: 「ピポッ」起動音 + MEMORY 640KB + 拡張メモリカウント
  uint32_t ext_kb =
      (((pc->ram_size > 0x100000u)
            ? (((pc->ram_size - 0x100000u) / 0x20000u) * 128u)
            : 0u));
  if ((ext_kb > (120u * 128u))) {
    ext_kb = ((120u * 128u));
  }
  sgx->text_clear(0x07u);
  bool beep_ok = ((sgx->stream_open(0u, PC98_AUDIO_RATE) == 0));
  uint32_t pos = 0u;
  uint32_t phase = 0u;
  if (beep_ok) {
    post_feed_pipo((&pos), (&phase));
  }

  uint32_t conv_frames = 20u;
  uint32_t ext_frames = (((ext_kb > 0u) ? 16u : 0u));
  uint32_t hold_frames = 15u;
  uint32_t total_frames = (((conv_frames + ext_frames) + hold_frames));
  char line[48];
  line[0] = '\0';

  for (uint32_t f = 0u; (f < total_frames); (f++)) {
    if (sgx->stop_requested()) {
      if (beep_ok) {
        sgx->stream_close(0u);
      }
      return false;
    }
    int k;
    while (((k = sgx->key(false)) >= 0)) {
      if (((k & 0xFFFF) == SGX_KEY_F(12))) {
        if (beep_ok) {
          sgx->stream_close(0u);
        }
        return false;
      }
    }
    if ((f < conv_frames)) {
      uint32_t kb = ((((f + 1u) * 640u) / conv_frames));
      (void)snprintf(line, sizeof(line), "MEMORY %3luKB", (unsigned long)kb);
      (void)sgx->text_puts(0u, 0u, line, 0x07u);
    } else if ((f < (conv_frames + ext_frames))) {
      uint32_t step = (((f - conv_frames) + 1u));
      uint32_t ekb = (((step * ext_kb) / ext_frames));
      (void)snprintf(line, sizeof(line), "MEMORY 640KB + %luKB",
                     (unsigned long)ekb);
      (void)sgx->text_puts(0u, 0u, line, 0x07u);
    } else if ((f == (conv_frames + ext_frames))) {
      if ((ext_kb > 0u)) {
        (void)snprintf(line, sizeof(line), "MEMORY 640KB + %luKB OK",
                       (unsigned long)ext_kb);
      } else {
        (void)snprintf(line, sizeof(line), "MEMORY 640KB OK");
      }
      (void)sgx->text_puts(0u, 0u, line, 0x07u);
    }
    if (beep_ok) {
      post_feed_pipo((&pos), (&phase));
      if ((pos >= 6912u)) {
        sgx->stream_close(0u);
        beep_ok = false;
      }
    }
    sgx->wait_frames(1u);
  }
  if (beep_ok) {
    sgx->stream_close(0u);
  }

  // 最終の MEMORY ... OK 行を TVRAM 0 行目へ残し、IPL 出力を 1 行目から開始
  for (const char *p = line; ((*p) != '\0'); (p++)) {
    pc98_tvram_putc((&pc->vid), (uint16_t)(uint8_t)(*p), 0xE1u);
  }
  pc98_tvram_putc((&pc->vid), '\r', 0xE1u);
  pc98_tvram_putc((&pc->vid), '\n', 0xE1u);
  invalidate_text_cache();
  return true;
}

static uint8_t ascii_to_pc98_scan(int k) {
  if (((k == 0x0D) || (k == 0x0A))) {
    return 0x1Cu;
  }
  if ((k == 0x1B)) {
    return 0x00u;
  }
  if ((k == 0x08)) {
    return 0x0Eu;
  }
  if ((k == 0x09)) {
    return 0x0Fu;
  }
  if ((k == 0x20)) {
    return 0x34u;
  }
  return 0x1Du;
}

static bool is_hdd_ext(const char *path) {
  if ((!path)) {
    return false;
  }
  static const char *const k_exts[] = {".hdi", ".nhd", ".thd",
                                       ".slh", ".vhd", ".hdd"};
  size_t plen = strlen(path);
  for (unsigned i = 0u; (i < 6u); (i++)) {
    size_t elen = strlen(k_exts[i]);
    if ((plen >= elen)) {
      const char *p = (((path + plen) - elen));
      bool eq = true;
      for (size_t j = 0u; (j < elen); (j++)) {
        char a = p[j];
        if (((a >= 'A') && (a <= 'Z'))) {
          a = (char)(a + ('a' - 'A'));
        }
        if ((a != k_exts[i][j])) {
          eq = false;
          break;
        }
      }
      if (eq) {
        return true;
      }
    }
  }
  return false;
}

static bool load_fdd_slot(int slot, const char *path) {
  sgx98_fd_t *d = (&g_fd[slot]);
  memset(d, 0, sizeof(*d));
  int err = 0;
  sgx_file_t *fp = sgx->ra_open(path, (&err));
  if ((!fp)) {
    printf("pc98emu: cannot open FD%d %s (%d)\n", slot, path, err);
    return false;
  }
  uint32_t sz = sgx->ra_size(fp);
  if (((sz < 512u) || (sz > ((3u * 1024u) * 1024u)))) {
    sgx->ra_close(fp);
    printf("pc98emu: invalid FDD image size (%lu)\n", (unsigned long)sz);
    return false;
  }
  // PSRAM 直接確保（C ヒープ断片化を回避、FDI はインプレース詰めで二重確保 0）
  uint8_t *raw = (uint8_t *)sgx->psram_alloc(sz, 64u);
  if ((!raw)) {
    sgx->ra_close(fp);
    printf("pc98emu: out of memory for FD%d\n", slot);
    return false;
  }
  if ((sgx->ra_read(fp, 0u, raw, sz) != 0)) {
    sgx->psram_free(raw);
    sgx->ra_close(fp);
    printf("pc98emu: read failed for FD%d\n", slot);
    return false;
  }
  vimg_info_t info;
  char perr[64];
  if ((!vimg_fdd_probe(raw, sz, path, 0u, (&info), perr, sizeof(perr)))) {
    sgx->psram_free(raw);
    sgx->ra_close(fp);
    printf("pc98emu: %s\n", perr);
    return false;
  }
  if ((((info.fmt == VIMG_FMT_RAW_FDD) && (info.data_off == 0u)) &&
       (info.data_size <= sz))) {
    d->mem = raw;
    d->data_off = 0u;
    d->can_writeback = true;
  } else if (((info.fmt == VIMG_FMT_FDI) &&
              ((info.data_off + info.data_size) <= sz))) {
    // ヘッダ分を前方へ詰めて単一バッファのまま再利用（PSRAM 穴を作らない）
    if ((info.data_off > 0u)) {
      memmove(raw, (raw + info.data_off), info.data_size);
    }
    d->mem = raw;
    d->data_off = info.data_off;
    d->can_writeback = true;
  } else {
    uint8_t *mem = (uint8_t *)sgx->psram_alloc(info.data_size, 64u);
    if ((!mem)) {
      sgx->psram_free(raw);
      sgx->ra_close(fp);
      return false;
    }
    if ((!vimg_fdd_unpack(raw, sz, (&info), 0u, mem, info.data_size, perr,
                          sizeof(perr)))) {
      sgx->psram_free(mem);
      sgx->psram_free(raw);
      sgx->ra_close(fp);
      printf("pc98emu: unpack failed: %s\n", perr);
      return false;
    }
    sgx->psram_free(raw);
    d->mem = mem;
    d->data_off = 0u;
    d->can_writeback = false;
  }
  d->fp = ((d->can_writeback ? fp : NULL));
  if ((!d->can_writeback)) {
    sgx->ra_close(fp);
  }
  d->sec_size = (((info.sec_size == 1024u) ? 1024u : 512u));
  d->sectors = ((info.data_size / (uint32_t)d->sec_size));
  d->read_only = ((info.read_only || (!sgx->writable(path))));
  d->present = true;
  return true;
}

static bool load_hdd_slot(int slot, const char *path) {
  sgx98_hd_t *d = (&g_hd[slot]);
  memset(d, 0, sizeof(*d));
  int err = 0;
  sgx_file_t *fp = sgx->ra_open(path, (&err));
  if ((!fp)) {
    printf("pc98emu: cannot open HD%d %s (%d)\n", slot, path, err);
    return false;
  }
  uint32_t fsz = sgx->ra_size(fp);
  uint32_t hlen = (((fsz < 4096u) ? fsz : 4096u));
  uint8_t *head = g_io_scratch;
  if (((hlen < 512u) || (sgx->ra_read(fp, 0u, head, hlen) != 0))) {
    sgx->ra_close(fp);
    return false;
  }
  uint8_t tail[512];
  bool has_tail = false;
  if ((fsz >= 512u)) {
    if ((sgx->ra_read(fp, (fsz - 512u), tail, 512u) == 0)) {
      has_tail = true;
    }
  }
  char perr[64];
  bool ok = disk98_hdd_probe(head, hlen, (has_tail ? tail : NULL), fsz, path,
                             (&d->info), perr, sizeof(perr));
  if ((!ok)) {
    sgx->ra_close(fp);
    printf("pc98emu: HD%d probe failed: %s\n", slot, perr);
    return false;
  }
  d->fp = fp;
  d->read_only = ((d->info.read_only || (!sgx->writable(path))));
  d->present = true;
  printf("pc98emu: HD%d %s (%ux%ux%u, %uB/sec)\n", slot,
         disk98_hdd_fmt_name(d->info.fmt), (unsigned)d->info.cylinders,
         (unsigned)d->info.heads, (unsigned)d->info.sectors_per_track,
         (unsigned)d->info.sec_size);
  return true;
}

static void close_all_disks(void) {
  for (int i = 0; (i < 2); (i++)) {
    if (g_fd[i].fp) {
      sgx->ra_close(g_fd[i].fp);
      g_fd[i].fp = NULL;
    }
    if (g_fd[i].mem) {
      sgx->psram_free(g_fd[i].mem);
      g_fd[i].mem = NULL;
    }
    g_fd[i].present = false;
    if (g_hd[i].fp) {
      sgx->ra_close(g_hd[i].fp);
      g_hd[i].fp = NULL;
    }
    g_hd[i].present = false;
  }
}

static void parent_dir_of(const char *path, char *out, size_t out_sz) {
  const char *sl = strrchr(path, '/');
  if ((!sl)) {
    out[0] = '\0';
    return;
  }
  size_t n = (size_t)(sl - path);
  if ((n == 2u)) {
    n = 3u; // "A:/"
  }
  if ((n >= out_sz)) {
    n = ((out_sz - 1u));
  }
  memcpy(out, path, n);
  out[n] = '\0';
}

static bool load_e98_file(const char *path, cfg98_t *cfg) {
  char *buf = (char *)g_io_scratch;
  uint32_t got = 0u;
  if ((sgx->read_file(path, buf, (sizeof(g_io_scratch) - 1u), (&got)) != 0)) {
    printf("pc98emu: cannot read %s\n", path);
    return false;
  }
  buf[got] = '\0';
  char bdir[CFG98_PATH_MAX];
  parent_dir_of(path, bdir, sizeof(bdir));
  return cfg98_parse(cfg, buf, bdir);
}

int sgx_main(const sgx_api_t *api, int argc, char **argv);

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
  (void)api;
  cfg98_t cfg;
  cfg98_init_default((&cfg));
  const char *main_arg = NULL;

  for (int i = 1; (i < argc); (i++)) {
    if ((strcmp(argv[i], "-26k") == 0)) {
      cfg.is_opna = false;
    } else if ((strcmp(argv[i], "-86") == 0)) {
      cfg.is_opna = true;
    } else if (((strcmp(argv[i], "-fd1") == 0) && ((i + 1) < argc))) {
      (void)snprintf(cfg.fd[1], sizeof(cfg.fd[1]), "%s", argv[(++i)]);
    } else if (((strcmp(argv[i], "-hd0") == 0) && ((i + 1) < argc))) {
      (void)snprintf(cfg.hd[0], sizeof(cfg.hd[0]), "%s", argv[(++i)]);
    } else if (((strcmp(argv[i], "-hd1") == 0) && ((i + 1) < argc))) {
      (void)snprintf(cfg.hd[1], sizeof(cfg.hd[1]), "%s", argv[(++i)]);
    } else if (((strcmp(argv[i], "-net") == 0) && ((i + 1) < argc))) {
      const char *spec = argv[(++i)];
      if (((spec[0] != '\0') && (spec[1] == '='))) {
        cfg.net_drive = spec[0];
        (void)snprintf(cfg.net_root, sizeof(cfg.net_root), "%s", (spec + 2));
      }
    } else if ((!main_arg)) {
      main_arg = argv[i];
    }
  }

  // 引数なし起動: α4 (ABI 5.37+) は共通 file_select、α3 (5.36) は内蔵簡易選択
  char chosen[CFG98_PATH_MAX];
  chosen[0] = '\0';
  if ((((!main_arg) && (cfg.hd[0][0] == '\0')) && (cfg.fd[0][0] == '\0'))) {
    char start_dir[CFG98_PATH_MAX];
    start_dir[0] = '\0';
    if (((argc > 0) && argv[0])) {
      parent_dir_of(argv[0], start_dir, sizeof(start_dir));
    }
    const char *sdir = (((start_dir[0] != '\0') ? start_dir : "A:/pc98emu"));
    int rc = sgx->file_select(
        "PC-9801SX Image / Config (.e98)", sdir,
        ".e98,.img,.fdi,.hdm,.d88,.nfd,.hdi,.nhd,.thd,.slh,.vhd,.hdd", 0u,
        chosen, sizeof(chosen));
    if ((rc <= 0)) {
      return 0;
    }
    main_arg = chosen;
  }

  if (main_arg) {
    if (cfg98_is_e98_path(main_arg)) {
      if ((!load_e98_file(main_arg, (&cfg)))) {
        return 1;
      }
    } else if (is_hdd_ext(main_arg)) {
      (void)snprintf(cfg.hd[0], sizeof(cfg.hd[0]), "%s", main_arg);
    } else {
      (void)snprintf(cfg.fd[0], sizeof(cfg.fd[0]), "%s", main_arg);
    }
  }

  // モード 1 で FB を 2 ページに縮小し PSRAM の空きを増やす
  (void)sgx->set_mode((1u | SGX_MODE_CLOSE_PLANES));
  sgx->set_text_visible(true);
  bool fb_shrunk = false;
  if ((sgx->fb_release() == 0)) {
    // ページの大きさはモード 3（CLUT8、640x480 = 300KB）に合わせる
    // （2026-12-08、ABI 5.39）。16 色のモード 4（CLUT4、150KB）だけなら
    // もっと小さいが、256 色のモード 3 も使えるように 300KB で取る。
    // 2 ページで 600KB。
    int fb_pages = sgx->fb_acquire_ex(2u, (640u * 480u));
    if ((fb_pages <= 0))
      fb_pages = sgx->fb_acquire(2u);
    if ((fb_pages > 0)) {
      fb_shrunk = true;
    } else {
      (void)sgx->fb_acquire(0u);
    }
  }
  sgx->text_clear(0x07u);
  g_gfx_mode_on = false;
  g_last_text_on = true;
  invalidate_text_cache();

  // 1. ゼロウェイト SRAM へ pc98_machine_t 本体（約 4KB）を最優先配置
  int ret_code = 1;
  uint8_t *arena = NULL;
  pc98_machine_t *pc = NULL;
  bool pc_in_sram = false;
  pc98_synth_t *synth = NULL;
  sgx_task_t *aud_task = NULL;
  void *sram_fast = NULL;
  bool audio_ok = false;

#if defined(__arm__)
  if ((sgx->sram_largest() >= (sizeof(pc98_machine_t) + PC98_SRAM_KEEP))) {
    pc = (pc98_machine_t *)sgx->sram_alloc((uint32_t)sizeof(pc98_machine_t),
                                           8u);
    if (pc) {
      pc_in_sram = true;
    }
  }
#endif

  // 2. PSRAM 大容量バッファを単一アリーナ 1 回確保で断片化ゼロにする
  uint32_t ram_sz = ((cfg.ram_kb * 1024u));
  bool want_net = (((cfg.net_drive != '\0') && (cfg.net_root[0] != '\0')));
  uint32_t ent_bytes =
      ((uint32_t)(NETDRV98_MAX_ENTS * sizeof(netdrv98_dirent_t)));
  uint32_t net_ent_one = PC98_ARENA_ALIGN(ent_bytes);
  uint32_t net_pool_sz =
      ((want_net ? (NETDRV98_MAX_SEARCH * net_ent_one) : 0u));
  uint32_t sh_sz = PC98_ARENA_ALIGN((uint32_t)(32000u * sizeof(uint32_t)));
  uint32_t pc_fb_sz =
      ((pc_in_sram ? 0u : PC98_ARENA_ALIGN((uint32_t)sizeof(pc98_machine_t))));
  uint32_t total_psram = (((((((PC98_ARENA_ALIGN(ram_sz) +
                                PC98_ARENA_ALIGN(PC98_TVRAM_SIZE)) +
                               PC98_ARENA_ALIGN(PC98_GVRAM_SIZE)) +
                              PC98_ARENA_ALIGN(PC98_BIOS_ROM_SIZE)) +
                             PC98_ARENA_ALIGN(PC98_PCM86_FIFO_SIZE)) +
                            ((sh_sz * 2u) + net_pool_sz)) +
                           pc_fb_sz));
  const uint32_t aux_sz = ((total_psram - PC98_ARENA_ALIGN(ram_sz)));

  // 実機の PSRAM は断片化していて、4MB の RAM と補助の 1 つ確保が入らない
  // ことがある（2026-12-09）。そのときは RAM を下（2〜3MB）と上に分けて
  // 取る。ゲストから見た番地は 1 つのままで、pc98_mem_rd/wr が切り替える。
  uint8_t *arena2 = NULL;
  uint32_t ram1_sz = (PC98_ARENA_ALIGN(ram_sz));
  arena = (uint8_t *)sgx->psram_alloc(total_psram, 64u);
  if (((!arena) && (ram_sz > ((2u * 1024u) * 1024u)))) {
    static const uint32_t cand[3] = {
        (((3u * 1024u) * 1024u)), ((((5u * 1024u) * 1024u) / 2u)),
        (((2u * 1024u) * 1024u))};
    for (unsigned i = 0u; (i < 3u); (i++)) {
      const uint32_t part1 = cand[i];
      if ((part1 >= ram_sz)) {
        continue;
      }
      uint8_t *a1 =
          (uint8_t *)sgx->psram_alloc((part1 + aux_sz), 64u);
      if ((!a1)) {
        continue;
      }
      uint8_t *a2 = (uint8_t *)sgx->psram_alloc((ram_sz - part1), 64u);
      if ((!a2)) {
        sgx->psram_free(a1);
        continue;
      }
      arena = a1;
      arena2 = a2;
      ram1_sz = part1;
      break;
    }
  }
  if ((!arena)) {
    printf("pc98emu: out of PSRAM (%lu B)\n", (unsigned long)total_psram);
    goto cleanup;
  }
  if (arena2) {
    memset(arena, 0, (ram1_sz + aux_sz));
    memset(arena2, 0, (ram_sz - ram1_sz));
  } else {
    memset(arena, 0, total_psram);
  }

  uint32_t aoff = 0u;
  uint8_t *ram = ((arena + aoff));
  aoff += ram1_sz;
  uint8_t *tvram = ((arena + aoff));
  aoff += PC98_ARENA_ALIGN(PC98_TVRAM_SIZE);
  uint8_t *gvram = ((arena + aoff));
  aoff += PC98_ARENA_ALIGN(PC98_GVRAM_SIZE);
  uint8_t *rom96 = ((arena + aoff));
  aoff += PC98_ARENA_ALIGN(PC98_BIOS_ROM_SIZE);
  uint8_t *pcm86 = ((arena + aoff));
  aoff += PC98_ARENA_ALIGN(PC98_PCM86_FIFO_SIZE);
  g_fb_shadow[0] = (uint32_t *)((void *)(arena + aoff));
  aoff += sh_sz;
  g_fb_shadow[1] = (uint32_t *)((void *)(arena + aoff));
  aoff += sh_sz;
  g_fb_shadow_valid[0] = false;
  g_fb_shadow_valid[1] = false;
  g_net_pool = (((net_pool_sz > 0u) ? (arena + aoff) : NULL));
  g_net_pool_cap = net_pool_sz;
  g_net_pool_pos = 0u;
  aoff += net_pool_sz;
  if ((!pc)) {
    pc = (pc98_machine_t *)((void *)(arena + aoff));
  }

  for (int i = 0; (i < 2); (i++)) {
    if ((cfg.fd[i][0] != '\0')) {
      (void)load_fdd_slot(i, cfg.fd[i]);
    }
    if ((cfg.hd[i][0] != '\0')) {
      (void)load_hdd_slot(i, cfg.hd[i]);
    }
  }
  if ((((!g_fd[0].present) && (!g_fd[1].present)) &&
       ((!g_hd[0].present) && (!g_hd[1].present)))) {
    printf("pc98emu: no disk mounted\n");
    goto cleanup;
  }

  pc98_init(pc, ram, ram_sz, tvram, gvram, rom96, pcm86, cfg.is_opna);
  if (arena2) {
    pc98_set_ram_split(pc, arena2, ram1_sz);
  }
  // PEGC のリニア FB をモード 3 のページ 0/1 に結ぶ。
  // ゲストが 0xF00000 へ書いた時点で表示へ出せるよう、起動時から指しておく。
  pc->pegc_fb[0] = (uint8_t *)sgx->fb_page(0);
  pc->pegc_fb[1] = (((sgx->fb_pages() >= 2) ? (uint8_t *)sgx->fb_page(1)
                                             : pc->pegc_fb[0]));
  pc->vsync_external = true;
  pc->pit_external = true;
  pc->opna_external = true;
  pc->mouse_enabled = cfg.mouse_enabled;

  // 3. 高速リーフ実行エンジン pc98_run_fast を実サイズでゼロウェイト SRAM 配置
#if defined(__arm__)
  {
    uint32_t fsz = pc98_run_fast_size();
    uint32_t f_alloc = PC98_ARENA_ALIGN(((fsz > 0u) ? fsz : 6144u));
    if ((sgx->sram_largest() >= (f_alloc + PC98_SRAM_KEEP))) {
      sram_fast = sgx->sram_alloc(f_alloc, 8u);
      if (sram_fast) {
        uintptr_t src = (((uintptr_t)pc98_run_fast & (~(uintptr_t)1u)));
        memcpy(sram_fast, (const void *)src, f_alloc);
        __asm__ volatile("dsb\n\tisb" ::: "memory");
        uintptr_t fn_addr = (((uintptr_t)sram_fast | (uintptr_t)1u));
        pc98_set_fast_runner(
            (uint32_t (*)(pc98_machine_t *, uint32_t))fn_addr);
      }
    }
  }
#endif

  // 4. 超軽量 22.05kHz OPNA 音源（表内蔵）をゼロウェイト SRAM + Core 0 へ配置
  synth = pc98_synth_create(cfg.is_opna, PC98_AUDIO_RATE, synth_alloc_cb,
                            synth_free_cb);
  g_audio_stop = false;
  if (synth) {
    pc98_synth_attach(synth, (&pc->opna));
    pc98_synth_set_async(synth, true);
    aud_task = sgx->task_create_core0(pc98_audio_worker, synth, 3072u, false,
                                      "pc98aud");
    if ((!aud_task)) {
      pc98_synth_set_async(synth, false);
    }
  }

  printf("pc98emu: sram(pc=%d fast=%d synth=%d) arena=%luKB%s\n",
         (pc_in_sram ? 1 : 0), (sram_fast ? 1 : 0), (g_synth_in_sram ? 1 : 0),
         (unsigned long)((arena2 ? ((ram1_sz + aux_sz) +
                                    (ram_sz - ram1_sz))
                                 : total_psram) /
                         1024u),
         (arena2 ? " split" : ""));

  // FDD / HDD ドライブ接続
  for (int i = 0; (i < 2); (i++)) {
    if (g_fd[i].present) {
      uint8_t daua =
          (uint8_t)(((g_fd[i].sec_size == 1024u) ? 0x90u : 0x30u) + (uint8_t)i);
      pc98_attach_drive(pc, daua, g_fd[i].sec_size, g_fd[i].sectors,
                        g_fd[i].read_only, sgx98_fd_rd, sgx98_fd_wr,
                        (&g_fd[i]));
    }
    if (g_hd[i].present) {
      uint8_t daua = (uint8_t)(0x80u + (uint8_t)i);
      pc98_attach_hdd(pc, daua, g_hd[i].info.sec_size, g_hd[i].info.cylinders,
                      g_hd[i].info.heads, g_hd[i].info.sectors_per_track,
                      g_hd[i].info.total_sectors, g_hd[i].read_only,
                      sgx98_hd_rd, sgx98_hd_wr, (&g_hd[i]));
    }
  }

  // sgnano ネイティブドライブを DOS ネットワークドライブとしてマウント
  g_net_active = false;
  if (want_net) {
    netdrv98_vfs_t vfs;
    memset((&vfs), 0, sizeof(vfs));
    vfs.stat_fn = sgx_net_stat;
    vfs.list_fn = sgx_net_list;
    vfs.open_fn = sgx_net_open;
    vfs.close_fn = sgx_net_close;
    vfs.read_fn = sgx_net_read;
    vfs.write_fn = sgx_net_write;
    vfs.trunc_fn = sgx_net_trunc;
    vfs.remove_fn = sgx_net_remove;
    vfs.mkdir_fn = sgx_net_mkdir;
    vfs.rename_fn = sgx_net_rename;
    netdrv98_init((&g_net), cfg.net_drive, cfg.net_root, (&vfs), net_alloc_cb,
                  net_free_cb);
    netdrv98_attach((&g_net), pc);
    g_net_active = true;
  }

  // 起動デバイス決定 (auto: FD0 優先、無ければ HD0)
  uint8_t boot_daua = 0x90u;
  if (((cfg.boot == CFG98_BOOT_HD0) && g_hd[0].present)) {
    boot_daua = 0x80u;
  } else if (g_fd[0].present) {
    boot_daua = (((g_fd[0].sec_size == 1024u) ? 0x90u : 0x30u));
  } else if (g_hd[0].present) {
    boot_daua = 0x80u;
  }
  pc98_reset(pc, boot_daua);
  if ((!run_pc98_post(pc))) {
    ret_code = 0;
    goto cleanup;
  }

  g_mouse_inited = false;
  uint32_t audio_idle = 0u;
  uint32_t last_fc = sgx->frame_count();
  uint32_t last_us = sgx->us();
  uint64_t pit_clk_acc = 0u;
  uint32_t mouse_us_acc = 0u;
  uint64_t opna_us_rem = 0u;
  bool running = true;
  while (running) {
    // 細粒度スライス（4000 サイクル ≒ 1〜2ms）で VSYNC 遅延・フレーム落ちを防ぐ
    (void)pc98_run(pc, 4000u);
    if (((audio_ok && pc98_opna_audio_active((&pc->opna))) &&
         (synth && pc98_synth_is_async(synth)))) {
      // ハードウェア DAC (22050Hz) 消費量に厳密ロックして OPNA タイマーを進行
      uint32_t sp = sgx->stream_space(0u);
      uint32_t hw_buf =
          (((PC98_AUDIO_HW_CAP > sp) ? (PC98_AUDIO_HW_CAP - sp) : 0u));
      uint32_t pipe_buf = pc98_synth_pipe_depth(synth);
      uint32_t ahead = ((hw_buf + pipe_buf));
      if (((ahead < PC98_AUDIO_TARGET_BUF) && (pipe_buf < 768u))) {
        uint32_t need = ((PC98_AUDIO_TARGET_BUF - ahead));
        if ((need > 256u)) {
          need = 256u;
        }
        advance_audio_samples(pc, synth, need);
      }
      pump_audio(pc, synth, (&audio_ok), (&audio_idle));
    }
    uint32_t now_us = sgx->us();
    uint32_t dt_us = ((now_us - last_us));
    if ((dt_us >= 1000u)) {
      last_us = now_us;
      if ((dt_us > 50000u)) {
        dt_us = 50000u;
      }
      if (((!audio_ok) || (!(synth && pc98_synth_is_async(synth))))) {
        if (((pc->opna.timer_ctrl & 3u) != 0u)) {
          opna_us_rem += (((uint64_t)dt_us * (uint64_t)PC98_AUDIO_RATE));
          uint32_t ds = (uint32_t)(opna_us_rem / 1000000u);
          opna_us_rem %= 1000000u;
          if ((ds > 0u)) {
            advance_audio_samples(pc, NULL, ds);
          }
        } else {
          opna_us_rem = 0u;
        }
      }
      // 8253 PIT ch0 (2.4576MHz / pit_reload[0]) を実時間で均等分散発報
      // (VSYNC 60Hz まとめ発報では 100Hz/400Hz タイマーの IRQ 0 が潰れる)
      uint32_t pit_rel = (((pc->pit_reload[0] != 0u)
                               ? (uint32_t)pc->pit_reload[0]
                               : 65536u));
      if ((pit_rel < 2458u)) {
        pit_rel = 2458u; // 上限 1000Hz
      }
      uint64_t pit_thresh = (((uint64_t)pit_rel * 1000000ull));
      pit_clk_acc += (((uint64_t)dt_us * 2457600ull));
      uint32_t pit_cnt = 0u;
      while (((pit_clk_acc >= pit_thresh) && (pit_cnt < 4u))) {
        pit_clk_acc -= pit_thresh;
        pc98_raise_irq(pc, 0u);
        pit_cnt++;
        if ((pit_clk_acc >= pit_thresh)) {
          (void)pc98_run(pc, 2000u);
        }
      }
      if ((pit_clk_acc > (pit_thresh * 4ull))) {
        pit_clk_acc = 0ull;
      }
      // マウスタイマー（120/60/30/15Hz）を実時間で均等分散発報（スパイク回避）
      uint32_t m_hz = pc98_mouse_hz(pc);
      uint32_t m_period = ((1000000u / m_hz));
      mouse_us_acc += dt_us;
      uint32_t m_cnt = 0u;
      while (((mouse_us_acc >= m_period) && (m_cnt < 2u))) {
        mouse_us_acc -= m_period;
        pc98_mouse_irq(pc);
        m_cnt++;
      }
      if ((mouse_us_acc > (m_period * 2u))) {
        mouse_us_acc = 0u;
      }
      pump_audio(pc, synth, (&audio_ok), (&audio_idle));
    }
    uint32_t fc = sgx->frame_count();
    uint32_t df = ((fc - last_fc));
    if ((df > 0u)) {
      last_fc = fc;
      if (sgx->stop_requested()) {
        break;
      }
      // VSYNC 直後に差分描画を最優先で完了させ次フレームへ確実に間に合わせる
      render_pc98(pc);
      pump_audio(pc, synth, (&audio_ok), (&audio_idle));
      // sgnano ハードウェアマウスカーソルを PC-98 バスマウスへ接続
      if ((pc->mouse_enabled && sgx->mouse)) {
        sgx_mouse_t ms;
        sgx->mouse((&ms));
        if (ms.connected) {
          if ((!g_mouse_inited)) {
            g_mouse_prev_x = ms.x;
            g_mouse_prev_y = ms.y;
            g_mouse_inited = true;
          }
          int32_t dx = ((ms.x - g_mouse_prev_x));
          int32_t dy = ((ms.y - g_mouse_prev_y));
          g_mouse_prev_x = ms.x;
          g_mouse_prev_y = ms.y;
          pc98_mouse_update(pc, dx, dy, ms.buttons);
        }
      }
      int k;
      while (((k = sgx->key(false)) >= 0)) {
        k &= 0xFFFF;
        if ((k == SGX_KEY_F(12))) {
          running = false;
          break;
        }
        if (((k >= 0x01) && (k <= 0x7F))) {
          pc98_push_key(pc, ascii_to_pc98_scan(k), (uint8_t)k);
        } else if ((k == SGX_KEY_UP)) {
          pc98_push_key(pc, 0x3Au, 0u);
        } else if ((k == SGX_KEY_DOWN)) {
          pc98_push_key(pc, 0x3Du, 0u);
        } else if ((k == SGX_KEY_LEFT)) {
          pc98_push_key(pc, 0x3Bu, 0u);
        } else if ((k == SGX_KEY_RIGHT)) {
          pc98_push_key(pc, 0x3Cu, 0u);
        } else if (((k >= SGX_KEY_F(1)) && (k <= SGX_KEY_F(10)))) {
          pc98_push_key(pc, (uint8_t)(0x62u + (k - SGX_KEY_F(1))), 0u);
        }
      }
      if ((!running)) {
        break;
      }
      pc98_vsync_irq(pc);
    } else if (pc->cpu.halted) {
      if (((audio_ok || ((pc->opna.timer_ctrl & 3u) != 0u)) ||
           (pc98_pit0_hz(pc) > 60u))) {
        sgx->sleep_us(500u);
      } else {
        sgx->wait_frames(1u);
      }
    }
  }
  ret_code = 0;

cleanup:
  if (aud_task) {
    g_audio_stop = true;
    pc98_synth_stop_async(synth);
    (void)sgx->task_join(aud_task, 200000u);
  }
  if (pc) {
    pc98_synth_attach(NULL, (&pc->opna));
  }
  pc98_synth_destroy(synth);
  if (audio_ok) {
    sgx->stream_close(0u);
  }
  if (g_net_active) {
    netdrv98_shutdown((&g_net));
    g_net_active = false;
  }
  pc98_set_fast_runner(NULL);
  if (sram_fast) {
    sgx->sram_free(sram_fast);
  }
  sgx->set_text_visible(true);
  (void)sgx->set_mode((1u | SGX_MODE_CLOSE_PLANES));
  close_all_disks();
  g_fb_shadow[0] = NULL;
  g_fb_shadow[1] = NULL;
  g_fb_shadow_valid[0] = false;
  g_fb_shadow_valid[1] = false;
  g_net_pool = NULL;
  g_net_pool_cap = 0u;
  g_net_pool_pos = 0u;
  if (pc_in_sram) {
    sgx->sram_free(pc);
  }
  if (arena2) {
    sgx->psram_free(arena2);
  }
  if (arena) {
    sgx->psram_free(arena);
  }
  if (fb_shrunk) {
    (void)sgx->fb_release();
    (void)sgx->fb_acquire(0u);
  }
  return ret_code;
}
