// 仮想ドライブ用の FDD / CD-ROM ディスクイメージ形式パーサ（2026-12-06）。
#include "storage/vimg_fmt.h"
#include <stdio.h>
#include <string.h>

static uint16_t rd16le(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32le(const uint8_t *p) {
  return (((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
           ((uint32_t)p[3] << 24)));
}

static void wr16le(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void set_err(char *err, size_t cap, const char *msg) {
  if ((err && (cap > 0u))) {
    snprintf(err, cap, "%s", msg);
  }
}

static char to_up(char c) {
  if (((c >= 'a') && (c <= 'z'))) {
    return (char)(c - 32);
  }
  return c;
}

static bool ext_eq(const char *ext, const char *want) {
  if ((!ext)) {
    return false;
  }
  while (((*ext) && (*want))) {
    if ((to_up((*ext)) != to_up((*want)))) {
      return false;
    }
    ext++;
    want++;
  }
  return ((((*ext) == 0) && ((*want) == 0)));
}

static const char *find_ext(const char *name) {
  if ((!name)) {
    return NULL;
  }
  const char *dot = strrchr(name, '.');
  if (((!dot) || (dot[1] == 0))) {
    return NULL;
  }
  return ((dot + 1));
}

bool vimg_is_cd_ext(const char *name) {
  const char *e = find_ext(name);
  if ((!e)) {
    return false;
  }
  return (((ext_eq(e, "ISO") || ext_eq(e, "BIN")) || ext_eq(e, "CUE")));
}

bool vimg_is_image_ext(const char *name) {
  const char *e = find_ext(name);
  if ((!e)) {
    return false;
  }
  if (vimg_is_cd_ext(name)) {
    return true;
  }
  static const char *const k_fdd_exts[] = {
      "IMG", "IMA", "FLP", "VFD", "HDM", "XDF", "2HD", "DUP", "FDI",
      "NFD", "DIM", "D88", "D77", "D68", "D98", "1DD", "2D",
  };
  for (size_t i = 0u; (i < (sizeof(k_fdd_exts) / sizeof(k_fdd_exts[0])));
       (i++)) {
    if (ext_eq(e, k_fdd_exts[i])) {
      return true;
    }
  }
  return false;
}

const char *vimg_fmt_name(vimg_fmt_t fmt) {
  switch (fmt) {
  case VIMG_FMT_RAW_FDD:
    return "RAW";
  case VIMG_FMT_FDI:
    return "FDI";
  case VIMG_FMT_NFD_R0:
    return "NFD-R0";
  case VIMG_FMT_NFD_R1:
    return "NFD-R1";
  case VIMG_FMT_D88:
    return "D88";
  case VIMG_FMT_DIM:
    return "DIM";
  case VIMG_FMT_ISO_2048:
    return "ISO";
  case VIMG_FMT_BIN_2352_M1:
    return "BIN-M1";
  case VIMG_FMT_BIN_2352_M2:
    return "BIN-M2";
  case VIMG_FMT_BIN_2336_M2:
    return "BIN-2336";
  case VIMG_FMT_CUE:
    return "CUE";
  default:
    return "?";
  }
}

static bool valid_bps(uint32_t bps) {
  return ((((bps == 512u) || (bps == 1024u)) || (bps == 2048u)));
}

// 標準 FAT BPB の簡易妥当性検査
static bool has_std_fat_bpb(const uint8_t *b, uint32_t len) {
  if ((len < 512u)) {
    return false;
  }
  const uint16_t bps = rd16le((b + 11));
  const uint8_t spc = b[13];
  const uint16_t rsv = rd16le((b + 14));
  const uint8_t fats = b[16];
  if ((((!valid_bps(bps)) || (spc == 0u)) || ((spc & (spc - 1u)) != 0u))) {
    return false;
  }
  if (((rsv == 0u) || ((fats < 1u) || (fats > 4u)))) {
    return false;
  }
  return true;
}

// Human68k（X68000）独自 BPB（+0x12 開始）を標準 FAT12 BPB（+0x0B
// 開始）へ仮想補完
static bool patch_human68k_bpb(uint8_t *dst, uint32_t dst_len) {
  if (((dst_len < 1024u) || has_std_fat_bpb(dst, dst_len))) {
    return false;
  }
  // X68000 Human68k: +0x12 に bps(2, BE or LE), +0x14 spc, +0x15 fats, +0x16
  // rsv(2), +0x18 root(2), +0x1A tot(2), +0x1C media, +0x1D spf 標準 2HD
  // (1232KB = 1,261,568 B) は bps=1024, spc=1, fats=2, rsv=1, root=192,
  // tot=1232, media=0xFE, spf=2
  const uint16_t bps_be = (uint16_t)(((uint16_t)dst[0x12] << 8) | dst[0x13]);
  const uint16_t bps_le = rd16le((dst + 0x12));
  if (((((bps_be == 1024u) && (dst[0x14] == 1u)) && (dst[0x15] == 2u)) &&
       (dst[0x1C] == 0xFEu))) {
    const uint16_t rsv = (uint16_t)(((uint16_t)dst[0x16] << 8) | dst[0x17]);
    const uint16_t root = (uint16_t)(((uint16_t)dst[0x18] << 8) | dst[0x19]);
    const uint16_t tot = (uint16_t)(((uint16_t)dst[0x1A] << 8) | dst[0x1B]);
    const uint8_t spf = dst[0x1D];
    wr16le((dst + 11), 1024u);
    dst[13] = 1u;
    wr16le((dst + 14), ((rsv > 0u) ? rsv : 1u));
    dst[16] = 2u;
    wr16le((dst + 17), ((root > 0u) ? root : 192u));
    wr16le((dst + 19), ((tot > 0u) ? tot : 1232u));
    dst[21] = 0xFEu;
    wr16le((dst + 22), ((spf > 0u) ? spf : 2u));
    wr16le((dst + 24), 8u);
    wr16le((dst + 26), 2u);
    dst[510] = 0x55u;
    dst[511] = 0xAAu;
    return true;
  }
  if (((((bps_le == 1024u) && (dst[0x14] == 1u)) && (dst[0x15] == 2u)) &&
       (dst[0x1C] == 0xFEu))) {
    const uint16_t rsv = rd16le((dst + 0x16));
    const uint16_t root = rd16le((dst + 0x18));
    const uint16_t tot = rd16le((dst + 0x1A));
    const uint8_t spf = dst[0x1D];
    wr16le((dst + 11), 1024u);
    dst[13] = 1u;
    wr16le((dst + 14), ((rsv > 0u) ? rsv : 1u));
    dst[16] = 2u;
    wr16le((dst + 17), ((root > 0u) ? root : 192u));
    wr16le((dst + 19), ((tot > 0u) ? tot : 1232u));
    dst[21] = 0xFEu;
    wr16le((dst + 22), ((spf > 0u) ? spf : 2u));
    wr16le((dst + 24), 8u);
    wr16le((dst + 26), 2u);
    dst[510] = 0x55u;
    dst[511] = 0xAAu;
    return true;
  }
  return false;
}

// ---- D88 ヘルパー ----
static bool range_ok(uint32_t off, uint32_t len, uint32_t total) {
  return ((off <= total) && (len <= (total - off)));
}

static bool d88_find_disk(const uint8_t *src, uint32_t src_len,
                          unsigned disk_idx, uint32_t *base_out,
                          uint32_t *size_out) {
  uint32_t off = 0u;
  for (unsigned i = 0u; (i <= disk_idx); (i++)) {
    if ((!range_ok(off, 0x20u, src_len))) {
      return false;
    }
    const uint32_t sz = rd32le(((src + off) + 0x1Cu));
    if (((sz < 0x2B0u) || (!range_ok(off, sz, src_len)))) {
      return false;
    }
    if ((i == disk_idx)) {
      *base_out = off;
      *size_out = sz;
      return true;
    }
    off += sz;
  }
  return false;
}

static bool d88_scan(const uint8_t *src, uint32_t base, uint32_t disk_sz,
                     vimg_info_t *info, uint8_t *dst, uint32_t dst_cap,
                     char *err, size_t err_cap) {
  // トラックオフセット表の上限（先頭の非ゼロオフセットから算出、最大 164）
  uint32_t min_trk_off = disk_sz;
  for (unsigned t = 0u; (t < 164u); (t++)) {
    if (((0x20u + ((t + 1u) * 4u)) > disk_sz)) {
      break;
    }
    const uint32_t to = rd32le((((src + base) + 0x20u) + (t * 4u)));
    if (((to != 0u) && (to < min_trk_off))) {
      min_trk_off = to;
    }
  }
  if (((min_trk_off == disk_sz) || (min_trk_off < 0x20u))) {
    set_err(err, err_cap, "D88: no tracks");
    return false;
  }
  unsigned max_trks = (((min_trk_off - 0x20u) / 4u));
  if ((max_trks > 164u)) {
    max_trks = 164u;
  }

  uint16_t max_c = 0u;
  uint8_t max_h = 0u;
  uint8_t max_r = 0u;
  uint16_t sec_sz = 0u;
  bool found_sec = false;

  for (unsigned t = 0u; (t < max_trks); (t++)) {
    const uint32_t to = rd32le((((src + base) + 0x20u) + (t * 4u)));
    if (((to == 0u) || (!range_ok(to, 16u, disk_sz)))) {
      continue;
    }
    uint32_t pos = to;
    const uint16_t nsec = rd16le((((src + base) + pos) + 4u));
    for (uint16_t s = 0u; (s < nsec); (s++)) {
      if ((!range_ok(pos, 16u, disk_sz))) {
        break;
      }
      const uint8_t *sh = (((src + base) + pos));
      const uint8_t c = sh[0];
      const uint8_t h = sh[1];
      const uint8_t r = sh[2];
      const uint8_t n = sh[3];
      const uint16_t dsz = rd16le((sh + 14));
      const uint16_t logical_sz = (((n <= 4u) ? (uint16_t)(128u << n) : dsz));
      if ((!range_ok(pos, (16u + (uint32_t)dsz), disk_sz))) {
        break;
      }
      if ((((r >= 1u) && (r <= 64u)) && (h <= 1u))) {
        if ((!found_sec)) {
          sec_sz = logical_sz;
          found_sec = true;
        }
        if ((c > max_c)) {
          max_c = c;
        }
        if ((h > max_h)) {
          max_h = h;
        }
        if ((r > max_r)) {
          max_r = r;
        }
      }
      pos += ((16u + (uint32_t)dsz));
    }
  }

  if (((!found_sec) || (!valid_bps(sec_sz)))) {
    set_err(err, err_cap, "D88: unsupported sector size (need 512/1024/2048)");
    return false;
  }

  const uint16_t cyls = (uint16_t)(max_c + 1u);
  const uint8_t heads = (uint8_t)(max_h + 1u);
  const uint8_t spt = max_r;
  const uint32_t total_secs =
      ((((uint32_t)cyls * (uint32_t)heads) * (uint32_t)spt));
  const uint32_t total_bytes = ((total_secs * (uint32_t)sec_sz));
  if (((total_bytes == 0u) || (total_bytes > ((4u * 1024u) * 1024u)))) {
    set_err(err, err_cap, "D88: invalid geometry");
    return false;
  }

  if ((dst == NULL)) {
    info->fmt = VIMG_FMT_D88;
    info->is_cd = false;
    info->read_only = true; // D88 は安全のため読み込み専用
    info->data_off = base;
    info->data_size = total_bytes;
    info->sectors512 = ((total_bytes / 512u));
    info->sec_size = sec_sz;
    info->cyls = cyls;
    info->heads = heads;
    info->spt = spt;
    memcpy(info->label, (src + base), 16u);
    info->label[16] = 0;
    return true;
  }

  if ((dst_cap < total_bytes)) {
    set_err(err, err_cap, "D88: destination buffer too small");
    return false;
  }
  memset(dst, 0, total_bytes);
  for (unsigned t = 0u; (t < max_trks); (t++)) {
    const uint32_t to = rd32le((((src + base) + 0x20u) + (t * 4u)));
    if (((to == 0u) || (!range_ok(to, 16u, disk_sz)))) {
      continue;
    }
    uint32_t pos = to;
    const uint16_t nsec = rd16le((((src + base) + pos) + 4u));
    for (uint16_t s = 0u; (s < nsec); (s++)) {
      if ((!range_ok(pos, 16u, disk_sz))) {
        break;
      }
      const uint8_t *sh = (((src + base) + pos));
      const uint8_t c = sh[0];
      const uint8_t h = sh[1];
      const uint8_t r = sh[2];
      const uint16_t dsz = rd16le((sh + 14));
      if ((!range_ok(pos, (16u + (uint32_t)dsz), disk_sz))) {
        break;
      }
      if (((((c < cyls) && (h < heads)) && (r >= 1u)) && (r <= spt))) {
        const uint32_t lba = ((
            ((((uint32_t)c * (uint32_t)heads) + (uint32_t)h) * (uint32_t)spt) +
            (uint32_t)(r - 1u)));
        const uint32_t cp =
            ((((uint32_t)dsz < (uint32_t)sec_sz) ? (uint32_t)dsz
                                                 : (uint32_t)sec_sz));
        memcpy((dst + (lba * (uint32_t)sec_sz)), (sh + 16), cp);
      }
      pos += ((16u + (uint32_t)dsz));
    }
  }
  return true;
}

// ---- NFD R0 / R1 ヘルパー ----
static bool nfd_r0_scan(const uint8_t *src, uint32_t src_len, vimg_info_t *info,
                        uint8_t *dst, uint32_t dst_cap, char *err,
                        size_t err_cap) {
  if ((src_len < 0x120u)) {
    set_err(err, err_cap, "NFD-R0: file too small");
    return false;
  }
  const uint32_t hdr_sz = rd32le((src + 0x110u));
  if (((hdr_sz < 0x120u) || (hdr_sz > src_len))) {
    set_err(err, err_cap, "NFD-R0: bad header size");
    return false;
  }
  const uint32_t max_entries = (((hdr_sz - 0x120u) / 16u));
  const uint32_t n_entries =
      (((max_entries < (163u * 26u)) ? max_entries : (163u * 26u)));

  uint16_t max_c = 0u;
  uint8_t max_h = 0u;
  uint8_t max_r = 0u;
  uint16_t sec_sz = 0u;
  bool found = false;
  uint32_t data_pos = hdr_sz;

  for (uint32_t i = 0u; (i < n_entries); (i++)) {
    const uint8_t *e = (((src + 0x120u) + (i * 16u)));
    if ((e[0] == 0xFFu)) {
      continue;
    }
    const uint8_t c = e[0];
    const uint8_t h = e[1];
    const uint8_t r = e[2];
    const uint8_t n = e[3];
    const uint16_t ssz = (((n <= 4u) ? (uint16_t)(128u << n) : 0u));
    if (((ssz == 0u) || ((data_pos + ssz) > src_len))) {
      break;
    }
    if ((((r >= 1u) && (r <= 64u)) && (h <= 1u))) {
      if ((!found)) {
        sec_sz = ssz;
        found = true;
      }
      if ((c > max_c)) {
        max_c = c;
      }
      if ((h > max_h)) {
        max_h = h;
      }
      if ((r > max_r)) {
        max_r = r;
      }
    }
    data_pos += ssz;
  }

  if (((!found) || (!valid_bps(sec_sz)))) {
    set_err(err, err_cap, "NFD-R0: unsupported sector size");
    return false;
  }
  const uint16_t cyls = (uint16_t)(max_c + 1u);
  const uint8_t heads = (uint8_t)(max_h + 1u);
  const uint8_t spt = max_r;
  const uint32_t total_bytes = ((
      (((uint32_t)cyls * (uint32_t)heads) * (uint32_t)spt) * (uint32_t)sec_sz));
  if (((total_bytes == 0u) || (total_bytes > ((4u * 1024u) * 1024u)))) {
    set_err(err, err_cap, "NFD-R0: invalid geometry");
    return false;
  }

  if ((dst == NULL)) {
    info->fmt = VIMG_FMT_NFD_R0;
    info->is_cd = false;
    info->read_only = true;
    info->data_off = hdr_sz;
    info->data_size = total_bytes;
    info->sectors512 = ((total_bytes / 512u));
    info->sec_size = sec_sz;
    info->cyls = cyls;
    info->heads = heads;
    info->spt = spt;
    return true;
  }

  if ((dst_cap < total_bytes)) {
    set_err(err, err_cap, "NFD-R0: buffer too small");
    return false;
  }
  memset(dst, 0, total_bytes);
  data_pos = hdr_sz;
  for (uint32_t i = 0u; (i < n_entries); (i++)) {
    const uint8_t *e = (((src + 0x120u) + (i * 16u)));
    if ((e[0] == 0xFFu)) {
      continue;
    }
    const uint8_t c = e[0];
    const uint8_t h = e[1];
    const uint8_t r = e[2];
    const uint8_t n = e[3];
    const uint16_t ssz = (((n <= 4u) ? (uint16_t)(128u << n) : 0u));
    if (((ssz == 0u) || ((data_pos + ssz) > src_len))) {
      break;
    }
    if (((((c < cyls) && (h < heads)) && (r >= 1u)) && (r <= spt))) {
      const uint32_t lba =
          ((((((uint32_t)c * (uint32_t)heads) + (uint32_t)h) * (uint32_t)spt) +
            (uint32_t)(r - 1u)));
      const uint32_t cp =
          ((((uint32_t)ssz < (uint32_t)sec_sz) ? (uint32_t)ssz
                                               : (uint32_t)sec_sz));
      memcpy((dst + (lba * (uint32_t)sec_sz)), (src + data_pos), cp);
    }
    data_pos += ssz;
  }
  return true;
}

static bool nfd_r1_scan(const uint8_t *src, uint32_t src_len, vimg_info_t *info,
                        uint8_t *dst, uint32_t dst_cap, char *err,
                        size_t err_cap) {
  if ((src_len < (0x120u + (164u * 4u)))) {
    set_err(err, err_cap, "NFD-R1: file too small");
    return false;
  }
  const uint32_t hdr_sz = rd32le((src + 0x110u));
  if (((hdr_sz < 0x120u) || (hdr_sz > src_len))) {
    set_err(err, err_cap, "NFD-R1: bad header size");
    return false;
  }

  uint16_t max_c = 0u;
  uint8_t max_h = 0u;
  uint8_t max_r = 0u;
  uint16_t sec_sz = 0u;
  bool found = false;
  uint32_t data_pos = hdr_sz;

  for (unsigned t = 0u; (t < 164u); (t++)) {
    const uint32_t to = rd32le(((src + 0x120u) + (t * 4u)));
    if (((to == 0u) || (!range_ok(to, 16u, src_len)))) {
      continue;
    }
    const uint16_t nsec = rd16le((src + to));
    const uint16_t ndiag = rd16le(((src + to) + 2u));
    const uint32_t sh_base = ((to + 16u));
    if ((!range_ok(sh_base, ((uint32_t)nsec * 16u), src_len))) {
      break;
    }
    for (uint16_t s = 0u; (s < nsec); (s++)) {
      const uint8_t *sh = (((src + sh_base) + ((uint32_t)s * 16u)));
      const uint8_t c = sh[0];
      const uint8_t h = sh[1];
      const uint8_t r = sh[2];
      const uint8_t n = sh[3];
      const uint8_t retry = sh[10];
      const uint16_t ssz = (((n <= 4u) ? (uint16_t)(128u << n) : 0u));
      const uint32_t adv = (((uint32_t)ssz * ((uint32_t)retry + 1u)));
      if (((ssz == 0u) || (!range_ok(data_pos, adv, src_len)))) {
        break;
      }
      if ((((r >= 1u) && (r <= 64u)) && (h <= 1u))) {
        if ((!found)) {
          sec_sz = ssz;
          found = true;
        }
        if ((c > max_c)) {
          max_c = c;
        }
        if ((h > max_h)) {
          max_h = h;
        }
        if ((r > max_r)) {
          max_r = r;
        }
      }
      data_pos += adv;
    }
    // diag データスキップ
    const uint32_t dg_base = ((sh_base + ((uint32_t)nsec * 16u)));
    for (uint16_t d = 0u; (d < ndiag); (d++)) {
      if ((!range_ok(dg_base, (((uint32_t)d + 1u) * 16u), src_len))) {
        break;
      }
      const uint8_t *dg = (((src + dg_base) + ((uint32_t)d * 16u)));
      const uint32_t dlen = rd32le((dg + 8));
      if (range_ok(data_pos, dlen, src_len)) {
        data_pos += dlen;
      }
    }
  }

  if (((!found) || (!valid_bps(sec_sz)))) {
    set_err(err, err_cap, "NFD-R1: unsupported sector size");
    return false;
  }
  const uint16_t cyls = (uint16_t)(max_c + 1u);
  const uint8_t heads = (uint8_t)(max_h + 1u);
  const uint8_t spt = max_r;
  const uint32_t total_bytes = ((
      (((uint32_t)cyls * (uint32_t)heads) * (uint32_t)spt) * (uint32_t)sec_sz));
  if (((total_bytes == 0u) || (total_bytes > ((4u * 1024u) * 1024u)))) {
    set_err(err, err_cap, "NFD-R1: invalid geometry");
    return false;
  }

  if ((dst == NULL)) {
    info->fmt = VIMG_FMT_NFD_R1;
    info->is_cd = false;
    info->read_only = true;
    info->data_off = hdr_sz;
    info->data_size = total_bytes;
    info->sectors512 = ((total_bytes / 512u));
    info->sec_size = sec_sz;
    info->cyls = cyls;
    info->heads = heads;
    info->spt = spt;
    return true;
  }

  if ((dst_cap < total_bytes)) {
    set_err(err, err_cap, "NFD-R1: buffer too small");
    return false;
  }
  memset(dst, 0, total_bytes);
  data_pos = hdr_sz;
  for (unsigned t = 0u; (t < 164u); (t++)) {
    const uint32_t to = rd32le(((src + 0x120u) + (t * 4u)));
    if (((to == 0u) || (!range_ok(to, 16u, src_len)))) {
      continue;
    }
    const uint16_t nsec = rd16le((src + to));
    const uint16_t ndiag = rd16le(((src + to) + 2u));
    const uint32_t sh_base = ((to + 16u));
    if ((!range_ok(sh_base, ((uint32_t)nsec * 16u), src_len))) {
      break;
    }
    for (uint16_t s = 0u; (s < nsec); (s++)) {
      const uint8_t *sh = (((src + sh_base) + ((uint32_t)s * 16u)));
      const uint8_t c = sh[0];
      const uint8_t h = sh[1];
      const uint8_t r = sh[2];
      const uint8_t n = sh[3];
      const uint8_t retry = sh[10];
      const uint16_t ssz = (((n <= 4u) ? (uint16_t)(128u << n) : 0u));
      const uint32_t adv = (((uint32_t)ssz * ((uint32_t)retry + 1u)));
      if (((ssz == 0u) || (!range_ok(data_pos, adv, src_len)))) {
        break;
      }
      if (((((c < cyls) && (h < heads)) && (r >= 1u)) && (r <= spt))) {
        const uint32_t lba = ((
            ((((uint32_t)c * (uint32_t)heads) + (uint32_t)h) * (uint32_t)spt) +
            (uint32_t)(r - 1u)));
        const uint32_t cp =
            ((((uint32_t)ssz < (uint32_t)sec_sz) ? (uint32_t)ssz
                                                 : (uint32_t)sec_sz));
        memcpy((dst + (lba * (uint32_t)sec_sz)), (src + data_pos), cp);
      }
      data_pos += adv;
    }
    const uint32_t dg_base = ((sh_base + ((uint32_t)nsec * 16u)));
    for (uint16_t d = 0u; (d < ndiag); (d++)) {
      if ((!range_ok(dg_base, (((uint32_t)d + 1u) * 16u), src_len))) {
        break;
      }
      const uint8_t *dg = (((src + dg_base) + ((uint32_t)d * 16u)));
      const uint32_t dlen = rd32le((dg + 8));
      if (range_ok(data_pos, dlen, src_len)) {
        data_pos += dlen;
      }
    }
  }
  return true;
}

// ---- X68000 DIM ヘルパー ----
static bool dim_geom(uint8_t media, uint16_t *cyls, uint8_t *heads,
                     uint8_t *spt, uint16_t *sec_sz) {
  switch (media) {
  case 0u: // 2HD
    *cyls = 77u;
    *heads = 2u;
    *spt = 8u;
    *sec_sz = 1024u;
    return true;
  case 1u: // 2HS
    *cyls = 80u;
    *heads = 2u;
    *spt = 9u;
    *sec_sz = 1024u;
    return true;
  case 2u: // 2HC
    *cyls = 80u;
    *heads = 2u;
    *spt = 15u;
    *sec_sz = 512u;
    return true;
  case 3u: // 2HDE
    *cyls = 80u;
    *heads = 2u;
    *spt = 9u;
    *sec_sz = 1024u;
    return true;
  case 9u: // 2HQ
    *cyls = 80u;
    *heads = 2u;
    *spt = 18u;
    *sec_sz = 512u;
    return true;
  default:
    return false;
  }
}

bool vimg_fdd_probe(const uint8_t *src, uint32_t src_len, const char *name,
                    unsigned disk_idx, vimg_info_t *out, char *err,
                    size_t err_cap) {
  if ((((!src) || (!out)) || (src_len < 512u))) {
    set_err(err, err_cap, "image too small");
    return false;
  }
  memset(out, 0, sizeof(*out));
  const char *ext = find_ext(name);

  // 1. T98-Next NFD (マジックで確定。src_len >= 512 は確認済み)
  if ((memcmp(src, "T98FDDIMAGE.R0\0", 15) == 0)) {
    return nfd_r0_scan(src, src_len, out, NULL, 0u, err, err_cap);
  }
  if ((memcmp(src, "T98FDDIMAGE.R1\0", 15) == 0)) {
    return nfd_r1_scan(src, src_len, out, NULL, 0u, err, err_cap);
  }

  // 2. X68000 DIM (0xAB に "DIFC HEADER")
  if (((src_len >= 256u) && (memcmp((src + 0xAB), "DIFC HEADER", 11) == 0))) {
    uint16_t cyls = 0u;
    uint8_t heads = 0u;
    uint8_t spt = 0u;
    uint16_t ssz = 0u;
    if ((!dim_geom(src[0], (&cyls), (&heads), (&spt), (&ssz)))) {
      set_err(err, err_cap, "DIM: unsupported media type");
      return false;
    }
    const uint32_t total = ((
        (((uint32_t)cyls * (uint32_t)heads) * (uint32_t)spt) * (uint32_t)ssz));
    out->fmt = VIMG_FMT_DIM;
    out->is_cd = false;
    out->read_only = true;
    out->data_off = 256u;
    out->data_size = total;
    out->sectors512 = ((total / 512u));
    out->sec_size = ssz;
    out->cyls = cyls;
    out->heads = heads;
    out->spt = spt;
    return true;
  }

  // 3. Anex86 FDI（拡張子 .fdi またはヘッダ妥当性）
  if ((ext_eq(ext, "FDI") && (src_len >= 4096u))) {
    const uint32_t hdr_sz = rd32le((src + 8));
    const uint32_t data_sz = rd32le((src + 12));
    const uint32_t ssz = rd32le((src + 16));
    const uint32_t spt = rd32le((src + 20));
    const uint32_t heads = rd32le((src + 24));
    const uint32_t cyls = rd32le((src + 28));
    if (((((hdr_sz < 32u) || (data_sz < 512u)) ||
          (!range_ok(hdr_sz, data_sz, src_len))) ||
         ((!valid_bps(ssz)) || ((data_sz % 512u) != 0u)))) {
      set_err(err, err_cap, "FDI: invalid header");
      return false;
    }
    out->fmt = VIMG_FMT_FDI;
    out->is_cd = false;
    out->read_only = false;
    out->data_off = hdr_sz;
    out->data_size = data_sz;
    out->sectors512 = ((data_sz / 512u));
    out->sec_size = (uint16_t)ssz;
    out->cyls = (uint16_t)cyls;
    out->heads = (uint8_t)heads;
    out->spt = (uint8_t)spt;
    return true;
  }

  // 4. D88 系（拡張子 .d88/.d77/.d68/.d98/.1dd/.2d）
  if ((((((ext_eq(ext, "D88") || ext_eq(ext, "D77")) || ext_eq(ext, "D68")) ||
         ext_eq(ext, "D98")) ||
        ext_eq(ext, "1DD")) ||
       ext_eq(ext, "2D"))) {
    uint32_t base = 0u;
    uint32_t dsz = 0u;
    if ((!d88_find_disk(src, src_len, disk_idx, (&base), (&dsz)))) {
      set_err(err, err_cap, "D88: invalid disk header or index");
      return false;
    }
    return d88_scan(src, base, dsz, out, NULL, 0u, err, err_cap);
  }

  // 5. ベタ（Raw）イメージ
  if (((src_len % 512u) != 0u)) {
    set_err(err, err_cap, "RAW: size is not a multiple of 512");
    return false;
  }
  uint16_t bps = 512u;
  if (has_std_fat_bpb(src, src_len)) {
    bps = rd16le((src + 11));
  } else if ((src_len == 1261568u)) {
    // PC-98 / X68000 2HD (77*2*8*1024)
    bps = 1024u;
  }
  out->fmt = VIMG_FMT_RAW_FDD;
  out->is_cd = false;
  out->read_only = false;
  out->data_off = 0u;
  out->data_size = src_len;
  out->sectors512 = ((src_len / 512u));
  out->sec_size = bps;
  return true;
}

bool vimg_fdd_unpack(const uint8_t *src, uint32_t src_len,
                     const vimg_info_t *info, unsigned disk_idx, uint8_t *dst,
                     uint32_t dst_cap, char *err, size_t err_cap) {
  if ((((!src) || (!info)) || (!dst))) {
    set_err(err, err_cap, "invalid argument");
    return false;
  }
  if ((dst_cap < info->data_size)) {
    set_err(err, err_cap, "destination buffer too small");
    return false;
  }

  bool ok = false;
  switch (info->fmt) {
  case VIMG_FMT_RAW_FDD:
  case VIMG_FMT_FDI:
    if ((!range_ok(info->data_off, info->data_size, src_len))) {
      set_err(err, err_cap, "truncated image");
      return false;
    }
    memcpy(dst, (src + info->data_off), info->data_size);
    ok = true;
    break;
  case VIMG_FMT_D88: {
    uint32_t base = 0u;
    uint32_t dsz = 0u;
    if ((!d88_find_disk(src, src_len, disk_idx, (&base), (&dsz)))) {
      set_err(err, err_cap, "D88: disk not found");
      return false;
    }
    ok = d88_scan(src, base, dsz, NULL, dst, dst_cap, err, err_cap);
    break;
  }
  case VIMG_FMT_NFD_R0:
    ok = nfd_r0_scan(src, src_len, NULL, dst, dst_cap, err, err_cap);
    break;
  case VIMG_FMT_NFD_R1:
    ok = nfd_r1_scan(src, src_len, NULL, dst, dst_cap, err, err_cap);
    break;
  case VIMG_FMT_DIM: {
    memset(dst, 0, info->data_size);
    const uint32_t trk_bytes =
        (((uint32_t)info->spt * (uint32_t)info->sec_size));
    const uint32_t ntrks = (((uint32_t)info->cyls * (uint32_t)info->heads));
    uint32_t pos = 256u;
    for (uint32_t t = 0u; ((t < ntrks) && (t < 170u)); (t++)) {
      if ((src[(1u + t)] == 0u)) {
        continue;
      }
      if (((pos + trk_bytes) > src_len)) {
        break;
      }
      memcpy((dst + (t * trk_bytes)), (src + pos), trk_bytes);
      pos += trk_bytes;
    }
    ok = true;
    break;
  }
  default:
    set_err(err, err_cap, "unsupported FDD format");
    return false;
  }

  if (ok) {
    (void)patch_human68k_bpb(dst, info->data_size);
  }
  return ok;
}

// ---- CD-ROM 判定（ISO 2048 / Raw 2352 M1・M2 / Raw 2336 M2）----
static bool is_sync12(const uint8_t *p) {
  static const uint8_t k_sync[12] = {0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
                                     0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u};
  return ((memcmp(p, k_sync, 12u) == 0));
}

static bool is_iso_pvd(const uint8_t *sec2048) {
  return (((sec2048[0] == 1u) && (memcmp((sec2048 + 1), "CD001", 5u) == 0)));
}

bool vimg_cd_probe(const uint8_t *probe_buf, uint32_t probe_len,
                   uint32_t file_size, vimg_info_t *out, char *err,
                   size_t err_cap) {
  if (((!probe_buf) || (!out))) {
    set_err(err, err_cap, "invalid argument");
    return false;
  }
  memset(out, 0, sizeof(*out));
  out->is_cd = true;
  out->read_only = true;

  // 1. 標準 ISO 2048（LBA 16 = offset 32768）
  if (((probe_len >= (17u * 2048u)) &&
       is_iso_pvd((probe_buf + (16u * 2048u))))) {
    out->fmt = VIMG_FMT_ISO_2048;
    out->cd_stride = 2048u;
    out->cd_off = 0u;
    out->cd_sectors = ((file_size / 2048u));
    out->data_size = file_size;
    return true;
  }

  // 2. Raw 2352 Mode 1（LBA 16 = offset 16*2352 + 16）
  if (((probe_len >= (17u * 2352u)) &&
       is_sync12((probe_buf + (16u * 2352u))))) {
    const uint8_t *s16 = ((probe_buf + (16u * 2352u)));
    if (is_iso_pvd((s16 + 16u))) {
      out->fmt = VIMG_FMT_BIN_2352_M1;
      out->cd_stride = 2352u;
      out->cd_off = 16u;
      out->cd_sectors = ((file_size / 2352u));
      out->data_size = ((out->cd_sectors * 2048u));
      return true;
    }
    if (is_iso_pvd((s16 + 24u))) {
      out->fmt = VIMG_FMT_BIN_2352_M2;
      out->cd_stride = 2352u;
      out->cd_off = 24u;
      out->cd_sectors = ((file_size / 2352u));
      out->data_size = ((out->cd_sectors * 2048u));
      return true;
    }
  }

  // 3. Raw 2336 Mode 2（LBA 16 = offset 16*2336 + 8）
  if (((probe_len >= (17u * 2336u)) &&
       is_iso_pvd(((probe_buf + (16u * 2336u)) + 8u)))) {
    out->fmt = VIMG_FMT_BIN_2336_M2;
    out->cd_stride = 2336u;
    out->cd_off = 8u;
    out->cd_sectors = ((file_size / 2336u));
    out->data_size = ((out->cd_sectors * 2048u));
    return true;
  }

  set_err(err, err_cap, "ISO9660 PVD (CD001) not found");
  return false;
}

// ---- .cue 簡易パーサ ----
static bool ci_prefix(const char *s, const char *kw) {
  while ((*kw)) {
    if ((to_up((*s)) != to_up((*kw)))) {
      return false;
    }
    s++;
    kw++;
  }
  return true;
}

bool vimg_cue_parse(const char *cue_text, uint32_t cue_len, char *bin_name,
                    size_t bin_cap, uint16_t *stride, uint16_t *off,
                    vimg_fmt_t *fmt) {
  if ((((!cue_text) || (!bin_name)) || (bin_cap < 2u))) {
    return false;
  }
  bin_name[0] = 0;
  *stride = 2352u;
  *off = 16u;
  *fmt = VIMG_FMT_BIN_2352_M1;

  bool got_file = false;
  bool got_mode = false;
  uint32_t pos = 0u;
  while ((pos < cue_len)) {
    while (((pos < cue_len) &&
            ((((cue_text[pos] == ' ') || (cue_text[pos] == '\t')) ||
              (cue_text[pos] == '\r')) ||
             (cue_text[pos] == '\n')))) {
      pos++;
    }
    const uint32_t line_start = pos;
    while ((((pos < cue_len) && (cue_text[pos] != '\n')) &&
            (cue_text[pos] != '\r'))) {
      pos++;
    }
    const uint32_t line_len = ((pos - line_start));
    if ((line_len == 0u)) {
      continue;
    }
    char line[256];
    const uint32_t cp =
        (((line_len < (sizeof(line) - 1u)) ? line_len : (sizeof(line) - 1u)));
    memcpy(line, (cue_text + line_start), cp);
    line[cp] = 0;

    if (((!got_file) && ci_prefix(line, "FILE "))) {
      const char *p = ((line + 5));
      while ((((*p) == ' ') || ((*p) == '\t'))) {
        p++;
      }
      size_t k = 0u;
      if (((*p) == '"')) {
        p++;
        while (((((*p) != 0) && ((*p) != '"')) && ((k + 1u) < bin_cap))) {
          bin_name[(k++)] = (*(p++));
        }
      } else {
        while ((((((*p) != 0) && ((*p) != ' ')) && ((*p) != '\t')) &&
                ((k + 1u) < bin_cap))) {
          bin_name[(k++)] = (*(p++));
        }
      }
      bin_name[k] = 0;
      if ((k > 0u)) {
        got_file = true;
      }
    } else if (((got_file && (!got_mode)) && ci_prefix(line, "TRACK "))) {
      if (strstr(line, "MODE1/2048")) {
        *stride = 2048u;
        *off = 0u;
        *fmt = VIMG_FMT_ISO_2048;
        got_mode = true;
      } else if (strstr(line, "MODE1/2352")) {
        *stride = 2352u;
        *off = 16u;
        *fmt = VIMG_FMT_BIN_2352_M1;
        got_mode = true;
      } else if (strstr(line, "MODE2/2352")) {
        *stride = 2352u;
        *off = 24u;
        *fmt = VIMG_FMT_BIN_2352_M2;
        got_mode = true;
      } else if (strstr(line, "MODE2/2336")) {
        *stride = 2336u;
        *off = 8u;
        *fmt = VIMG_FMT_BIN_2336_M2;
        got_mode = true;
      }
    }
  }
  return got_file;
}
