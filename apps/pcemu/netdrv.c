// PC-9801SX エミュレータ DOS ネットワークドライブ リダイレクタ（2026-12-06）。
// DOS INT 2Fh AX=11xxh（RMDIR/MKDIR/CHDIR/CLOSE/COMMIT/READ/WRITE/DISKINFO/
// ATTR/RENAME/DELETE/OPEN/CREATE/FINDFIRST/FINDNEXT/SEEK/EXTOPEN）を処理し、
// sgnano のネイティブドライブを PC-98 DOS から読み書きできるようにする。
#include "netdrv.h"
#include <stdio.h>
#include <string.h>

// DOS 4.0+/FreeDOS SDA オフセット
#define SDA_DTA_PTR 0x0Cu
#define SDA_FN1 0x9Eu
#define SDA_FN2 0x11Eu
#define SDA_SDB 0x19Eu
#define SDA_FDIR 0x1B3u
#define SDA_SATTR 0x24Du
#define SDA_OMODE 0x24Eu
#define SDA_EXT_ACTION 0x2E1u
#define SDA_EXT_ATTR 0x2E3u
#define SDA_EXT_MODE 0x2E5u

// DOS エラーコード
#define DOS_ERR_FILENOTFOUND 2u
#define DOS_ERR_PATHNOTFOUND 3u
#define DOS_ERR_TOOMANYFILES 4u
#define DOS_ERR_ACCESSDENIED 5u
#define DOS_ERR_NO_MORE_FILES 18u
#define DOS_ERR_FILE_EXISTS 80u

static char up_ch(char c) {
  if (((c >= 'a') && (c <= 'z'))) {
    return (char)(c - ('a' - 'A'));
  }
  return c;
}

static uint16_t rd16_p(cpu386_t *c, uint32_t lin) {
  return (uint16_t)(((uint16_t)cpu386_rd_phys(c, lin) |
                     ((uint16_t)cpu386_rd_phys(c, (lin + 1u)) << 8)));
}

static uint32_t rd32_p(cpu386_t *c, uint32_t lin) {
  return (((uint32_t)rd16_p(c, lin) |
           ((uint32_t)rd16_p(c, (lin + 2u)) << 16)));
}

static void wr16_p(cpu386_t *c, uint32_t lin, uint16_t v) {
  cpu386_wr_phys(c, lin, (uint8_t)(v & 0xFFu));
  cpu386_wr_phys(c, (lin + 1u), (uint8_t)(v >> 8));
}

static void wr32_p(cpu386_t *c, uint32_t lin, uint32_t v) {
  wr16_p(c, lin, (uint16_t)(v & 0xFFFFu));
  wr16_p(c, (lin + 2u), (uint16_t)(v >> 16));
}

static uint32_t far_to_lin(uint16_t seg, uint16_t off) {
  return ((((uint32_t)seg << 4) + (uint32_t)off));
}

static void set_iret_cf(pc_machine_t *pc, bool on) {
  uint32_t sp_lin =
      ((pc->cpu.seg_base[CPU386_SS] + (pc->cpu.regs[CPU386_ESP] & 0xFFFFu)));
  uint16_t fl = rd16_p((&pc->cpu), (sp_lin + 4u));
  if (on) {
    fl |= (uint16_t)CPU386_CF;
  } else {
    fl = (uint16_t)(fl & (~(uint16_t)CPU386_CF));
  }
  wr16_p((&pc->cpu), (sp_lin + 4u), fl);
}

static void set_ax16(pc_machine_t *pc, uint16_t v) {
  pc->cpu.regs[CPU386_EAX] =
      (((pc->cpu.regs[CPU386_EAX] & 0xFFFF0000u) | (uint32_t)v));
}

static void set_r16(pc_machine_t *pc, int r, uint16_t v) {
  pc->cpu.regs[r] = (((pc->cpu.regs[r] & 0xFFFF0000u) | (uint32_t)v));
}

static uint16_t get_r16(const pc_machine_t *pc, int r) {
  return (uint16_t)(pc->cpu.regs[r] & 0xFFFFu);
}

static uint16_t read_stack_arg(pc_machine_t *pc) {
  // INT 2Fh フレーム (IP, CS, FLAGS = 6B) の直上にある引数ワードを読む
  uint32_t sp_lin =
      ((pc->cpu.seg_base[CPU386_SS] + (pc->cpu.regs[CPU386_ESP] & 0xFFFFu)));
  return rd16_p((&pc->cpu), (sp_lin + 6u));
}

static void read_cstr(cpu386_t *c, uint32_t lin, char *out, uint32_t max) {
  uint32_t i = 0u;
  while (((i + 1u) < max)) {
    uint8_t b = cpu386_rd_phys(c, (lin + i));
    if ((b == 0u)) {
      break;
    }
    out[i] = (char)b;
    i++;
  }
  out[i] = '\0';
}

static void write_cstr(cpu386_t *c, uint32_t lin, const char *s,
                       uint32_t max) {
  uint32_t i = 0u;
  while (((s[i] != '\0') && ((i + 1u) < max))) {
    cpu386_wr_phys(c, (lin + i), (uint8_t)s[i]);
    i++;
  }
  cpu386_wr_phys(c, (lin + i), 0u);
}

static void to_fcb11(const char *name, char out11[11]) {
  memset(out11, ' ', 11u);
  if ((strcmp(name, ".") == 0)) {
    out11[0] = '.';
    return;
  }
  if ((strcmp(name, "..") == 0)) {
    out11[0] = '.';
    out11[1] = '.';
    return;
  }
  const char *dot = strrchr(name, '.');
  size_t nlen = ((dot ? (size_t)(dot - name) : strlen(name)));
  if ((nlen > 8u)) {
    nlen = 8u;
  }
  for (size_t i = 0u; (i < nlen); (i++)) {
    out11[i] = up_ch(name[i]);
  }
  if (dot) {
    const char *e = ((dot + 1));
    for (size_t i = 0u; ((i < 3u) && (e[i] != '\0')); (i++)) {
      out11[(8u + i)] = up_ch(e[i]);
    }
  }
}

static bool match_fcb11(const char pat[11], const char name[11]) {
  for (int i = 0; (i < 11); (i++)) {
    if ((pat[i] == '?')) {
      continue;
    }
    if ((up_ch(pat[i]) != up_ch(name[i]))) {
      return false;
    }
  }
  return true;
}

static bool is_our_dos_path(const netdrv98_t *nd, const char *dos_path) {
  if (((!dos_path) || (dos_path[0] == '\0'))) {
    return false;
  }
  return (((up_ch(dos_path[0]) == nd->drive_letter) && (dos_path[1] == ':')));
}

static void dos_to_host_path(const netdrv98_t *nd, const char *dos_path,
                             char *out, uint32_t out_sz) {
  const char *rel = dos_path;
  if (((rel[0] != '\0') && (rel[1] == ':'))) {
    rel += 2;
  }
  while ((((*rel) == '\\') || ((*rel) == '/'))) {
    rel++;
  }
  size_t rlen = strlen(nd->host_root);
  char root_clean[NETDRV98_PATH_MAX];
  (void)snprintf(root_clean, sizeof(root_clean), "%s", nd->host_root);
  while (((rlen > 3u) && (root_clean[(rlen - 1u)] == '/'))) {
    root_clean[(rlen - 1u)] = '\0';
    rlen--;
  }
  if (((*rel) == '\0')) {
    (void)snprintf(out, out_sz, "%s", root_clean);
    return;
  }
  char sub[NETDRV98_PATH_MAX];
  size_t i = 0u;
  while (((rel[i] != '\0') && ((i + 1u) < sizeof(sub)))) {
    sub[i] = (((rel[i] == '\\') ? '/' : rel[i]));
    i++;
  }
  while (((i > 0u) && (sub[(i - 1u)] == '/'))) {
    i--;
  }
  sub[i] = '\0';
  size_t pos = 0u;
  size_t k = 0u;
  while (((root_clean[k] != '\0') && ((pos + 1u) < out_sz))) {
    out[pos] = root_clean[k];
    pos++;
    k++;
  }
  if ((((pos > 0u) && (out[(pos - 1u)] != '/')) && ((pos + 1u) < out_sz))) {
    out[pos] = '/';
    pos++;
  }
  k = 0u;
  while (((sub[k] != '\0') && ((pos + 1u) < out_sz))) {
    out[pos] = sub[k];
    pos++;
    k++;
  }
  out[pos] = '\0';
}

static bool sft_is_ours(const netdrv98_t *nd, cpu386_t *c, uint32_t sft) {
  uint16_t di = rd16_p(c, (sft + 0x05u));
  if (((di & 0x8000u) == 0u)) {
    return false;
  }
  return (((uint8_t)(di & 0x3Fu) == nd->drive_idx));
}

static void fill_sft(const netdrv98_t *nd, cpu386_t *c, uint32_t sft,
                     uint16_t mode, uint8_t attr, uint16_t slot, uint32_t size,
                     const char *dos_path) {
  const char *base = strrchr(dos_path, '\\');
  if ((!base)) {
    base = strrchr(dos_path, '/');
  }
  base = ((base ? (base + 1) : dos_path));
  char fcb[11];
  to_fcb11(base, fcb);

  wr16_p(c, (sft + 0x02u), mode);
  cpu386_wr_phys(c, (sft + 0x04u), attr);
  wr16_p(c, (sft + 0x05u), (uint16_t)(0x8040u | (uint16_t)nd->drive_idx));
  wr32_p(c, (sft + 0x07u), 0u);
  wr16_p(c, (sft + 0x0Bu), slot);
  wr16_p(c, (sft + 0x0Du), 0x6000u); // 12:00:00
  wr16_p(c, (sft + 0x0Fu), 0x5D86u); // 2026-12-06
  wr32_p(c, (sft + 0x11u), size);
  wr32_p(c, (sft + 0x15u), 0u);
  for (uint32_t i = 0u; (i < 11u); (i++)) {
    cpu386_wr_phys(c, ((sft + 0x20u) + i), (uint8_t)fcb[i]);
  }
}

static int alloc_file_slot(const netdrv98_t *nd) {
  for (uint32_t i = 0u; (i < NETDRV98_MAX_OPEN); (i++)) {
    if ((!nd->files[i].used)) {
      return (int)i;
    }
  }
  return -1;
}

static void write_fdir(cpu386_t *c, uint32_t fdir, const netdrv98_dirent_t *e) {
  char fcb[11];
  to_fcb11(e->name, fcb);
  for (uint32_t i = 0u; (i < 11u); (i++)) {
    cpu386_wr_phys(c, (fdir + i), (uint8_t)fcb[i]);
  }
  uint8_t attr = ((e->is_dir ? 0x10u : (uint8_t)(e->attr & 0x27u)));
  cpu386_wr_phys(c, (fdir + 11u), attr);
  for (uint32_t i = 12u; (i < 22u); (i++)) {
    cpu386_wr_phys(c, (fdir + i), 0u);
  }
  wr16_p(c, (fdir + 22u), 0x6000u); // time
  wr16_p(c, (fdir + 24u), 0x5D86u); // date
  wr16_p(c, (fdir + 26u), 0u);      // start cluster
  wr32_p(c, (fdir + 28u), (e->is_dir ? 0u : e->size));
}

static bool search_next_match(netdrv98_t *nd, pc_machine_t *pc,
                              uint32_t sdb_lin, uint32_t fdir_lin,
                              uint8_t sid) {
  if ((sid >= NETDRV98_MAX_SEARCH)) {
    return false;
  }
  netdrv98_search_t *sr = (&nd->searches[sid]);
  if (((!sr->active) || (!sr->ents))) {
    return false;
  }
  if ((sr->search_attr == 0x08u)) {
    // ボリュームラベル単独検索: 1 回だけ "SGNANO_HOST" を返す
    if ((sr->next_idx == 0u)) {
      sr->next_idx = 1u;
      netdrv98_dirent_t vol;
      memset((&vol), 0, sizeof(vol));
      (void)snprintf(vol.name, sizeof(vol.name), "SGNANO");
      vol.attr = 0x08u;
      wr16_p((&pc->cpu), (sdb_lin + 13u), 1u);
      write_fdir((&pc->cpu), fdir_lin, (&vol));
      cpu386_wr_phys((&pc->cpu), (fdir_lin + 11u), 0x08u);
      return true;
    }
    sr->active = false;
    return false;
  }
  while ((sr->next_idx < sr->count)) {
    const netdrv98_dirent_t *e = (&sr->ents[sr->next_idx]);
    sr->next_idx++;
    if ((e->is_dir && ((sr->search_attr & 0x10u) == 0u))) {
      continue;
    }
    char fcb[11];
    to_fcb11(e->name, fcb);
    if ((!match_fcb11(sr->pat11, fcb))) {
      continue;
    }
    wr16_p((&pc->cpu), (sdb_lin + 13u), (uint16_t)sr->next_idx);
    write_fdir((&pc->cpu), fdir_lin, e);
    return true;
  }
  sr->active = false;
  return false;
}

static void handle_register_dos(netdrv98_t *nd, pc_machine_t *pc) {
  // ES:BX = List of Lists (SYSVARS), DS:SI = SDA
  uint16_t lol_seg = pc->cpu.sregs[CPU386_ES];
  uint16_t lol_off = get_r16(pc, CPU386_EBX);
  uint16_t sda_seg = pc->cpu.sregs[CPU386_DS];
  uint16_t sda_off = get_r16(pc, CPU386_ESI);
  nd->lol_lin = far_to_lin(lol_seg, lol_off);
  nd->sda_lin = far_to_lin(sda_seg, sda_off);

  uint16_t cds_off = rd16_p((&pc->cpu), (nd->lol_lin + 0x16u));
  uint16_t cds_seg = rd16_p((&pc->cpu), (nd->lol_lin + 0x18u));
  nd->cds_lin = far_to_lin(cds_seg, cds_off);
  nd->lastdrive = cpu386_rd_phys((&pc->cpu), (nd->lol_lin + 0x21u));
  // CDS の並びを見て 88 バイト（DOS 4.0〜6.x / FreeDOS 1.4）か
  // 112 バイト（新しい FreeDOS）かを決める。B: の頭が 'B' で ':' が続く方。
  uint8_t b88 = cpu386_rd_phys((&pc->cpu), (nd->cds_lin + 88u));
  uint8_t b112 = cpu386_rd_phys((&pc->cpu), (nd->cds_lin + 112u));
  uint8_t c89 = cpu386_rd_phys((&pc->cpu), (nd->cds_lin + 89u));
  uint8_t c113 = cpu386_rd_phys((&pc->cpu), (nd->cds_lin + 113u));
  bool is_b88 = (((b88 == (uint8_t)'B') || (b88 == (uint8_t)'b')));
  bool is_b112 = (((b112 == (uint8_t)'B') || (b112 == (uint8_t)'b')));
  if ((is_b88 && (c89 == (uint8_t)':'))) {
    nd->cds_size = 88u;
    nd->cds_flags_off = 0x43u;
    nd->cds_bslash_off = 0x4Fu;
  } else if ((is_b112 && (c113 == (uint8_t)':'))) {
    nd->cds_size = 112u;
    nd->cds_flags_off = 0x44u;
    nd->cds_bslash_off = 0x5Au;
  } else {
    nd->cds_size = 88u;
    nd->cds_flags_off = 0x43u;
    nd->cds_bslash_off = 0x4Fu;
  }

  if (((nd->cds_lin == 0u) || (nd->drive_idx >= nd->lastdrive))) {
    return;
  }
  uint32_t cds = ((nd->cds_lin + ((uint32_t)nd->drive_idx * nd->cds_size)));
  for (uint32_t i = 0u; (i < nd->cds_size); (i++)) {
    cpu386_wr_phys((&pc->cpu), (cds + i), 0u);
  }
  cpu386_wr_phys((&pc->cpu), (cds + 0u), (uint8_t)nd->drive_letter);
  cpu386_wr_phys((&pc->cpu), (cds + 1u), (uint8_t)':');
  cpu386_wr_phys((&pc->cpu), (cds + 2u), (uint8_t)'\\');
  cpu386_wr_phys((&pc->cpu), (cds + 3u), 0u);
  wr16_p((&pc->cpu), (cds + nd->cds_flags_off), 0xC000u); // NETWORK|PHYSICAL
  wr16_p((&pc->cpu), (cds + nd->cds_bslash_off), 2u);    // backslash offset

  // IVT[0x2F] を退避して F000:1900 へフック
  pc->net_old_2f_off = rd16_p((&pc->cpu), (0x2Fu * 4u));
  pc->net_old_2f_seg = rd16_p((&pc->cpu), ((0x2Fu * 4u) + 2u));
  wr16_p((&pc->cpu), (0x2Fu * 4u), 0x1900u);
  wr16_p((&pc->cpu), ((0x2Fu * 4u) + 2u), 0xF000u);
  nd->dos_ready = true;
}

static bool chain_old_2f(pc_machine_t *pc) {
  if (((pc->net_old_2f_seg == 0u) && (pc->net_old_2f_off == 0u))) {
    return false;
  }
  pc->cpu.sregs[CPU386_CS] = pc->net_old_2f_seg;
  pc->cpu.seg_base[CPU386_CS] = (((uint32_t)pc->net_old_2f_seg << 4));
  pc->cpu.eip = (uint32_t)pc->net_old_2f_off;
  return false;
}

static bool netdrv98_trap(pc_machine_t *pc) {
  netdrv98_t *nd = (netdrv98_t *)pc->net_ctx;
  if ((!nd)) {
    return false;
  }
  uint16_t ax = get_r16(pc, CPU386_EAX);
  if (((ax & 0xFF00u) == 0xFF00u)) { // AL = DOS のメジャー版（今は使わない）
    handle_register_dos(nd, pc);
    return true;
  }
  uint8_t ah = (uint8_t)(ax >> 8);
  uint8_t al = (uint8_t)(ax & 0xFFu);
  if (((ah != 0x11u) || (!nd->dos_ready))) {
    return chain_old_2f(pc);
  }
  if ((al == 0x00u)) {
    set_ax16(pc, (uint16_t)((ax & 0xFF00u) | 0x00FFu));
    return true;
  }

  cpu386_t *c = (&pc->cpu);
  uint32_t sda = nd->sda_lin;
  uint32_t sft = far_to_lin(c->sregs[CPU386_ES], get_r16(pc, CPU386_EDI));

  // SFT ベース操作 (CLOSE/COMMIT/READ/WRITE/SEEK)
  if (((((al == 0x06u) || (al == 0x07u)) ||
        ((al == 0x08u) || (al == 0x09u))) ||
       (al == 0x21u))) {
    if ((!sft_is_ours(nd, c, sft))) {
      return chain_old_2f(pc);
    }
    uint16_t slot = rd16_p(c, (sft + 0x0Bu));
    if (((slot >= NETDRV98_MAX_OPEN) || (!nd->files[slot].used))) {
      set_ax16(pc, DOS_ERR_ACCESSDENIED);
      set_iret_cf(pc, true);
      return true;
    }
    netdrv98_file_t *nf = (&nd->files[slot]);
    if ((al == 0x06u)) { // CLOSE
      uint16_t ref = rd16_p(c, (sft + 0x00u));
      if ((ref > 0u)) {
        ref--;
        wr16_p(c, (sft + 0x00u), ref);
      }
      if ((ref == 0u)) {
        if ((nd->vfs.close_fn && nf->fh)) {
          nd->vfs.close_fn(nd->vfs.user, nf->fh);
        }
        nf->fh = NULL;
        nf->used = false;
      }
      set_iret_cf(pc, false);
      return true;
    }
    if ((al == 0x07u)) { // COMMIT
      set_iret_cf(pc, false);
      return true;
    }
    if ((al == 0x08u)) { // READ
      uint16_t want = get_r16(pc, CPU386_ECX);
      uint32_t pos = rd32_p(c, (sft + 0x15u));
      uint16_t dta_off = rd16_p(c, (sda + SDA_DTA_PTR));
      uint16_t dta_seg = rd16_p(c, ((sda + SDA_DTA_PTR) + 2u));
      uint32_t dta = far_to_lin(dta_seg, dta_off);
      uint8_t buf[512];
      uint32_t total = 0u;
      while ((total < (uint32_t)want)) {
        uint32_t chunk = (((uint32_t)want - total));
        if ((chunk > sizeof(buf))) {
          chunk = sizeof(buf);
        }
        int32_t got = ((nd->vfs.read_fn
                            ? nd->vfs.read_fn(nd->vfs.user, nf->fh,
                                              (pos + total), buf, chunk)
                            : -1));
        if ((got <= 0)) {
          break;
        }
        for (int32_t i = 0; (i < got); (i++)) {
          cpu386_wr_phys(c, ((dta + total) + (uint32_t)i), buf[i]);
        }
        total += (uint32_t)got;
        if (((uint32_t)got < chunk)) {
          break;
        }
      }
      wr32_p(c, (sft + 0x15u), (pos + total));
      set_r16(pc, CPU386_ECX, (uint16_t)total);
      set_iret_cf(pc, false);
      return true;
    }
    if ((al == 0x09u)) { // WRITE
      uint16_t want = get_r16(pc, CPU386_ECX);
      uint32_t pos = rd32_p(c, (sft + 0x15u));
      if ((want == 0u)) {
        // CX=0: 現在位置で切り詰め
        if (nd->vfs.trunc_fn) {
          (void)nd->vfs.trunc_fn(nd->vfs.user, nf->host_path, (&nf->fh), pos);
        }
        nf->size = pos;
        wr32_p(c, (sft + 0x11u), pos);
        set_r16(pc, CPU386_ECX, 0u);
        set_iret_cf(pc, false);
        return true;
      }
      uint16_t dta_off = rd16_p(c, (sda + SDA_DTA_PTR));
      uint16_t dta_seg = rd16_p(c, ((sda + SDA_DTA_PTR) + 2u));
      uint32_t dta = far_to_lin(dta_seg, dta_off);
      uint8_t buf[512];
      uint32_t total = 0u;
      while ((total < (uint32_t)want)) {
        uint32_t chunk = (((uint32_t)want - total));
        if ((chunk > sizeof(buf))) {
          chunk = sizeof(buf);
        }
        for (uint32_t i = 0u; (i < chunk); (i++)) {
          buf[i] = cpu386_rd_phys(c, ((dta + total) + i));
        }
        uint32_t nsz = nf->size;
        int32_t put = ((nd->vfs.write_fn
                            ? nd->vfs.write_fn(nd->vfs.user, nf->fh,
                                               (pos + total), buf, chunk,
                                               (&nsz))
                            : -1));
        if ((put <= 0)) {
          set_ax16(pc, DOS_ERR_ACCESSDENIED);
          set_iret_cf(pc, true);
          return true;
        }
        nf->size = nsz;
        total += (uint32_t)put;
      }
      wr32_p(c, (sft + 0x15u), (pos + total));
      wr32_p(c, (sft + 0x11u), nf->size);
      set_r16(pc, CPU386_ECX, (uint16_t)total);
      set_iret_cf(pc, false);
      return true;
    }
    if ((al == 0x21u)) { // SEEK FROM END
      int32_t rel = (int32_t)(((uint32_t)get_r16(pc, CPU386_ECX) << 16) |
                              (uint32_t)get_r16(pc, CPU386_EDX));
      int64_t np = (((int64_t)nf->size + (int64_t)rel));
      if ((np < 0)) {
        np = 0;
      }
      uint32_t up = (uint32_t)np;
      wr32_p(c, (sft + 0x15u), up);
      set_ax16(pc, (uint16_t)(up & 0xFFFFu));
      set_r16(pc, CPU386_EDX, (uint16_t)(up >> 16));
      set_iret_cf(pc, false);
      return true;
    }
  }

  // GET DISK INFO (110Ch): ES:DI = CDS
  if ((al == 0x0Cu)) {
    uint8_t dch = cpu386_rd_phys(c, sft);
    if ((up_ch((char)dch) != nd->drive_letter)) {
      return chain_old_2f(pc);
    }
    set_ax16(pc, 64u);    // 64 sectors/cluster (32KB)
    set_r16(pc, CPU386_EBX, 32768u); // total clusters (~1GB 表現)
    set_r16(pc, CPU386_ECX, 512u);   // bytes/sector
    set_r16(pc, CPU386_EDX, 16384u); // free clusters
    set_iret_cf(pc, false);
    return true;
  }

  // FIND NEXT (111Ch): SDA SDB の drive byte (bit7=network, bit0..5=drive)
  if ((al == 0x1Cu)) {
    uint32_t sdb = ((sda + SDA_SDB));
    uint8_t drv = cpu386_rd_phys(c, sdb);
    if ((((drv & 0x80u) == 0u) ||
         ((uint8_t)(drv & 0x3Fu) != nd->drive_idx))) {
      return chain_old_2f(pc);
    }
    uint8_t sid = cpu386_rd_phys(c, (sdb + 15u));
    if (search_next_match(nd, pc, sdb, (sda + SDA_FDIR), sid)) {
      set_iret_cf(pc, false);
    } else {
      set_ax16(pc, DOS_ERR_NO_MORE_FILES);
      set_iret_cf(pc, true);
    }
    return true;
  }

  if ((al == 0x23u)) { // QUALIFY REMOTE FILE NAME (DOS/V・FreeDOS の truename)
    char in[NETDRV98_PATH_MAX];
    uint32_t src =
        far_to_lin(pc->cpu.sregs[CPU386_DS], get_r16(pc, CPU386_ESI));
    uint32_t dst =
        far_to_lin(pc->cpu.sregs[CPU386_ES], get_r16(pc, CPU386_EDI));
    read_cstr(c, src, in, sizeof(in));
    if (((in[0] == '\0') || (in[1] != ':'))) {
      // 相対パスは DOS（カレントドライブ）に任せる。ここで Z: を付けると
      // COMSPEC など A: のファイルまで Z: に化けてしまう。
      return chain_old_2f(pc);
    }
    if ((up_ch(in[0]) != nd->drive_letter)) {
      return chain_old_2f(pc);
    }
    char out[NETDRV98_PATH_MAX];
    (void)snprintf(out, sizeof(out), "%.250s", in);
    write_cstr(c, dst, out, 128u);
    set_iret_cf(pc, false);
    return true;
  }

  // パスベース操作 (SDA fn1 を検査)
  char fn1[128];
  read_cstr(c, (sda + SDA_FN1), fn1, sizeof(fn1));
  if ((!is_our_dos_path(nd, fn1))) {
    return chain_old_2f(pc);
  }
  char hpath[NETDRV98_PATH_MAX];
  dos_to_host_path(nd, fn1, hpath, sizeof(hpath));

  if ((al == 0x05u)) { // CHDIR
    bool is_d = false;
    uint32_t sz = 0u;
    uint8_t at = 0u;
    bool ok = (((strcmp((fn1 + 2), "\\") == 0) ||
                ((nd->vfs.stat_fn &&
                  nd->vfs.stat_fn(nd->vfs.user, hpath, (&is_d), (&sz),
                                  (&at))) &&
                 is_d)));
    if ((!ok)) {
      set_ax16(pc, DOS_ERR_PATHNOTFOUND);
      set_iret_cf(pc, true);
      return true;
    }
    uint32_t cds = ((nd->cds_lin + ((uint32_t)nd->drive_idx * nd->cds_size)));
    for (uint32_t i = 0u; (i < 66u); (i++)) {
      uint8_t ch = (uint8_t)fn1[i];
      cpu386_wr_phys(c, (cds + i), ch);
      if ((ch == 0u)) {
        break;
      }
    }
    set_iret_cf(pc, false);
    return true;
  }

  if ((al == 0x03u)) { // MKDIR
    if ((nd->vfs.mkdir_fn && nd->vfs.mkdir_fn(nd->vfs.user, hpath))) {
      set_iret_cf(pc, false);
    } else {
      set_ax16(pc, DOS_ERR_ACCESSDENIED);
      set_iret_cf(pc, true);
    }
    return true;
  }

  if ((al == 0x01u)) { // RMDIR
    if ((nd->vfs.remove_fn && nd->vfs.remove_fn(nd->vfs.user, hpath))) {
      set_iret_cf(pc, false);
    } else {
      set_ax16(pc, DOS_ERR_PATHNOTFOUND);
      set_iret_cf(pc, true);
    }
    return true;
  }

  if ((al == 0x0Fu)) { // GET FILE ATTR
    bool is_d = false;
    uint32_t sz = 0u;
    uint8_t at = 0u;
    if (((!nd->vfs.stat_fn) ||
         (!nd->vfs.stat_fn(nd->vfs.user, hpath, (&is_d), (&sz), (&at))))) {
      set_ax16(pc, DOS_ERR_FILENOTFOUND);
      set_iret_cf(pc, true);
      return true;
    }
    set_ax16(pc, (uint16_t)(is_d ? 0x10u : (uint16_t)(at & 0x27u)));
    set_r16(pc, CPU386_EBX, (uint16_t)(sz >> 16));
    set_r16(pc, CPU386_EDI, (uint16_t)(sz & 0xFFFFu));
    set_r16(pc, CPU386_ECX, 0x6000u);
    set_r16(pc, CPU386_EDX, 0x5D86u);
    set_iret_cf(pc, false);
    return true;
  }

  if ((al == 0x0Eu)) { // SET FILE ATTR
    set_iret_cf(pc, false);
    return true;
  }

  if ((al == 0x11u)) { // RENAME
    char fn2[128];
    read_cstr(c, (sda + SDA_FN2), fn2, sizeof(fn2));
    if ((!is_our_dos_path(nd, fn2))) {
      set_ax16(pc, DOS_ERR_ACCESSDENIED);
      set_iret_cf(pc, true);
      return true;
    }
    char hpath2[NETDRV98_PATH_MAX];
    dos_to_host_path(nd, fn2, hpath2, sizeof(hpath2));
    if ((nd->vfs.rename_fn &&
         nd->vfs.rename_fn(nd->vfs.user, hpath, hpath2))) {
      set_iret_cf(pc, false);
    } else {
      set_ax16(pc, DOS_ERR_FILENOTFOUND);
      set_iret_cf(pc, true);
    }
    return true;
  }

  if ((al == 0x13u)) { // DELETE
    if ((nd->vfs.remove_fn && nd->vfs.remove_fn(nd->vfs.user, hpath))) {
      set_iret_cf(pc, false);
    } else {
      set_ax16(pc, DOS_ERR_FILENOTFOUND);
      set_iret_cf(pc, true);
    }
    return true;
  }

  if ((((al == 0x16u) || (al == 0x17u)) || (al == 0x2Eu))) {
    // OPEN (16) / CREATE (17) / EXTENDED OPEN (2E)
    bool create = ((al == 0x17u));
    bool trunc = ((al == 0x17u));
    uint16_t mode = 0u;
    if ((al == 0x16u)) {
      mode = read_stack_arg(pc);
    } else if ((al == 0x17u)) {
      mode = 2u;
    } else {
      uint16_t act = rd16_p(c, (sda + SDA_EXT_ACTION));
      mode = rd16_p(c, (sda + SDA_EXT_MODE));
      bool is_d = false;
      uint32_t sz = 0u;
      uint8_t at = 0u;
      bool exists =
          (((nd->vfs.stat_fn &&
             nd->vfs.stat_fn(nd->vfs.user, hpath, (&is_d), (&sz), (&at))) &&
            (!is_d)));
      if (exists) {
        if (((act & 0x0Fu) == 0u)) {
          set_ax16(pc, DOS_ERR_FILE_EXISTS);
          set_iret_cf(pc, true);
          return true;
        }
        trunc = (((act & 0x0Fu) == 2u));
        set_r16(pc, CPU386_ECX, (trunc ? 3u : 1u));
      } else {
        if (((act & 0xF0u) == 0u)) {
          set_ax16(pc, DOS_ERR_FILENOTFOUND);
          set_iret_cf(pc, true);
          return true;
        }
        create = true;
        trunc = true;
        set_r16(pc, CPU386_ECX, 2u);
      }
    }
    int slot = alloc_file_slot(nd);
    if ((slot < 0)) {
      set_ax16(pc, DOS_ERR_TOOMANYFILES);
      set_iret_cf(pc, true);
      return true;
    }
    uint32_t fsz = 0u;
    void *fh = ((nd->vfs.open_fn ? nd->vfs.open_fn(nd->vfs.user, hpath, create,
                                                   trunc, (&fsz))
                                 : NULL));
    if ((!fh)) {
      set_ax16(pc, DOS_ERR_FILENOTFOUND);
      set_iret_cf(pc, true);
      return true;
    }
    netdrv98_file_t *nf = (&nd->files[slot]);
    nf->used = true;
    nf->fh = fh;
    nf->size = fsz;
    (void)snprintf(nf->host_path, sizeof(nf->host_path), "%s", hpath);
    fill_sft(nd, c, sft, mode, 0x20u, (uint16_t)slot, fsz, fn1);
    set_iret_cf(pc, false);
    return true;
  }

  if ((al == 0x1Bu)) { // FIND FIRST
    const char *slash = strrchr(fn1, '\\');
    char dir_dos[128];
    char pat_str[32];
    if (slash) {
      size_t dlen = (size_t)(slash - fn1);
      if ((dlen <= 2u)) {
        dlen = 3u;
      }
      if ((dlen >= sizeof(dir_dos))) {
        dlen = ((sizeof(dir_dos) - 1u));
      }
      memcpy(dir_dos, fn1, dlen);
      dir_dos[dlen] = '\0';
      (void)snprintf(pat_str, sizeof(pat_str), "%.31s", (slash + 1));
    } else {
      (void)snprintf(dir_dos, sizeof(dir_dos), "%c:\\", nd->drive_letter);
      (void)snprintf(pat_str, sizeof(pat_str), "%.31s", (fn1 + 2));
    }
    char hdir[NETDRV98_PATH_MAX];
    dos_to_host_path(nd, dir_dos, hdir, sizeof(hdir));

    uint8_t sid = (uint8_t)(nd->search_rr % NETDRV98_MAX_SEARCH);
    nd->search_rr++;
    netdrv98_search_t *sr = (&nd->searches[sid]);
    if ((!sr->ents)) {
      uint32_t ebytes =
          ((uint32_t)(NETDRV98_MAX_ENTS * sizeof(netdrv98_dirent_t)));
      sr->ents = (netdrv98_dirent_t *)(nd->alloc_fn ? nd->alloc_fn(ebytes)
                                                    : NULL);
    }
    if ((!sr->ents)) {
      set_ax16(pc, DOS_ERR_NO_MORE_FILES);
      set_iret_cf(pc, true);
      return true;
    }
    sr->count =
        ((nd->vfs.list_fn
              ? nd->vfs.list_fn(nd->vfs.user, hdir, sr->ents, NETDRV98_MAX_ENTS)
              : 0u));
    sr->next_idx = 0u;
    sr->search_attr = cpu386_rd_phys(c, (sda + SDA_SATTR));
    to_fcb11(pat_str, sr->pat11);
    (void)snprintf(sr->host_dir, sizeof(sr->host_dir), "%s", hdir);
    sr->active = true;

    uint32_t sdb = ((sda + SDA_SDB));
    cpu386_wr_phys(c, sdb, (uint8_t)(0x80u | nd->drive_idx));
    for (uint32_t i = 0u; (i < 11u); (i++)) {
      cpu386_wr_phys(c, ((sdb + 1u) + i), (uint8_t)sr->pat11[i]);
    }
    cpu386_wr_phys(c, (sdb + 12u), sr->search_attr);
    cpu386_wr_phys(c, (sdb + 15u), sid);

    if (search_next_match(nd, pc, sdb, (sda + SDA_FDIR), sid)) {
      set_iret_cf(pc, false);
    } else {
      set_ax16(pc, DOS_ERR_NO_MORE_FILES);
      set_iret_cf(pc, true);
    }
    return true;
  }

  return chain_old_2f(pc);
}

void netdrv98_init(netdrv98_t *nd, char drive_letter, const char *host_root,
                   const netdrv98_vfs_t *vfs, void *(*alloc_fn)(uint32_t),
                   void (*free_fn)(void *)) {
  memset(nd, 0, sizeof(*nd));
  char d = up_ch(drive_letter);
  if (((d < 'D') || (d > 'Z'))) {
    d = 'Z';
  }
  nd->drive_letter = d;
  nd->drive_idx = (uint8_t)(d - 'A');
  (void)snprintf(nd->host_root, sizeof(nd->host_root), "%s",
                 (host_root ? host_root : "A:/"));
  if (vfs) {
    nd->vfs = (*vfs);
  }
  nd->alloc_fn = alloc_fn;
  nd->free_fn = free_fn;
  nd->cds_size = 88u;
  nd->cds_flags_off = 0x43u;
  nd->cds_bslash_off = 0x4Fu;
}

void netdrv98_shutdown(netdrv98_t *nd) {
  if ((!nd)) {
    return;
  }
  for (uint32_t i = 0u; (i < NETDRV98_MAX_OPEN); (i++)) {
    if ((nd->files[i].used && nd->files[i].fh)) {
      if (nd->vfs.close_fn) {
        nd->vfs.close_fn(nd->vfs.user, nd->files[i].fh);
      }
      nd->files[i].fh = NULL;
      nd->files[i].used = false;
    }
  }
  for (uint32_t i = 0u; (i < NETDRV98_MAX_SEARCH); (i++)) {
    if ((nd->searches[i].ents && nd->free_fn)) {
      nd->free_fn(nd->searches[i].ents);
      nd->searches[i].ents = NULL;
    }
  }
}

void netdrv98_attach(netdrv98_t *nd, pc_machine_t *pc) {
  if (((!nd) || (!pc))) {
    return;
  }
  pc->net_ctx = nd;
  pc->net_trap = netdrv98_trap;
  pc->net_want_mount = true;
  pc->net_mounted = false;
}
