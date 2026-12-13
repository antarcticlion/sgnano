// IBM PC/AT（486SX 既定）エミュレータ SGX フロントエンド（2026-12-06）。
//
// 使い方:
//   pcemu.sgx <config.epc|image>            （拡張子 .epc なら設定ファイル）
//   pcemu.sgx -a <fd.img> -c <hd.img>       （FD と HD を同時に接続）
//   pcemu.sgx -fd1 <fd1.img> -hd1 <hd1.img>
// 引数なしで起動すると、ファームウェア共通のファイル選択画面を出す
// (SGX ABI 5.37)。
//
// .epc の例:
//   fd0 = A:/pcemu/dos621_1.img
//   hd0 = A:/pcemu/hdd.img
//   ram_kb = 4096
//   boot = auto
//   net_drive = Z
//   net_root = A:/
//
// 画面:
//   - VGA テキスト（Mode 00h..03h）: sgnano 画面モード 1（80x30 テキスト）
//   - VGA Mode 13h（320x200x256）: sgnano 画面モード 7
//     （320x200x8 ビットマップ）
//   - VGA Mode 12h（640x480x16）  : sgnano 画面モード 3（640x480 CLUT8 FB）
// 終了: F12 キー（MS-DOS 内で ESC を使うため SGX_F_ESC_KEY を使用）
#include "cfgpc.h"
#include "netdrv.h"
#include "pc.h"
#include "sgx_api.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;

typedef struct {
  sgx_file_t *fp;
  uint32_t sectors;
  bool writable;
  char path[CFGPC_PATH_MAX];
} sgx_disk_t;

static pc_machine_t g_pc;

#ifdef PCEMU_DEBUG
// 診断: VGA の VRAM（4 プレーン x 64KB）のハッシュ。画面が変わったかを見る。
static uint32_t vga_hash(void) {
  uint32_t h = 2166136261u;
  for (uint32_t i = 0u; (i < 262144u); (i++)) {
    h ^= g_pc.vga.vram[i];
    h *= 16777619u;
  }
  return h;
}
#endif
static sgx_disk_t g_disks[PC_MAX_DRIVES]; // 0=FD0, 1=FD1, 2=HD0, 3=HD1
static uint8_t g_cur_vga_mode = 0xFFu;
static uint32_t *g_fb_shadow = NULL;
static bool g_fb_shadow_valid = false;

// システムカーソル（sgx->mouse）の前回値
static int32_t g_mouse_prev_x = 0;
static int32_t g_mouse_prev_y = 0;
static bool g_mouse_inited = false;

#define PCEMU_ARENA_ALIGN(x) (((uint32_t)(x) + 63u) & (~63u))
#define PCEMU_CLUT4_WORDS (480u * 80u) // 640x480x4bpp = 153,600B (38,400 words)

// VGA 4プレーン 4bit -> CLUT4 (上位ニブル左, リトルエンディアン uint16_t)
static const uint16_t g_p4_lut[16] = {
    0x0000u, 0x0100u, 0x1000u, 0x1100u, 0x0001u, 0x0101u, 0x1001u, 0x1101u,
    0x0010u, 0x0110u, 0x1010u, 0x1110u, 0x0011u, 0x0111u, 0x1011u, 0x1111u,
};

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

// CGA/VGA 4bit 色番号 -> sgnano テキスト属性色（PC-98 互換 16 色）
static const uint8_t k_vga_to_pc98[16] = {0, 1, 4,  5,  2,  3,  6,  7,
                                          8, 9, 12, 13, 10, 11, 14, 15};

static bool is_sjis_lead(uint8_t b) {
  return ((((b >= 0x81u) && (b <= 0x9Fu)) || ((b >= 0xE0u) && (b <= 0xFCu))));
}

// VGA のテキスト属性（bit0-3 文字色、bit4-6 背景色、bit7 ブリンク/背景の
// 4 ビット目）を、sgnano のテキスト属性（bit0-3 文字色、bit4-7 背景色、
// bit12 ブリンク）へ直す。
static uint32_t vga_attr_to_text(const vga_state_t *v, uint8_t at) {
  const bool blink = (((v->ac[0x10u] & 0x08u) != 0u));
  const uint32_t fg = ((uint32_t)k_vga_to_pc98[(at & 0x0Fu)]);
  uint32_t bg;
  if (blink) {
    bg = ((uint32_t)k_vga_to_pc98[((at >> 4) & 0x07u)]);
  } else {
    bg = ((uint32_t)k_vga_to_pc98[((at >> 4) & 0x0Fu)]);
  }
  uint32_t a = ((fg | (bg << 4)));
  if ((blink && ((at & 0x80u) != 0u))) {
    a |= 0x1000u; // TATTR_BLINK
  }
  return a;
}

static bool sgx_disk_rd(void *ctx, uint32_t lba, uint8_t *buf512) {
  sgx_disk_t *d = (sgx_disk_t *)ctx;
  if ((((!d) || (!d->fp)) || (lba >= d->sectors))) {
    return false;
  }
  // ra_read は 0 = 成功のエラーコードを返す（512 ではない）。
  return ((sgx->ra_read(d->fp, (lba * 512u), buf512, 512u) == 0));
}

static bool sgx_disk_wr(void *ctx, uint32_t lba, const uint8_t *buf512) {
  sgx_disk_t *d = (sgx_disk_t *)ctx;
  if (((((!d) || (!d->fp)) || (!d->writable)) || (lba >= d->sectors))) {
    return false;
  }
  if ((!sgx->ra_write)) {
    return false;
  }
  return ((sgx->ra_write(d->fp, (lba * 512u), buf512, 512u) == 0));
}

static uint16_t dac_to_rgb555(const vga_state_t *v, uint8_t idx) {
  // VGA の DAC は 6 ビット。ファームの rgb() は 0..255 を受け取り、
  // 画素の並び（BGR555）に合わせて詰める。ここで R/B を逆にしない。
  unsigned r = (((unsigned)v->dac[(((uint32_t)idx * 3u) + 0u)] << 2));
  unsigned g = (((unsigned)v->dac[(((uint32_t)idx * 3u) + 1u)] << 2));
  unsigned b = (((unsigned)v->dac[(((uint32_t)idx * 3u) + 2u)] << 2));
  return sgx->rgb(r, g, b);
}

static void render_vga(pc_machine_t *pc) {
  vga_state_t *v = (&pc->vga);
  if ((!v->dirty)) {
    return;
  }
  if ((v->mode != g_cur_vga_mode)) {
    if (((v->mode <= 0x03u) || (v->mode == 0x07u))) {
      (void)sgx->set_mode((1u | SGX_MODE_CLOSE_PLANES));
      sgx->text_clear(0x07u);
    } else if ((v->mode == 0x13u)) {
      (void)sgx->set_mode((((7u | SGX_MODE_NO_TEXT) | SGX_MODE_BM_CACHED) |
                           SGX_MODE_CLOSE_PLANES));
    } else if ((v->mode == 0x12u)) {
      (void)sgx->set_mode(
          (((4u | SGX_MODE_NO_TEXT) | SGX_MODE_NO_LR) | SGX_MODE_CLOSE_PLANES));
      sgx->set_write_page(0);
      sgx->set_disp_page(0);
      g_fb_shadow_valid = false;
    }
    g_cur_vga_mode = v->mode;
  }

  if (((v->mode <= 0x03u) || (v->mode == 0x07u))) {
    uint8_t p = v->active_page;
    for (uint8_t r = 0u; (r < v->rows); (r++)) {
      for (uint8_t c = 0u; (c < v->cols); (c++)) {
        uint8_t ch;
        uint8_t at;
        uint32_t cp;
        uint32_t attr;
        vga_text_get_cell(v, p, c, r, (&ch), (&at));
        cp = (uint32_t)ch;
        if (((ch >= 0xA1u) && (ch <= 0xDFu))) {
          cp = (((0xFF61u + (uint32_t)ch) - 0xA1u)); // 半角カナ
        } else if (((is_sjis_lead(ch)) && ((c + 1u) < v->cols))) {
          uint8_t ch2 = 0u;
          uint8_t at2 = 0u;
          vga_text_get_cell(v, p, (uint8_t)(c + 1u), r, (&ch2), (&at2));
          const uint32_t u = sgx->sjis_to_ucs(ch, ch2);
          if ((u != 0u)) {
            cp = u;
          }
        }
        if ((cp < 0x20u)) {
          cp = 0x20u;
        }
        attr = vga_attr_to_text(v, at);
        if (((c == v->cursor_x[p]) && (r == v->cursor_y[p]))) {
          attr |= 0x0800u; // TATTR_REVERSE（色反転カーソル）
        }
        const unsigned used = sgx->text_put(c, r, cp, attr);
        if ((used > 1u)) {
          c = (uint8_t)(c + (used - 1u)); // 全角の右半分を飛ばす
        }
      }
    }
    (void)sgx->text_puts(0u, 27u, "pcemu (486SX)  F12: exit", 0x06u);
  } else if ((v->mode == 0x13u)) {
    uint8_t *bm = sgx->bm_vram();
    for (int i = 0; (i < 256); (i++)) {
      sgx->bm_palette(i, dac_to_rgb555(v, (uint8_t)i));
    }
    if ((bm != NULL)) {
      memcpy(bm, v->vram, 64000u);
      sgx->bm_flush(0u, 0u, 320u, 200u);
    }
  } else if ((v->mode == 0x12u)) {
    for (int i = 0; (i < 16); (i++)) {
      sgx->fb_palette(i, dac_to_rgb555(v, v->ac[i]));
    }
    uint32_t *dst32 = (uint32_t *)sgx->fb_page(0);
    if ((dst32 != NULL)) {
      uint16_t p4_lut[16];
      memcpy(p4_lut, g_p4_lut, sizeof(p4_lut));
      const uint8_t *gp0 = v->vram;
      const uint8_t *gp1 = ((v->vram + 65536u));
      const uint8_t *gp2 = ((v->vram + 131072u));
      const uint8_t *gp3 = ((v->vram + 196608u));
      uint32_t *sh = g_fb_shadow;
      bool sh_ok = (((sh != NULL) && g_fb_shadow_valid));
      for (uint32_t o = 0u; (o < PCEMU_CLUT4_WORDS); (o++)) {
        uint32_t w = pack_clut4_word(p4_lut, gp0[o], gp1[o], gp2[o], gp3[o]);
        if (((!sh_ok) || (sh[o] != w))) {
          dst32[o] = w;
          if (sh) {
            sh[o] = w;
          }
        }
      }
      if (sh) {
        g_fb_shadow_valid = true;
      }
    }
  }
  v->dirty = false;
}

// ゲストへ渡すスキャンコードの待ち行列。8042 の出力は 1 バイトなので、
// 続けて渡すとゲストがポート 0x60 を読む前に上書きされる。1 フレームに
// 1 つだけ、出力が空いているとき（ゲストが読んだとき）に渡す。
static uint16_t key_out_q[64];
static uint8_t key_out_head, key_out_tail;

static void key_out_push(uint8_t sc, uint8_t asc) {
  const uint8_t n = (uint8_t)((key_out_tail + 1u) & 63u);
  if ((n != key_out_head)) {
    key_out_q[key_out_tail] =
        (uint16_t)(((uint16_t)sc << 8) | (uint16_t)asc);
    key_out_tail = n;
  }
}

static bool key_out_pop(uint16_t *v) {
  if ((key_out_head == key_out_tail)) {
    return false;
  }
  (*v) = key_out_q[key_out_head];
  key_out_head = (uint8_t)((key_out_head + 1u) & 63u);
  return true;
}

static uint8_t ascii_to_scancode(int k) {
  static const uint8_t k_alpha[26] = {
      0x1Eu, 0x30u, 0x2Eu, 0x20u, 0x12u, 0x21u, 0x22u, 0x23u, 0x17u,
      0x24u, 0x25u, 0x26u, 0x32u, 0x31u, 0x18u, 0x19u, 0x10u, 0x13u,
      0x1Fu, 0x14u, 0x16u, 0x2Fu, 0x11u, 0x2Du, 0x15u, 0x2Cu};
  static const uint8_t k_digit[10] = {0x0Bu, 0x02u, 0x03u, 0x04u, 0x05u,
                                      0x06u, 0x07u, 0x08u, 0x09u, 0x0Au};
  if (((k >= 'a') && (k <= 'z'))) {
    return k_alpha[(k - 'a')];
  }
  if (((k >= 'A') && (k <= 'Z'))) {
    return k_alpha[(k - 'A')];
  }
  if (((k >= '0') && (k <= '9'))) {
    return k_digit[(k - '0')];
  }
  if ((k == 0x1B)) {
    return 0x01u;
  }
  if ((k == 0x08)) {
    return 0x0Eu;
  }
  if ((k == 0x09)) {
    return 0x0Fu;
  }
  if (((k == 0x0D) || (k == 0x0A))) {
    return 0x1Cu;
  }
  if ((k == 0x20)) {
    return 0x39u;
  }
  if ((k == '.')) {
    return 0x34u;
  }
  if ((k == '/')) {
    return 0x35u;
  }
  if ((k == '\\')) {
    return 0x2Bu;
  }
  if ((k == '-')) {
    return 0x0Cu;
  }
  if ((k == '=')) {
    return 0x0Du;
  }
  if ((k == ',')) {
    return 0x33u;
  }
  if ((k == '\'')) {
    return 0x28u;
  }
  if (((k == ':') || (k == ';'))) {
    return 0x27u;
  }
  if ((k == 0x7F)) {
    return 0x53u;
  }
  return 0x39u;
}

static bool is_hdd_path(const char *path) {
  size_t n = strlen(path);
  if (((n >= 4u) && ((strcasecmp(((path + n) - 4u), ".hdd") == 0)))) {
    return true;
  }
  if (((n >= 4u) && ((strcasecmp(((path + n) - 4u), ".vhd") == 0)))) {
    return true;
  }
  return false;
}

// slot: 0=FD0, 1=FD1, 2=HD0, 3=HD1
static bool open_disk_image(int slot, const char *path) {
  int err = 0;
  sgx_file_t *fp = sgx->ra_open(path, (&err));
  if ((fp == NULL)) {
    printf("pcemu: cannot open %s (%d)\n", path, err);
    return false;
  }
  uint32_t sz = sgx->ra_size(fp);
  uint32_t sectors = ((sz / 512u));
  if ((sectors == 0u)) {
    sgx->ra_close(fp);
    printf("pcemu: %s is too small\n", path);
    return false;
  }
  g_disks[slot].fp = fp;
  g_disks[slot].sectors = sectors;
  g_disks[slot].writable =
      ((((sgx->ra_write != NULL)) &&
        (sgx->writable ? sgx->writable(path) : true)));
  (void)snprintf(g_disks[slot].path, sizeof(g_disks[slot].path), "%s", path);
  printf("pcemu: %s %s (%u sectors, %s)\n",
         ((slot < 2) ? "FD" : "HD"), path, (unsigned)sectors,
         (g_disks[slot].writable ? "read/write" : "read-only"));
  return true;
}

static void close_all_disks(void) {
  for (int i = 0; (i < (int)PC_MAX_DRIVES); (i++)) {
    if ((g_disks[i].fp)) {
      sgx->ra_close(g_disks[i].fp);
      g_disks[i].fp = NULL;
    }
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

static char g_epc_buf[4096];

static bool load_epc_file(const char *path, cfgpc_t *cfg) {
  uint32_t got = 0u;
  if ((sgx->read_file(path, g_epc_buf, (sizeof(g_epc_buf) - 1u), (&got)) !=
       0)) {
    printf("pcemu: cannot read %s\n", path);
    return false;
  }
  g_epc_buf[got] = '\0';
  char bdir[CFGPC_PATH_MAX];
  parent_dir_of(path, bdir, sizeof(bdir));
  return cfgpc_parse(cfg, g_epc_buf, bdir);
}

// ---- ネットワークドライブ（sgnano のネイティブドライブを DOS へ）----
typedef struct {
  netdrv98_dirent_t *out;
  uint32_t max_out;
  uint32_t count;
} pcemu_netlist_t;

typedef struct {
  char path[NETDRV98_PATH_MAX];
  sgx_file_t *fp;
  uint8_t *wbuf;
  uint32_t wcap;
  uint32_t size;
  bool dirty;
} pcemu_netfh_t;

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
  pcemu_netlist_t *nl = (pcemu_netlist_t *)user;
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
  pcemu_netlist_t nl;
  nl.out = out;
  nl.max_out = max_out;
  nl.count = 0u;
  (void)sgx->list(dir, sgx_net_list_cb, (&nl));
  return nl.count;
}

static bool sgx_net_flush_fh(pcemu_netfh_t *f) {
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

static bool sgx_net_ensure_wbuf(pcemu_netfh_t *f, uint32_t need) {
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
  pcemu_netfh_t *f = (pcemu_netfh_t *)calloc(1u, sizeof(*f));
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
  pcemu_netfh_t *f = (pcemu_netfh_t *)fh;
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
  pcemu_netfh_t *f = (pcemu_netfh_t *)fh;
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
  pcemu_netfh_t *f = (pcemu_netfh_t *)fh;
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
  pcemu_netfh_t *f = (pcemu_netfh_t *)(*fh_io);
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

static void *sgx_net_alloc(uint32_t sz) {
  return malloc((size_t)sz);
}


int sgx_main(const sgx_api_t *api, int argc, char **argv);

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
  (void)api;
  cfgpc_t cfg;
  cfgpc_init_default((&cfg));
  const char *main_arg = NULL;

  for (int i = 1; (i < argc); (i++)) {
    if (((strcmp(argv[i], "-a") == 0) && ((i + 1) < argc))) {
      (void)snprintf(cfg.fd[0], sizeof(cfg.fd[0]), "%s", argv[(++i)]);
    } else if (((strcmp(argv[i], "-c") == 0) && ((i + 1) < argc))) {
      (void)snprintf(cfg.hd[0], sizeof(cfg.hd[0]), "%s", argv[(++i)]);
    } else if (((strcmp(argv[i], "-fd1") == 0) && ((i + 1) < argc))) {
      (void)snprintf(cfg.fd[1], sizeof(cfg.fd[1]), "%s", argv[(++i)]);
    } else if (((strcmp(argv[i], "-hd1") == 0) && ((i + 1) < argc))) {
      (void)snprintf(cfg.hd[1], sizeof(cfg.hd[1]), "%s", argv[(++i)]);
    } else if (((strcmp(argv[i], "-ram") == 0) && ((i + 1) < argc))) {
      uint32_t kb = (uint32_t)strtoul(argv[(++i)], NULL, 10);
      if (((kb >= 1024u) && (kb <= 16384u))) {
        cfg.ram_kb = kb;
      }
    } else if (((strcmp(argv[i], "-cpu") == 0) && ((i + 1) < argc))) {
      const char *m = argv[(++i)];
      if ((strcmp(m, "486dx") == 0)) {
        cfg.cpu = CFGPC_CPU_486DX;
      } else if ((strcmp(m, "pentium") == 0)) {
        cfg.cpu = CFGPC_CPU_PENTIUM;
      } else if ((strcmp(m, "p6") == 0)) {
        cfg.cpu = CFGPC_CPU_P6;
      } else {
        cfg.cpu = CFGPC_CPU_486SX;
      }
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

  // 引数なし起動: ファームウェア共通ファイル選択画面を出す (SGX ABI 5.37)
  char chosen[CFGPC_PATH_MAX];
  chosen[0] = '\0';
  if ((((!main_arg) && (cfg.hd[0][0] == '\0')) && (cfg.fd[0][0] == '\0'))) {
    int rc = sgx->file_select(
        "PC/AT Machine Image / Config (.epc)", "A:/pcemu",
        ".epc,.img,.hdd,.vhd,.ima,.dsk,.bin", 0u, chosen, sizeof(chosen));
    if ((rc <= 0)) {
      return 0;
    }
    main_arg = chosen;
  }

  if (main_arg) {
    if (cfgpc_is_epc_path(main_arg)) {
      if ((!load_epc_file(main_arg, (&cfg)))) {
        return 1;
      }
    } else if (is_hdd_path(main_arg)) {
      (void)snprintf(cfg.hd[0], sizeof(cfg.hd[0]), "%s", main_arg);
    } else {
      int err = 0;
      sgx_file_t *probe = sgx->ra_open(main_arg, (&err));
      if ((!probe)) {
        printf("pcemu: cannot open %s (%d)\n", main_arg, err);
        return 1;
      }
      uint32_t sz = sgx->ra_size(probe);
      sgx->ra_close(probe);
      if ((sz > (2880u * 1024u))) {
        (void)snprintf(cfg.hd[0], sizeof(cfg.hd[0]), "%s", main_arg);
      } else {
        (void)snprintf(cfg.fd[0], sizeof(cfg.fd[0]), "%s", main_arg);
      }
    }
  }

  // FB を 1 ページに縮小し PSRAM の連続空きを増やす（最大 4MB+ RAM 対応）
  (void)sgx->set_mode((1u | SGX_MODE_CLOSE_PLANES));
  bool fb_shrunk = false;
  if ((sgx->fb_release() == 0)) {
    const int fb_pages = sgx->fb_acquire_ex(1u, (640u * 240u));
    if ((fb_pages > 0)) {
      fb_shrunk = true;
    } else {
      (void)sgx->fb_acquire(0u);
    }
  }
  sgx->text_clear(0x07u);
  g_cur_vga_mode = 0xFFu;
  g_fb_shadow = NULL;
  g_fb_shadow_valid = false;

  int ret_code = 1;
  uint32_t ram_sz = ((cfg.ram_kb * 1024u));
  uint32_t sh_sz = PCEMU_ARENA_ALIGN((PCEMU_CLUT4_WORDS * sizeof(uint32_t)));
  uint32_t total_psram =
      (((PCEMU_ARENA_ALIGN(ram_sz) + PCEMU_ARENA_ALIGN(VGA_VRAM_SIZE)) +
        sh_sz));
  uint8_t *arena = (uint8_t *)sgx->psram_alloc(total_psram, 64u);
  if ((arena == NULL)) {
    printf("pcemu: out of PSRAM (%lu B)\n", (unsigned long)total_psram);
    goto cleanup;
  }
  memset(arena, 0, total_psram);
  uint8_t *ram = arena;
  uint8_t *vram = ((arena + PCEMU_ARENA_ALIGN(ram_sz)));
  g_fb_shadow = (uint32_t *)((void *)(vram + PCEMU_ARENA_ALIGN(VGA_VRAM_SIZE)));

  pc_init((&g_pc), ram, ram_sz, vram);
  {
    uint32_t model = CPU386_MODEL_486SX;
    if ((cfg.cpu == CFGPC_CPU_486DX)) {
      model = CPU386_MODEL_486DX;
    } else if ((cfg.cpu == CFGPC_CPU_PENTIUM)) {
      model = CPU386_MODEL_PENTIUM;
    } else if ((cfg.cpu == CFGPC_CPU_P6)) {
      model = CPU386_MODEL_P6;
    }
    pc_set_cpu_model((&g_pc), model);
  }
  if ((cfg.fd[0][0] != '\0')) {
    (void)open_disk_image(0, cfg.fd[0]);
  }
  if ((cfg.fd[1][0] != '\0')) {
    (void)open_disk_image(1, cfg.fd[1]);
  }
  if ((cfg.hd[0][0] != '\0')) {
    (void)open_disk_image(2, cfg.hd[0]);
  }
  if ((cfg.hd[1][0] != '\0')) {
    (void)open_disk_image(3, cfg.hd[1]);
  }

  bool any = false;
  for (int i = 0; (i < (int)PC_MAX_DRIVES); (i++)) {
    if (g_disks[i].fp) {
      uint8_t bios_drv =
          (((i == 0) ? 0x00u
                     : ((i == 1) ? 0x01u : ((i == 2) ? 0x80u : 0x81u))));
      pc_attach_drive((&g_pc), bios_drv, g_disks[i].sectors,
                      (!g_disks[i].writable), sgx_disk_rd,
                      (g_disks[i].writable ? sgx_disk_wr : NULL),
                      (&g_disks[i]));
      any = true;
    }
  }
  if ((!any)) {
    printf("pcemu: no disk mounted\n");
    goto cleanup;
  }

  // ネットワークドライブ（sgnano のネイティブドライブを DOS のドライブへ）
  static netdrv98_t g_net;
  bool net_active = false;
  if (((cfg.net_drive != '\0') && (cfg.net_root[0] != '\0'))) {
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
    netdrv98_init((&g_net), cfg.net_drive, cfg.net_root, (&vfs), sgx_net_alloc,
                  free);
    netdrv98_attach((&g_net), (&g_pc));
    net_active = true;
    printf("pcemu: net drive %c: = %s\n", cfg.net_drive, cfg.net_root);
  }

  uint8_t boot_drv = 0x00u;
  if ((cfg.boot == CFGPC_BOOT_FD0)) {
    boot_drv = 0x00u;
  } else if ((cfg.boot == CFGPC_BOOT_HD0)) {
    boot_drv = 0x80u;
  } else {
    boot_drv = ((g_disks[0].fp ? 0x00u : 0x80u));
  }
  pc_reset((&g_pc), boot_drv);

  bool running = true;
  uint32_t last_fc = sgx->frame_count();
  uint8_t pending_break = 0u;
  uint8_t pending_shift_up = 0u;
#ifdef PCEMU_DEBUG
  uint64_t total_cycles = 0u;
  uint32_t stat_ms = sgx->ms();
  uint64_t stat_cycles = 0u;
#endif
  while (running) {
    if (sgx->stop_requested()) {
      break;
    }
    uint32_t did = pc_run((&g_pc), 40000u);
#ifdef PCEMU_DEBUG
    total_cycles += (((did != 0u) ? did : 40000u));
#else
    (void)did;
#endif
    // sgnano のシステムカーソル（sgx->mouse）を INT 33h マウスへ繋ぐ
    if (sgx->mouse) {
      sgx_mouse_t ms;
      sgx->mouse((&ms));
      if (ms.connected) {
        if ((!g_mouse_inited)) {
          g_mouse_prev_x = ms.x;
          g_mouse_prev_y = ms.y;
          g_mouse_inited = true;
        }
        int32_t mdx = ((ms.x - g_mouse_prev_x));
        int32_t mdy = ((ms.y - g_mouse_prev_y));
        g_mouse_prev_x = ms.x;
        g_mouse_prev_y = ms.y;
        pc_mouse_update((&g_pc), mdx, mdy, ms.buttons);
        // システムカーソルをゲストのカーソル位置へ重ねる
        if (sgx->mouse_warp) {
          (void)sgx->mouse_warp(g_pc.mouse_x, g_pc.mouse_y);
        }
      }
    }
#ifdef PCEMU_DEBUG
    uint32_t now_ms = sgx->ms();
    if (((now_ms - stat_ms) >= 30000u)) {
      // 実機の速さの目安（30 秒ごと、1 秒あたりの命令サイクル数）
      printf("pcemu: %lu cycles/s, mode %02X, i33=%lu acmd=%lu ard=%lu "
             "apkt=%lu i33v=%04X:%04X c2=%lu kc=%lu ms=%u aux=%u "
             "cs:eip=%04X:%08lX vga=%08lX i1=%lu i12=%lu kcmd=%lu "
             "krd=%lu cfg=%02X set=%u led=%u halt=%u\n",
             (unsigned long)(((total_cycles - stat_cycles) * 1000u) /
                             (now_ms - stat_ms)),
             (unsigned)g_pc.vga.mode, (unsigned long)g_pc.stat_int33,
             (unsigned long)g_pc.stat_aux_cmd,
             (unsigned long)g_pc.stat_aux_rd,
             (unsigned long)g_pc.stat_aux_pkt,
             (unsigned)(((uint16_t)g_pc.ram[0xCD] << 8) |
                        (uint16_t)g_pc.ram[0xCC]),
             (unsigned)(((uint16_t)g_pc.ram[0xCF] << 8) |
                        (uint16_t)g_pc.ram[0xCE]),
             (unsigned long)g_pc.stat_c2,
             (unsigned long)g_pc.stat_8042_cmd,
             (unsigned)g_pc.mouse_stream,
             (unsigned)g_pc.kbd_aux_enabled,
             (unsigned)g_pc.cpu.sregs[CPU386_CS],
             (unsigned long)g_pc.cpu.eip,
             (unsigned long)vga_hash(),
             (unsigned long)g_pc.stat_irq[1],
             (unsigned long)g_pc.stat_irq[12],
             (unsigned long)g_pc.stat_kbd_cmd,
             (unsigned long)g_pc.stat_kbd_rd,
             (unsigned)g_pc.kbd_config, (unsigned)g_pc.kbd_scancode_set,
             (unsigned)g_pc.kbd_leds, (unsigned)g_pc.cpu.halted);
      stat_ms = now_ms;
      stat_cycles = total_cycles;
    }
#endif
    uint32_t fc = sgx->frame_count();
    if ((fc != last_fc)) {
      last_fc = fc;
      render_vga((&g_pc));
      if ((pending_break != 0u)) {
        key_out_push(pending_break, 0u);
        pending_break = 0u;
      }
      if ((pending_shift_up != 0u)) {
        key_out_push(0xAAu, 0u);
        pending_shift_up = 0u;
      }
      int k;
      while (((k = sgx->key(false)) >= 0)) {
        k &= 0xFFFF;                // SGX_KEY_UART (0x10000) を外す
        if ((k == SGX_KEY_F(12))) { // F12 で終了
          running = false;
          break;
        }
#ifdef PCEMU_DEBUG
        if ((k == SGX_KEY_F(11))) { // F11 で低 1MB と文字の画面を A:/pcemu へ
          if ((sgx->create_file("A:/pcemu/ram1m.bin", 0x100000u) == 0)) {
            int derr = 0;
            sgx_file_t *df = sgx->ra_open("A:/pcemu/ram1m.bin", (&derr));
            if (df) {
              uint32_t o = 0u;
              while ((o < 0x100000u)) {
                (void)sgx->ra_write(df, o, (&g_pc.ram[o]), 65536u);
                o = ((o + 65536u));
              }
              sgx->ra_close(df);
              printf("pcemu: ram1m.bin written\n");
            }
          }
          // 文字の画面（80x25）も screen.txt へ
          if ((sgx->create_file("A:/pcemu/screen.txt", 2048u) == 0)) {
            int serr = 0;
            sgx_file_t *sf = sgx->ra_open("A:/pcemu/screen.txt", (&serr));
            if (sf) {
              uint8_t scr[2048];
              memset(scr, 0, sizeof scr);
              unsigned o = 0u;
              for (uint8_t row = 0u; ((row < 25u) && (o < 2000u));
                   (row++)) {
                for (uint8_t col = 0u; (col < 80u); (col++)) {
                  uint8_t ch = 0u;
                  uint8_t at = 0u;
                  vga_text_get_cell((&g_pc.vga), g_pc.vga.active_page, col,
                                    row, (&ch), (&at));
                  scr[o] =
                      ((uint8_t)((((ch >= 0x20u) && (ch < 0x7Fu)) ? ch : ' ')));
                  o = ((o + 1u));
                }
                scr[o] = '\n';
                o = ((o + 1u));
              }
              (void)sgx->ra_write(sf, 0u, scr, 2048u);
              sgx->ra_close(sf);
              printf("pcemu: screen.txt written\n");
            }
          }
          // VGA の VRAM と DAC も残す（先頭 1KB は見出し）
          if ((sgx->create_file("A:/pcemu/vga.bin", (1024u + 262144u)) == 0)) {
            int verr = 0;
            sgx_file_t *vf = sgx->ra_open("A:/pcemu/vga.bin", (&verr));
            if (vf) {
              uint8_t hdr[1024];
              memset(hdr, 0, sizeof hdr);
              hdr[0] = g_pc.vga.mode;
              hdr[1] = g_pc.vga.active_page;
              memcpy((&hdr[4]), g_pc.vga.dac, 768u);
              (void)sgx->ra_write(vf, 0u, hdr, 1024u);
              uint32_t o = 0u;
              while ((o < 262144u)) {
                (void)sgx->ra_write(vf, (1024u + o), (&g_pc.vga.vram[o]),
                                    65536u);
                o = ((o + 65536u));
              }
              sgx->ra_close(vf);
              printf("pcemu: vga.bin written\n");
            }
          }
        }
#endif
        uint8_t sc = 0u;
        uint8_t asc = 0u;
        if (((k >= 0x01) && (k <= 0x7F))) {
          sc = ascii_to_scancode(k);
          asc = (uint8_t)k;
        } else if ((k == SGX_KEY_UP)) {
          sc = 0x48u;
        } else if ((k == SGX_KEY_DOWN)) {
          sc = 0x50u;
        } else if ((k == SGX_KEY_LEFT)) {
          sc = 0x4Bu;
        } else if ((k == SGX_KEY_RIGHT)) {
          sc = 0x4Du;
        } else if (((k >= SGX_KEY_F(1)) && (k <= SGX_KEY_F(10)))) {
          sc = (uint8_t)(0x3Bu + (k - SGX_KEY_F(1)));
        }
        if ((sc != 0u)) {
          if ((pending_break != 0u)) {
            key_out_push(pending_break, 0u);
          }
          if (((asc == ':') || ((asc >= 'A') && (asc <= 'Z')))) {
            key_out_push(0x2Au, 0u); // 左 Shift を押す
            pending_shift_up = 1u;
          }
          key_out_push(sc, asc);
          pending_break = ((uint8_t)(sc | 0x80u));
        }
      }
      // キーが出力に無ければ 1 つだけ渡す（aux が詰まっていてもキーは先に出す）
      if (((g_pc.kbd_out_kind != 1u) && (!g_pc.kbd_out_valid))) {
        uint16_t kv = 0u;
        if (key_out_pop((&kv))) {
          pc_push_key((&g_pc), ((uint8_t)(kv >> 8)),
                      ((uint8_t)(kv & 0xFFu)));
        }
      }
      if ((!running)) {
        break;
      }
    } else if (g_pc.cpu.halted) {
      sgx->wait_frames(1u);
    }
  }
  ret_code = 0;

  if (net_active) {
    netdrv98_shutdown((&g_net));
  }
cleanup:
  (void)sgx->set_mode((1u | SGX_MODE_CLOSE_PLANES));
  close_all_disks();
  g_fb_shadow = NULL;
  g_fb_shadow_valid = false;
  if (arena) {
    sgx->psram_free(arena);
  }
  if (fb_shrunk) {
    (void)sgx->fb_release();
    (void)sgx->fb_acquire(0u);
  }
  return ret_code;
}
