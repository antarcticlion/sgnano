// PC-9801SX エミュレータ 多形式 HDD イメージ解析（2026-12-06）。
// 対応形式: Anex86 (.hdi) / T98-Next (.nhd) / T98 (.thd) / SL9821 (.slh) /
// Microsoft Fixed VHD (.vhd) / 生ベタイメージ (.hdd/.img/.raw)。
#include "disk98.h"
#include <stdio.h>
#include <string.h>

static uint16_t rd16_le(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] | ((uint16_t)p[1] << 8)));
}

static uint32_t rd32_le(const uint8_t *p) {
  return (((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) |
            ((uint32_t)p[2] << 16)) |
           ((uint32_t)p[3] << 24)));
}

static uint16_t rd16_be(const uint8_t *p) {
  return (uint16_t)((((uint16_t)p[0] << 8) | (uint16_t)p[1]));
}

static uint32_t rd32_be(const uint8_t *p) {
  return ((((((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)) |
            ((uint32_t)p[2] << 8)) |
           (uint32_t)p[3]));
}

static uint64_t rd64_be(const uint8_t *p) {
  return ((((uint64_t)rd32_be(p) << 32) | (uint64_t)rd32_be((p + 4))));
}

static bool has_ext_ci(const char *path, const char *ext) {
  if (((!path) || (!ext))) {
    return false;
  }
  size_t plen = strlen(path);
  size_t elen = strlen(ext);
  if ((plen < elen)) {
    return false;
  }
  const char *p = (((path + plen) - elen));
  for (size_t i = 0u; (i < elen); (i++)) {
    char a = p[i];
    char b = ext[i];
    if (((a >= 'A') && (a <= 'Z'))) {
      a = (char)(a + ('a' - 'A'));
    }
    if (((b >= 'A') && (b <= 'Z'))) {
      b = (char)(b + ('a' - 'A'));
    }
    if ((a != b)) {
      return false;
    }
  }
  return true;
}

const char *disk98_hdd_fmt_name(disk98_hdd_fmt_t fmt) {
  switch (fmt) {
  case DISK98_FMT_HDI:
    return "HDI";
  case DISK98_FMT_NHD:
    return "NHD";
  case DISK98_FMT_THD:
    return "THD";
  case DISK98_FMT_SLH:
    return "SLH";
  case DISK98_FMT_VHD:
    return "VHD";
  case DISK98_FMT_RAW_HDD:
    return "RAW-HDD";
  default:
    return "UNKNOWN";
  }
}

bool disk98_hdd_probe(const uint8_t *head, uint32_t head_len,
                      const uint8_t *tail512, uint32_t file_size,
                      const char *path, disk98_hdd_info_t *out, char *err,
                      uint32_t err_sz) {
  if ((((!head) || (!out)) || (file_size < 512u))) {
    if ((err && (err_sz > 0u))) {
      (void)snprintf(err, err_sz, "invalid HDD image");
    }
    return false;
  }
  memset(out, 0, sizeof(*out));

  // 1. T98-Next (.nhd): 先頭マジック "T98HDDIMAGE.R0"
  if (((head_len >= 0x120u) && (memcmp(head, "T98HDDIMAGE.R0", 14u) == 0))) {
    uint32_t hsz = rd32_le((head + 0x110u));
    uint32_t cyl = rd32_le((head + 0x114u));
    uint16_t hds = rd16_le((head + 0x118u));
    uint16_t spt = rd16_le((head + 0x11Au));
    uint16_t ssz = rd16_le((head + 0x11Cu));
    if (((((hsz < 512u) || (hsz >= file_size)) ||
          ((ssz != 256u) && (ssz != 512u))) ||
         ((hds == 0u) || (spt == 0u)))) {
      if ((err && (err_sz > 0u))) {
        (void)snprintf(err, err_sz, "corrupt NHD header");
      }
      return false;
    }
    uint32_t dsz = ((file_size - hsz));
    out->fmt = DISK98_FMT_NHD;
    out->data_off = hsz;
    out->data_size = dsz;
    out->sec_size = ssz;
    out->cylinders = (uint16_t)(((cyl > 65535u) ? 65535u : cyl));
    out->heads = (uint8_t)(((hds > 255u) ? 255u : hds));
    out->sectors_per_track = (uint8_t)(((spt > 255u) ? 255u : spt));
    out->total_sectors = ((dsz / (uint32_t)ssz));
    return true;
  }

  // 2. Microsoft Fixed VHD (.vhd): 末尾 512B フッタに "conectix"
  if (((tail512 && (file_size > 512u)) &&
       (memcmp(tail512, "conectix", 8u) == 0))) {
    uint32_t dtype = rd32_be((tail512 + 60u));
    if ((dtype != 2u)) {
      if ((err && (err_sz > 0u))) {
        (void)snprintf(err, err_sz, "only Fixed VHD (type=2) is supported");
      }
      return false;
    }
    uint64_t cur_sz = rd64_be((tail512 + 48u));
    uint32_t dsz = ((file_size - 512u));
    if (((cur_sz > 0u) && (cur_sz < (uint64_t)dsz))) {
      dsz = (uint32_t)cur_sz;
    }
    uint16_t cyl = rd16_be((tail512 + 56u));
    uint8_t hds = tail512[58u];
    uint8_t spt = tail512[59u];
    if (((hds == 0u) || (spt == 0u))) {
      hds = 16u;
      spt = 63u;
    }
    if ((cyl == 0u)) {
      uint32_t c = (((dsz / 512u) / ((uint32_t)hds * (uint32_t)spt)));
      cyl = (uint16_t)(((c > 65535u) ? 65535u : c));
    }
    out->fmt = DISK98_FMT_VHD;
    out->data_off = 0u;
    out->data_size = dsz;
    out->sec_size = 512u;
    out->cylinders = cyl;
    out->heads = hds;
    out->sectors_per_track = spt;
    out->total_sectors = ((dsz / 512u));
    return true;
  }

  // 3. Anex86 PC-98 HDD (.hdi): 4096B ヘッダ
  if ((has_ext_ci(path, ".hdi") && (head_len >= 32u))) {
    uint32_t hsz = rd32_le((head + 8u));
    uint32_t dsz = rd32_le((head + 12u));
    uint32_t ssz = rd32_le((head + 16u));
    uint32_t spt = rd32_le((head + 20u));
    uint32_t hds = rd32_le((head + 24u));
    uint32_t cyl = rd32_le((head + 28u));
    if (((((hsz < 32u) || (hsz >= file_size)) ||
          ((ssz != 256u) && (ssz != 512u))) ||
         ((hds == 0u) || (spt == 0u)))) {
      if ((err && (err_sz > 0u))) {
        (void)snprintf(err, err_sz, "corrupt HDI header");
      }
      return false;
    }
    uint32_t avail = ((file_size - hsz));
    if (((dsz == 0u) || (dsz > avail))) {
      dsz = avail;
    }
    out->fmt = DISK98_FMT_HDI;
    out->data_off = hsz;
    out->data_size = dsz;
    out->sec_size = (uint16_t)ssz;
    out->cylinders = (uint16_t)(((cyl > 65535u) ? 65535u : cyl));
    out->heads = (uint8_t)(((hds > 255u) ? 255u : hds));
    out->sectors_per_track = (uint8_t)(((spt > 255u) ? 255u : spt));
    out->total_sectors = ((dsz / ssz));
    return true;
  }

  // 4. T98 PC-98 HDD (.thd): 256B ヘッダ、固定 8H x 33S x 256B
  if ((has_ext_ci(path, ".thd") && (file_size > 256u))) {
    uint16_t cyl = rd16_le(head);
    uint32_t dsz = ((file_size - 256u));
    if ((cyl == 0u)) {
      cyl = (uint16_t)((dsz / (256u * (8u * 33u))));
    }
    out->fmt = DISK98_FMT_THD;
    out->data_off = 256u;
    out->data_size = dsz;
    out->sec_size = 256u;
    out->cylinders = cyl;
    out->heads = 8u;
    out->sectors_per_track = 33u;
    out->total_sectors = ((dsz / 256u));
    return true;
  }

  // 5. SL9821 HDD (.slh): 512B ヘッダ
  if (((has_ext_ci(path, ".slh") && (head_len >= 32u)) &&
       (file_size > 512u))) {
    uint32_t ssz = rd32_le((head + 16u));
    uint32_t spt = rd32_le((head + 20u));
    uint32_t hds = rd32_le((head + 24u));
    uint32_t cyl = rd32_le((head + 28u));
    if (((ssz != 256u) && (ssz != 512u))) {
      ssz = 512u;
    }
    if (((hds == 0u) || (spt == 0u))) {
      hds = 8u;
      spt = 17u;
    }
    uint32_t dsz = ((file_size - 512u));
    if ((cyl == 0u)) {
      cyl = (((dsz / ssz) / (hds * spt)));
    }
    out->fmt = DISK98_FMT_SLH;
    out->data_off = 512u;
    out->data_size = dsz;
    out->sec_size = (uint16_t)ssz;
    out->cylinders = (uint16_t)(((cyl > 65535u) ? 65535u : cyl));
    out->heads = (uint8_t)(((hds > 255u) ? 255u : hds));
    out->sectors_per_track = (uint8_t)(((spt > 255u) ? 255u : spt));
    out->total_sectors = ((dsz / ssz));
    return true;
  }

  // 6. 生ベタ HDD イメージ (.hdd / .img / .raw)
  uint16_t ssz = 512u;
  uint8_t hds = 8u;
  uint8_t spt = 17u;
  if ((file_size >= ((64u * 1024u) * 1024u))) {
    hds = 16u;
    spt = 63u;
  }
  uint32_t tot = ((file_size / (uint32_t)ssz));
  uint32_t cyl = ((tot / ((uint32_t)hds * (uint32_t)spt)));
  if ((cyl == 0u)) {
    cyl = 1u;
  }
  if ((cyl > 65535u)) {
    cyl = 65535u;
  }
  out->fmt = DISK98_FMT_RAW_HDD;
  out->data_off = 0u;
  out->data_size = ((tot * (uint32_t)ssz));
  out->sec_size = ssz;
  out->cylinders = (uint16_t)cyl;
  out->heads = hds;
  out->sectors_per_track = spt;
  out->total_sectors = tot;
  return true;
}
