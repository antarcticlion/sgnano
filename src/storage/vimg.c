// 仮想ドライブ（FDD / CD-ROM イメージのマウント管理、2026-12-06）。
#include "storage/vimg.h"
#include "input/msc512.h"
#include "input/usbfat.h"
#include "input/usbmsc.h"
#include "mem/appmem.h"
#include "pico/stdlib.h"
#include "ruby/rbfs.h"
#include "storage/sysdisk.h"
#include <stdio.h>
#include <string.h>

#define VIMG_CD_TIMEOUT_MS 10000u

typedef struct {
  bool active;
  vimg_info_t info;
  char path[260];
  char backing[260];
  char parent_letter;
  // FDD 用（PSRAM 常駐）
  uint8_t *mem;
  uint8_t *fdi_hdr;
  uint32_t fdi_hdr_sz;
  bool dirty;
  // CD 用（エクステント直読み）
  uint8_t msc;
  bool floppy;
  uint32_t file_size;
  unsigned ext_n;
  usbfat_extent_t *ext; // PSRAM (RBFS_RA_EXTENTS 個)
  uint8_t *raw_buf;     // PSRAM (4096 B: 2352B 変換・端数調整用)
} vimg_slot_t;

static vimg_slot_t g_slots[VIMG_MAX];

// ---- 非同期 I/O 状態（FAT 用と CD 用を分離: VCD→VFD 同時コピーを可能にする）----
enum { VIO_IDLE = 0, VIO_CD_START, VIO_CD_WAIT };

static struct {
  bool active;
  uint8_t slot;
  bool write;
  uint32_t lba;
  uint32_t n;
  uint8_t *buf;
  vimg_done_fn done;
} g_fat_io;

static struct {
  uint8_t state;
  uint8_t slot;
  uint32_t cd_cur_lba;
  uint32_t cd_left;
  uint8_t *cd_dst;
  uint32_t cd_sec_off;    // 2048B 内の進行位置（0..2048）
  uint32_t cd_chunk_in;   // raw_buf 内のコピー開始位置（0..511）
  uint32_t cd_chunk_take; // 今回 raw_buf から取り出すバイト数
  uint32_t issue_ms;
  uint32_t io_gen;
  volatile bool io_done;
  volatile bool io_ok;
  vimg_done_fn done;
} g_io;

static void set_err(char *err, size_t cap, const char *msg) {
  if ((err && (cap > 0u))) {
    snprintf(err, cap, "%s", msg);
  }
}

// USB / sysdisk 完了コールバック（SRAM 常駐: 印を付けるだけ）
static bool
__not_in_flash_func(vimg_usb_cb)(uint8_t daddr,
                                 const tuh_msc_complete_data_t *cb_data) {
  (void)daddr;
  if (((g_io.state != VIO_CD_WAIT) ||
       ((!cb_data) || (cb_data->user_arg != (uintptr_t)g_io.io_gen)))) {
    return true;
  }
  g_io.io_ok = (((cb_data->csw != NULL) && (cb_data->csw->status == 0)));
  g_io.io_done = true;
  return true;
}

static void __not_in_flash_func(vimg_sys_cb)(bool ok) {
  if ((g_io.state != VIO_CD_WAIT)) {
    return;
  }
  g_io.io_ok = ok;
  g_io.io_done = true;
}

static void free_slot(vimg_slot_t *s) {
  if (s->mem) {
    app_free_psram(s->mem);
    s->mem = NULL;
  }
  if (s->fdi_hdr) {
    app_free_psram(s->fdi_hdr);
    s->fdi_hdr = NULL;
  }
  if (s->ext) {
    app_free_psram(s->ext);
    s->ext = NULL;
  }
  if (s->raw_buf) {
    app_free_psram(s->raw_buf);
    s->raw_buf = NULL;
  }
  memset(s, 0, sizeof(*s));
}

static char to_up(char c) {
  if (((c >= 'a') && (c <= 'z'))) {
    return (char)(c - 32);
  }
  return c;
}

static bool has_ext_ci(const char *path, const char *want) {
  const char *dot = strrchr(path, '.');
  if ((!dot)) {
    return false;
  }
  const char *e = ((dot + 1));
  while (((*e) && (*want))) {
    if ((to_up((*e)) != to_up((*want)))) {
      return false;
    }
    e++;
    want++;
  }
  return ((((*e) == 0) && ((*want) == 0)));
}

static void build_sibling_path(const char *cue_path, const char *bin_name,
                               char *out, size_t cap) {
  const char *slash = strrchr(cue_path, '/');
  if ((!slash)) {
    snprintf(out, cap, "%s", bin_name);
    return;
  }
  const size_t dir_len = (size_t)((slash - cue_path) + 1);
  if ((dir_len >= cap)) {
    snprintf(out, cap, "%s", bin_name);
    return;
  }
  memcpy(out, cue_path, dir_len);
  snprintf((out + dir_len), (cap - dir_len), "%s", bin_name);
}

static bool mount_cd(vimg_slot_t *s, const char *abs_path, char *err,
                     size_t err_cap) {
  char target[260];
  snprintf(target, sizeof(target), "%s", abs_path);

  // .cue の場合はテキストを読んで実体ファイルを特定
  bool cue_hint = false;
  uint16_t cue_stride = 2048u;
  uint16_t cue_off = 0u;
  vimg_fmt_t cue_fmt = VIMG_FMT_ISO_2048;

  if (has_ext_ci(abs_path, "CUE")) {
    bool is_dir = false;
    uint32_t csz = 0u;
    if ((((rbfs_stat(abs_path, (&is_dir), (&csz)) != RBFS_OK) || is_dir) ||
         ((csz == 0u) || (csz > 16384u)))) {
      set_err(err, err_cap, "cannot read CUE file");
      return false;
    }
    char *cbuf = (char *)app_alloc_psram((csz + 1u), 4u, "vimg cue");
    if ((!cbuf)) {
      set_err(err, err_cap, "out of PSRAM");
      return false;
    }
    uint32_t got = 0u;
    const rbfs_err_t re = rbfs_read(abs_path, (uint8_t *)cbuf, csz, (&got));
    if ((re != RBFS_OK)) {
      app_free_psram(cbuf);
      set_err(err, err_cap, rbfs_strerror(re));
      return false;
    }
    cbuf[got] = 0;
    char bname[128];
    if ((!vimg_cue_parse(cbuf, got, bname, sizeof(bname), (&cue_stride),
                         (&cue_off), (&cue_fmt)))) {
      app_free_psram(cbuf);
      set_err(err, err_cap, "CUE: FILE/TRACK not found");
      return false;
    }
    app_free_psram(cbuf);
    build_sibling_path(abs_path, bname, target, sizeof(target));
    cue_hint = true;
  }

  rbfs_ra_t *ra =
      (rbfs_ra_t *)app_alloc_psram(sizeof(rbfs_ra_t), 4u, "vimg cd ra");
  if ((!ra)) {
    set_err(err, err_cap, "out of PSRAM");
    return false;
  }
  const rbfs_err_t oe = rbfs_ra_open_psram(target, ra);
  if ((oe != RBFS_OK)) {
    app_free_psram(ra);
    set_err(err, err_cap, rbfs_strerror(oe));
    return false;
  }

  // 先頭 40KB を読んで ISO9660 PVD (LBA 16) を判定
  const uint32_t probe_len = (((ra->size < 40960u) ? ra->size : 40960u));
  uint8_t *pbuf = (uint8_t *)app_alloc_psram(probe_len, 32u, "vimg cd probe");
  if ((!pbuf)) {
    rbfs_ra_close(ra);
    app_free_psram(ra);
    set_err(err, err_cap, "out of PSRAM");
    return false;
  }
  const rbfs_err_t re = rbfs_ra_read(ra, 0u, pbuf, probe_len);
  if ((re != RBFS_OK)) {
    app_free_psram(pbuf);
    rbfs_ra_close(ra);
    app_free_psram(ra);
    set_err(err, err_cap, rbfs_strerror(re));
    return false;
  }

  vimg_info_t info;
  if ((!vimg_cd_probe(pbuf, probe_len, ra->size, (&info), err, err_cap))) {
    app_free_psram(pbuf);
    rbfs_ra_close(ra);
    app_free_psram(ra);
    return false;
  }
  app_free_psram(pbuf);
  if (cue_hint) {
    (void)cue_stride;
    (void)cue_off;
    (void)cue_fmt;
  }

  s->ext = (usbfat_extent_t *)app_alloc_psram(
      (RBFS_RA_EXTENTS * sizeof(usbfat_extent_t)), 4u, "vimg cd ext");
  s->raw_buf = (uint8_t *)app_alloc_psram(4096u, 32u, "vimg cd buf");
  if (((!s->ext) || (!s->raw_buf))) {
    rbfs_ra_close(ra);
    app_free_psram(ra);
    free_slot(s);
    set_err(err, err_cap, "out of PSRAM");
    return false;
  }
  memcpy(s->ext, ra->ext, (ra->n * sizeof(usbfat_extent_t)));
  s->ext_n = ra->n;
  s->msc = ra->msc;
  s->floppy = ra->floppy;
  s->file_size = ra->size;
  rbfs_ra_close(ra);
  app_free_psram(ra);

  s->info = info;
  snprintf(s->path, sizeof(s->path), "%s", abs_path);
  snprintf(s->backing, sizeof(s->backing), "%s", target);
  s->parent_letter = to_up(target[0]);
  s->active = true;
  printf("[vimg] mounted CD (%s, %lu secs): %s\n", vimg_fmt_name(s->info.fmt),
         (unsigned long)s->info.cd_sectors, s->path);
  return true;
}

static bool mount_fdd(vimg_slot_t *s, const char *abs_path, unsigned disk_idx,
                      char *err, size_t err_cap) {
  bool is_dir = false;
  uint32_t sz = 0u;
  const rbfs_err_t se = rbfs_stat(abs_path, (&is_dir), (&sz));
  if ((se != RBFS_OK)) {
    set_err(err, err_cap, rbfs_strerror(se));
    return false;
  }
  if ((is_dir || (sz < 512u))) {
    set_err(err, err_cap, "not a valid FDD image");
    return false;
  }
  if ((sz > VIMG_FDD_MAX_BYTES)) {
    set_err(err, err_cap, "FDD image too large (> 3MB)");
    return false;
  }

  uint8_t *raw = (uint8_t *)app_alloc_psram(sz, 32u, "vimg fdd raw");
  if ((!raw)) {
    set_err(err, err_cap, "out of PSRAM");
    return false;
  }
  uint32_t got = 0u;
  const rbfs_err_t re = rbfs_read(abs_path, raw, sz, (&got));
  if (((re != RBFS_OK) || (got != sz))) {
    app_free_psram(raw);
    set_err(err, err_cap, ((re != RBFS_OK) ? rbfs_strerror(re) : "short read"));
    return false;
  }

  vimg_info_t info;
  if ((!vimg_fdd_probe(raw, sz, abs_path, disk_idx, (&info), err, err_cap))) {
    app_free_psram(raw);
    return false;
  }

  // Raw 形式なら raw バッファをそのまま流用してメモリ節約
  if ((info.fmt == VIMG_FMT_RAW_FDD)) {
    if ((!vimg_fdd_unpack(raw, sz, (&info), disk_idx, raw, sz, err, err_cap))) {
      app_free_psram(raw);
      return false;
    }
    s->mem = raw;
  } else {
    uint8_t *dst =
        (uint8_t *)app_alloc_psram(info.data_size, 32u, "vimg fdd mem");
    if ((!dst)) {
      app_free_psram(raw);
      set_err(err, err_cap, "out of PSRAM");
      return false;
    }
    if ((!vimg_fdd_unpack(raw, sz, (&info), disk_idx, dst, info.data_size, err,
                          err_cap))) {
      app_free_psram(dst);
      app_free_psram(raw);
      return false;
    }
    // FDI は書き戻し用にヘッダを控えておく
    if (((info.fmt == VIMG_FMT_FDI) && (info.data_off <= 8192u))) {
      s->fdi_hdr =
          (uint8_t *)app_alloc_psram(info.data_off, 32u, "vimg fdi hdr");
      if (s->fdi_hdr) {
        memcpy(s->fdi_hdr, raw, info.data_off);
        s->fdi_hdr_sz = info.data_off;
      }
    }
    app_free_psram(raw);
    s->mem = dst;
  }

  // 元ドライブが書き込み不可なら仮想ドライブも RO
  if ((!rbfs_writable(abs_path))) {
    info.read_only = true;
  }
  s->info = info;
  snprintf(s->path, sizeof(s->path), "%s", abs_path);
  snprintf(s->backing, sizeof(s->backing), "%s", abs_path);
  s->parent_letter = to_up(abs_path[0]);
  s->dirty = false;
  s->active = true;
  printf("[vimg] mounted FDD (%s, %lu KB, %s): %s\n",
         vimg_fmt_name(s->info.fmt), (unsigned long)(s->info.data_size / 1024u),
         (s->info.read_only ? "RO" : "RW"), s->path);
  return true;
}

int vimg_mount(const char *abs_path, unsigned disk_idx, char *err,
               size_t err_cap) {
  if (((!abs_path) || (!abs_path[0]))) {
    set_err(err, err_cap, "invalid path");
    return -1;
  }
  // すでに同じファイルがマウント済みならそのスロットを返す
  for (unsigned i = 0u; (i < VIMG_MAX); (i++)) {
    if ((g_slots[i].active && (strcmp(g_slots[i].path, abs_path) == 0))) {
      return (int)i;
    }
  }
  int slot = -1;
  for (unsigned i = 0u; (i < VIMG_MAX); (i++)) {
    if ((!g_slots[i].active)) {
      slot = (int)i;
      break;
    }
  }
  if ((slot < 0)) {
    set_err(err, err_cap, "all 4 virtual drive slots are in use");
    return -1;
  }

  vimg_slot_t *s = (&g_slots[slot]);
  memset(s, 0, sizeof(*s));

  // 拡張子で CD か FDD かを振り分け（.img でも 3MB 超なら CD として試す）
  bool try_cd = vimg_is_cd_ext(abs_path);
  if ((!try_cd)) {
    bool is_dir = false;
    uint32_t sz = 0u;
    if ((((rbfs_stat(abs_path, (&is_dir), (&sz)) == RBFS_OK) && (!is_dir)) &&
         (sz > VIMG_FDD_MAX_BYTES))) {
      try_cd = true;
    }
  }

  const bool ok = ((try_cd ? mount_cd(s, abs_path, err, err_cap)
                           : mount_fdd(s, abs_path, disk_idx, err, err_cap)));
  if ((!ok)) {
    free_slot(s);
    return -1;
  }
  return slot;
}

static bool writeback_fdd(vimg_slot_t *s, char *err, size_t err_cap) {
  if ((((!s->dirty) || s->info.read_only) || (!s->mem))) {
    return true;
  }
  if ((s->info.fmt == VIMG_FMT_RAW_FDD)) {
    const rbfs_err_t e = rbfs_write(s->path, s->mem, s->info.data_size);
    if ((e != RBFS_OK)) {
      set_err(err, err_cap, rbfs_strerror(e));
      return false;
    }
    s->dirty = false;
    return true;
  }
  if (((s->info.fmt == VIMG_FMT_FDI) && (s->fdi_hdr != NULL))) {
    const uint32_t total = ((s->fdi_hdr_sz + s->info.data_size));
    uint8_t *tmp = (uint8_t *)app_alloc_psram(total, 32u, "vimg fdi wb");
    if ((!tmp)) {
      set_err(err, err_cap, "out of PSRAM for writeback");
      return false;
    }
    memcpy(tmp, s->fdi_hdr, s->fdi_hdr_sz);
    memcpy((tmp + s->fdi_hdr_sz), s->mem, s->info.data_size);
    const rbfs_err_t e = rbfs_write(s->path, tmp, total);
    app_free_psram(tmp);
    if ((e != RBFS_OK)) {
      set_err(err, err_cap, rbfs_strerror(e));
      return false;
    }
    s->dirty = false;
    return true;
  }
  return true;
}

bool vimg_umount(unsigned slot, char *err, size_t err_cap) {
  if (((slot >= VIMG_MAX) || (!g_slots[slot].active))) {
    set_err(err, err_cap, "slot not mounted");
    return false;
  }
  if ((((g_io.state != VIO_IDLE) && (g_io.slot == slot)) ||
       (g_fat_io.active && (g_fat_io.slot == slot)))) {
    set_err(err, err_cap, "virtual drive is busy");
    return false;
  }
  vimg_slot_t *s = (&g_slots[slot]);
  bool wb_ok = true;
  if (((!s->info.is_cd) && s->dirty)) {
    wb_ok = writeback_fdd(s, err, err_cap);
    if (((!wb_ok) && (err != NULL))) {
      return false; // 個別 UMOUNT で書き戻し失敗: 変更データを失わないようスロットを保持
    }
  }
  printf("[vimg] unmounted slot %u: %s\n", slot, s->path);
  free_slot(s);
  usbfat_forget_mount();
  return wb_ok;
}

void vimg_umount_all(void) {
  for (unsigned i = 0u; (i < VIMG_MAX); (i++)) {
    if (g_slots[i].active) {
      (void)vimg_umount(i, NULL, 0u);
    }
  }
}

void vimg_on_drive_gone(char parent_letter) {
  const char up = to_up(parent_letter);
  for (unsigned i = 0u; (i < VIMG_MAX); (i++)) {
    if ((g_slots[i].active && (g_slots[i].parent_letter == up))) {
      printf("[vimg] parent %c: gone, detaching slot %u\n", up, i);
      if (((g_io.state != VIO_IDLE) && (g_io.slot == i))) {
        vimg_done_fn cb = g_io.done;
        g_io.state = VIO_IDLE;
        g_io.done = NULL;
        if (cb) {
          cb(false);
        }
      }
      if ((g_fat_io.active && (g_fat_io.slot == i))) {
        vimg_done_fn cb = g_fat_io.done;
        g_fat_io.active = false;
        g_fat_io.done = NULL;
        if (cb) {
          cb(false);
        }
      }
      free_slot((&g_slots[i]));
      usbfat_forget_mount();
    }
  }
}

bool vimg_get(unsigned slot, vimg_status_t *out) {
  if ((((slot >= VIMG_MAX) || (!g_slots[slot].active)) || (!out))) {
    return false;
  }
  const vimg_slot_t *s = (&g_slots[slot]);
  memset(out, 0, sizeof(*out));
  out->active = true;
  out->is_cd = s->info.is_cd;
  out->read_only = s->info.read_only;
  out->dirty = s->dirty;
  out->fmt = s->info.fmt;
  out->blocks = ((s->info.is_cd ? s->info.cd_sectors : s->info.sectors512));
  out->block_size = ((s->info.is_cd ? 2048u : 512u));
  snprintf(out->img_path, sizeof(out->img_path), "%s", s->path);
  snprintf(out->backing, sizeof(out->backing), "%s", s->backing);
  out->parent_letter = s->parent_letter;
  return true;
}

bool vimg_fat_ready(unsigned slot) {
  return ((((slot < VIMG_MAX) && g_slots[slot].active) &&
           (!g_slots[slot].info.is_cd)));
}

bool vimg_cd_ready(unsigned slot) {
  return ((((slot < VIMG_MAX) && g_slots[slot].active) &&
           g_slots[slot].info.is_cd));
}

bool vimg_busy(void) { return ((g_fat_io.active || (g_io.state != VIO_IDLE))); }

bool vimg_fat_io(unsigned slot, bool write, uint32_t lba, uint32_t n,
                 uint8_t *p, vimg_done_fn done) {
  if (((!vimg_fat_ready(slot)) || g_fat_io.active)) {
    return false;
  }
  g_fat_io.active = true;
  g_fat_io.slot = (uint8_t)slot;
  g_fat_io.write = write;
  g_fat_io.lba = lba;
  g_fat_io.n = n;
  g_fat_io.buf = p;
  g_fat_io.done = done;
  return true;
}

bool vimg_cd_io(unsigned slot, uint32_t lba, uint32_t n, uint8_t *dst,
                vimg_done_fn done) {
  if (((!vimg_cd_ready(slot)) || (g_io.state != VIO_IDLE))) {
    return false;
  }
  if ((n == 0u)) {
    if (done) {
      done(true);
    }
    return true;
  }
  g_io.state = VIO_CD_START;
  g_io.slot = (uint8_t)slot;
  g_io.cd_cur_lba = lba;
  g_io.cd_left = n;
  g_io.cd_dst = dst;
  g_io.cd_sec_off = 0u;
  g_io.issue_ms = to_ms_since_boot(get_absolute_time());
  g_io.done = done;
  return true;
}

static void cd_finish(bool ok) {
  vimg_done_fn cb = g_io.done;
  g_io.state = VIO_IDLE;
  g_io.done = NULL;
  if (cb) {
    cb(ok);
  }
}

static void cd_step(void) {
  const vimg_slot_t *s = (&g_slots[g_io.slot]);
  if (((!s->active) || (!s->info.is_cd))) {
    cd_finish(false);
    return;
  }

  if ((g_io.state == VIO_CD_WAIT)) {
    if ((!g_io.io_done)) {
      if (((to_ms_since_boot(get_absolute_time()) - g_io.issue_ms) >
           VIMG_CD_TIMEOUT_MS)) {
        cd_finish(false);
      }
      return;
    }
    if ((!g_io.io_ok)) {
      cd_finish(false);
      return;
    }
    memcpy((g_io.cd_dst + g_io.cd_sec_off), (s->raw_buf + g_io.cd_chunk_in),
           g_io.cd_chunk_take);
    g_io.cd_sec_off += g_io.cd_chunk_take;
    if ((g_io.cd_sec_off >= 2048u)) {
      g_io.cd_cur_lba++;
      g_io.cd_dst += 2048u;
      g_io.cd_left--;
      g_io.cd_sec_off = 0u;
      if ((g_io.cd_left == 0u)) {
        cd_finish(true);
        return;
      }
    }
    g_io.state = VIO_CD_START;
  }

  // VIO_CD_START: 次の 512B 連続チャンクを発行
  const uint64_t byte_off =
      (((((uint64_t)g_io.cd_cur_lba * (uint64_t)s->info.cd_stride) +
         (uint64_t)s->info.cd_off) +
        (uint64_t)g_io.cd_sec_off));
  const uint32_t need = ((2048u - g_io.cd_sec_off));
  if (((byte_off + (uint64_t)need) > (uint64_t)s->file_size)) {
    cd_finish(false);
    return;
  }

  uint32_t file_sec = (uint32_t)(byte_off / 512u);
  const uint32_t in_sec = (uint32_t)(byte_off % 512u);
  unsigned ei = 0u;
  while (((ei < s->ext_n) && (file_sec >= s->ext[ei].secs))) {
    file_sec -= s->ext[ei].secs;
    ei++;
  }
  if ((ei >= s->ext_n)) {
    cd_finish(false);
    return;
  }

  const uint32_t phys_lba = ((s->ext[ei].lba + file_sec));
  uint32_t avail_secs = ((s->ext[ei].secs - file_sec));
  uint32_t want_secs = ((((in_sec + need) + 511u) / 512u));
  if ((want_secs > avail_secs)) {
    want_secs = avail_secs;
  }
  if ((want_secs > 8u)) {
    want_secs = 8u; // raw_buf は 4096B = 8 セクタ
  }
  uint32_t take = (((want_secs * 512u) - in_sec));
  if ((take > need)) {
    take = need;
  }

  g_io.cd_chunk_in = in_sec;
  g_io.cd_chunk_take = take;
  g_io.io_done = false;
  g_io.io_ok = false;

  bool issued = false;
  if ((s->msc == USBFAT_SYS)) {
    issued = sysdisk_io(false, phys_lba, want_secs, s->raw_buf, vimg_sys_cb);
  } else {
    const usbmsc_t *m = usbmsc_get(s->msc);
    if ((!m)) {
      cd_finish(false);
      return;
    }
    g_io.io_gen++;
    issued = msc512_read(m->daddr, m->lun, s->raw_buf, phys_lba,
                         (uint16_t)want_secs, vimg_usb_cb,
                         (uintptr_t)g_io.io_gen);
  }
  if (issued) {
    g_io.state = VIO_CD_WAIT;
    g_io.issue_ms = to_ms_since_boot(get_absolute_time());
  } else if (((to_ms_since_boot(get_absolute_time()) - g_io.issue_ms) >
              VIMG_CD_TIMEOUT_MS)) {
    cd_finish(false);
  }
}

void vimg_app_time(void) {
  if (g_fat_io.active) {
    vimg_slot_t *s = (&g_slots[g_fat_io.slot]);
    vimg_done_fn cb = g_fat_io.done;
    bool ok = false;
    if ((((s->active && (!s->info.is_cd)) && (s->mem != NULL)) &&
         ((!g_fat_io.write) || (!s->info.read_only)))) {
      if (((g_fat_io.lba <= s->info.sectors512) &&
           (g_fat_io.n <= (s->info.sectors512 - g_fat_io.lba)))) {
        uint8_t *ptr = ((s->mem + (g_fat_io.lba * 512u)));
        const uint32_t bytes = ((g_fat_io.n * 512u));
        if (g_fat_io.write) {
          memcpy(ptr, g_fat_io.buf, bytes);
          s->dirty = true;
        } else {
          memcpy(g_fat_io.buf, ptr, bytes);
        }
        ok = true;
      }
    }
    g_fat_io.active = false;
    g_fat_io.done = NULL;
    if (cb) {
      cb(ok);
    }
  }
  if ((g_io.state != VIO_IDLE)) {
    cd_step();
  }
}
