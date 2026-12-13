// SGX 共通ファイル選択ダイアログ（ABI 5.37、2026-12-06）。
// 任意の SGX プログラムから引数なし起動時などにファイルを選ばせるための
// ファームウェア共通 UI 部品。テキスト面（モード 1）でドライブ切替・
// フォルダ移動・拡張子フィルタ・サイズ表示・ページ送りを提供する。
#include "sgx_file_select.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FSEL_MAX_ENTRIES 256u
#define FSEL_NAME_MAX 96u
#define FSEL_PATH_MAX 260u

typedef struct {
  char name[FSEL_NAME_MAX];
  uint32_t size;
  bool is_dir;
  bool is_parent;
} fsel_ent_t;

typedef struct {
  fsel_ent_t *ents;
  uint32_t count;
  const char *exts;
  bool filter_on;
} fsel_collect_t;

static char ascii_lower(char c) {
  if (((c >= 'A') && (c <= 'Z'))) {
    return (char)(c + ('a' - 'A'));
  }
  return c;
}

static int str_icmp(const char *a, const char *b) {
  while (((*a) && (*b))) {
    char ca = ascii_lower((*a));
    char cb = ascii_lower((*b));
    if ((ca != cb)) {
      return (((int)(unsigned char)ca - (int)(unsigned char)cb));
    }
    a++;
    b++;
  }
  return (((int)(unsigned char)ascii_lower((*a)) -
           (int)(unsigned char)ascii_lower((*b))));
}

// カンマまたはセミコロン区切りの拡張子リストに一致するか判定する
static bool ext_matches(const char *name, const char *exts) {
  if (((!exts) || (exts[0] == '\0'))) {
    return true;
  }
  size_t nlen = strlen(name);
  const char *p = exts;
  while ((*p)) {
    while (((((*p) == ',') || ((*p) == ';')) || ((*p) == ' '))) {
      p++;
    }
    if (((*p) == '\0')) {
      break;
    }
    const char *q = p;
    while ((((((*q) != '\0') && ((*q) != ',')) && ((*q) != ';')) &&
            ((*q) != ' '))) {
      q++;
    }
    size_t elen = (size_t)(q - p);
    if (((elen > 0u) && (nlen >= elen))) {
      const char *tail = (((name + nlen) - elen));
      bool eq = true;
      for (size_t i = 0u; (i < elen); (i++)) {
        if ((ascii_lower(tail[i]) != ascii_lower(p[i]))) {
          eq = false;
          break;
        }
      }
      if (eq) {
        return true;
      }
    }
    p = q;
  }
  return false;
}

static void collect_cb(const sgx_dirent_t *d, void *user) {
  fsel_collect_t *c = (fsel_collect_t *)user;
  if ((((!d) || (!d->name)) || (c->count >= FSEL_MAX_ENTRIES))) {
    return;
  }
  if (((strcmp(d->name, ".") == 0) || (strcmp(d->name, "..") == 0))) {
    return;
  }
  if ((((!d->is_dir) && c->filter_on) && (!ext_matches(d->name, c->exts)))) {
    return;
  }
  fsel_ent_t *e = (&c->ents[c->count]);
  memset(e, 0, sizeof(*e));
  (void)snprintf(e->name, sizeof(e->name), "%s", d->name);
  e->size = d->size;
  e->is_dir = d->is_dir;
  e->is_parent = false;
  c->count++;
}

static int ent_cmp(const void *va, const void *vb) {
  const fsel_ent_t *a = (const fsel_ent_t *)va;
  const fsel_ent_t *b = (const fsel_ent_t *)vb;
  if ((a->is_parent != b->is_parent)) {
    return ((a->is_parent ? -1 : 1));
  }
  if ((a->is_dir != b->is_dir)) {
    return ((a->is_dir ? -1 : 1));
  }
  return str_icmp(a->name, b->name);
}

static bool is_root_dir(const char *dir) {
  if (((!dir) || (dir[0] == '\0'))) {
    return true;
  }
  if (((dir[1] == ':') && ((dir[2] == '\0') || ((dir[2] == '/') &&
                                                 (dir[3] == '\0'))))) {
    return true;
  }
  return false;
}

static void normalize_dir(char *dir) {
  size_t n = strlen(dir);
  while (((n > 3u) && (dir[(n - 1u)] == '/'))) {
    dir[(n - 1u)] = '\0';
    n--;
  }
  if (((n == 2u) && (dir[1] == ':'))) {
    dir[2] = '/';
    dir[3] = '\0';
  }
}

static void go_parent_dir(char *dir) {
  normalize_dir(dir);
  if (is_root_dir(dir)) {
    return;
  }
  char *slash = strrchr(dir, '/');
  if ((!slash)) {
    return;
  }
  if ((slash == (dir + 2))) {
    dir[3] = '\0';
  } else {
    (*slash) = '\0';
  }
}

static void join_path(char *dst, size_t dst_sz, const char *dir,
                      const char *name) {
  size_t pos = 0u;
  size_t k = 0u;
  while (((dir[k] != '\0') && ((pos + 1u) < dst_sz))) {
    dst[pos] = dir[k];
    pos++;
    k++;
  }
  if ((((pos > 0u) && (dst[(pos - 1u)] != '/')) && ((pos + 1u) < dst_sz))) {
    dst[pos] = '/';
    pos++;
  }
  k = 0u;
  while (((name[k] != '\0') && ((pos + 1u) < dst_sz))) {
    dst[pos] = name[k];
    pos++;
    k++;
  }
  dst[pos] = '\0';
}

static void fmt_size(char *buf, size_t sz, uint32_t bytes) {
  if ((bytes >= (1024u * 1024u))) {
    uint32_t mb10 = (uint32_t)(((uint64_t)bytes * 10u) / (1024u * 1024u));
    (void)snprintf(buf, sz, "%lu.%lu MB", (unsigned long)(mb10 / 10u),
                   (unsigned long)(mb10 % 10u));
  } else if ((bytes >= 1024u)) {
    (void)snprintf(buf, sz, "%lu KB", (unsigned long)((bytes + 512u) / 1024u));
  } else {
    (void)snprintf(buf, sz, "%lu B", (unsigned long)bytes);
  }
}

static uint32_t load_dir(const sgx_api_t *api, const char *dir,
                         fsel_ent_t *ents, const char *exts, bool filter_on) {
  fsel_collect_t c;
  c.ents = ents;
  c.count = 0u;
  c.exts = exts;
  c.filter_on = filter_on;
  if ((!is_root_dir(dir))) {
    fsel_ent_t *p = (&ents[0]);
    memset(p, 0, sizeof(*p));
    (void)snprintf(p->name, sizeof(p->name), "..");
    p->is_dir = true;
    p->is_parent = true;
    c.count = 1u;
  }
  (void)api->list(dir, collect_cb, (&c));
  if ((c.count > 1u)) {
    qsort(ents, c.count, sizeof(fsel_ent_t), ent_cmp);
  }
  return c.count;
}

static void put_padded(const sgx_api_t *api, unsigned row, const char *text,
                       unsigned cols, uint32_t attr) {
  char line[160];
  size_t len = strlen(text);
  if ((cols >= sizeof(line))) {
    cols = (((unsigned)sizeof(line) - 1u));
  }
  if ((len > cols)) {
    len = cols;
  }
  memcpy(line, text, len);
  for (size_t i = len; (i < cols); (i++)) {
    line[i] = ' ';
  }
  line[cols] = '\0';
  (void)api->text_puts(0u, row, line, attr);
}

static void draw_picker(const sgx_api_t *api, const char *title,
                        const char *dir, const sgx_drive_t *drvs,
                        unsigned ndrv, const char *exts, bool filter_on,
                        const fsel_ent_t *ents, uint32_t count, uint32_t sel,
                        uint32_t top, unsigned cols, unsigned vis_rows) {
  uint32_t a_hdr = (((SGX_T_FG(7u) | SGX_T_BG(1u)) | SGX_T_BOLD));
  uint32_t a_bar = ((SGX_T_FG(6u) | SGX_T_BG(0u)));
  uint32_t a_dir = ((SGX_T_FG(5u) | SGX_T_BG(0u)));
  uint32_t a_fil = ((SGX_T_FG(7u) | SGX_T_BG(0u)));
  uint32_t a_sel = (((SGX_T_FG(0u) | SGX_T_BG(5u)) | SGX_T_BOLD));
  uint32_t a_sep = ((SGX_T_FG(4u) | SGX_T_BG(0u)));

  char line[160];
  (void)snprintf(line, sizeof(line), " %s  [%s]",
                 (title ? title : "Select file"), dir);
  put_padded(api, 0u, line, cols, a_hdr);

  // ドライブ一覧 + フィルタ表示
  char dline[160];
  size_t pos = 0u;
  pos += (size_t)snprintf((dline + pos), (sizeof(dline) - pos), " Drives:");
  char cur_drv = ((((dir[0] >= 'a') && (dir[0] <= 'z'))
                       ? (char)(dir[0] - ('a' - 'A'))
                       : dir[0]));
  for (unsigned i = 0u; (i < ndrv); (i++)) {
    if ((!drvs[i].ready)) {
      continue;
    }
    if ((pos < (sizeof(dline) - 8u))) {
      if ((drvs[i].letter == cur_drv)) {
        pos += (size_t)snprintf((dline + pos), (sizeof(dline) - pos),
                                " [%c:]", drvs[i].letter);
      } else {
        pos += (size_t)snprintf((dline + pos), (sizeof(dline) - pos),
                                " %c:", drvs[i].letter);
      }
    }
  }
  const char *fstr =
      ((((filter_on && exts) && (exts[0] != '\0')) ? exts : "ALL"));
  if ((pos < (sizeof(dline) - 16u))) {
    (void)snprintf((dline + pos), (sizeof(dline) - pos), "   Filter: %s",
                   fstr);
  }
  put_padded(api, 1u, dline, cols, a_bar);

  for (unsigned r = 0u; (r < vis_rows); (r++)) {
    uint32_t idx = ((top + r));
    if ((idx >= count)) {
      put_padded(api, (2u + r), "", cols, a_fil);
      continue;
    }
    const fsel_ent_t *e = (&ents[idx]);
    char sbuf[16];
    if (e->is_dir) {
      (void)snprintf(sbuf, sizeof(sbuf), "<DIR>");
    } else {
      fmt_size(sbuf, sizeof(sbuf), e->size);
    }
    (void)snprintf(line, sizeof(line), " %c %-58.58s %12s",
                   ((idx == sel) ? '>' : ' '), e->name, sbuf);
    uint32_t at = (((idx == sel) ? a_sel : (e->is_dir ? a_dir : a_fil)));
    put_padded(api, (2u + r), line, cols, at);
  }

  if ((count == 0u)) {
    (void)snprintf(line, sizeof(line), " (empty)");
  } else {
    (void)snprintf(line, sizeof(line), " Item %lu / %lu",
                   (unsigned long)(sel + 1u), (unsigned long)count);
  }
  put_padded(api, (2u + vis_rows), line, cols, a_sep);
  put_padded(
      api, (3u + vis_rows),
      " Up/Dn:Move  Enter:Open/Select  BS:Parent  Tab:Drive  A:All  ESC:Cancel",
      cols, a_hdr);
}

int sgx_file_select_run(const sgx_api_t *api, const char *title,
                        const char *start_dir, const char *exts, uint32_t flags,
                        char *out_path, uint32_t out_size,
                        void *(*alloc_fn)(uint32_t bytes),
                        void (*free_fn)(void *ptr)) {
  (void)flags;
  if (((((!api) || (!out_path)) || (out_size < 8u)) || (!alloc_fn))) {
    return -SGX_EINVAL;
  }
  fsel_ent_t *ents =
      (fsel_ent_t *)alloc_fn((uint32_t)(FSEL_MAX_ENTRIES * sizeof(fsel_ent_t)));
  if ((!ents)) {
    return -SGX_ENOMEM;
  }

  (void)api->set_mode((SGX_MODE_TEXT | SGX_MODE_CLOSE_PLANES));
  if (api->set_text_visible) {
    api->set_text_visible(true);
  }
  api->text_clear(0x07u);

  sgx_drive_t drvs[26];
  unsigned ndrv = api->drives(drvs, 26u);

  char dir[FSEL_PATH_MAX];
  dir[0] = '\0';
  if ((start_dir && (start_dir[0] != '\0'))) {
    (void)snprintf(dir, sizeof(dir), "%s", start_dir);
    normalize_dir(dir);
    bool is_d = false;
    sgx_stat_t st;
    if (((api->stat(dir, (&st)) == 0) && st.is_dir)) {
      is_d = true;
    }
    if ((!is_d)) {
      dir[0] = '\0';
    }
  }
  if ((dir[0] == '\0')) {
    for (unsigned i = 0u; (i < ndrv); (i++)) {
      if (drvs[i].ready) {
        (void)snprintf(dir, sizeof(dir), "%c:/", drvs[i].letter);
        break;
      }
    }
  }
  if ((dir[0] == '\0')) {
    (void)snprintf(dir, sizeof(dir), "S:/");
  }

  unsigned cols = api->text_cols();
  unsigned rows = api->text_rows();
  if ((cols < 40u)) {
    cols = 80u;
  }
  if ((rows < 10u)) {
    rows = 25u;
  }
  unsigned vis_rows = (((rows > 5u) ? (rows - 4u) : 6u));

  bool filter_on = ((exts && (exts[0] != '\0')));
  uint32_t count = load_dir(api, dir, ents, exts, filter_on);
  uint32_t sel = 0u;
  uint32_t top = 0u;
  int ret = 0;

  for (;;) {
    if ((count == 0u)) {
      sel = 0u;
      top = 0u;
    } else {
      if ((sel >= count)) {
        sel = ((count - 1u));
      }
      if ((sel < top)) {
        top = sel;
      } else if ((sel >= (top + vis_rows))) {
        top = (((sel - vis_rows) + 1u));
      }
    }
    draw_picker(api, title, dir, drvs, ndrv, exts, filter_on, ents, count, sel,
                top, cols, vis_rows);

    int k = api->key(true);
    if (((k < 0) || api->stop_requested())) {
      ret = 0;
      break;
    }
    k &= 0xFFFF;
    if ((k == SGX_KEY_ESC)) {
      ret = 0;
      break;
    }
    if ((k == SGX_KEY_UP)) {
      if ((sel > 0u)) {
        sel--;
      }
    } else if ((k == SGX_KEY_DOWN)) {
      if (((sel + 1u) < count)) {
        sel++;
      }
    } else if ((k == SGX_KEY_PGUP)) {
      sel = (((sel > vis_rows) ? (sel - vis_rows) : 0u));
    } else if ((k == SGX_KEY_PGDN)) {
      if ((count > 0u)) {
        sel =
            ((((sel + vis_rows) < count) ? (sel + vis_rows) : (count - 1u)));
      }
    } else if ((k == SGX_KEY_HOME)) {
      sel = 0u;
    } else if ((k == SGX_KEY_END)) {
      if ((count > 0u)) {
        sel = ((count - 1u));
      }
    } else if (((k == SGX_KEY_BS) || (k == SGX_KEY_LEFT))) {
      go_parent_dir(dir);
      count = load_dir(api, dir, ents, exts, filter_on);
      sel = 0u;
      top = 0u;
    } else if (((k == SGX_KEY_TAB) && (ndrv > 0u))) {
      // 次の利用可能ドライブへ切替
      char cur_d = ((((dir[0] >= 'a') && (dir[0] <= 'z'))
                         ? (char)(dir[0] - ('a' - 'A'))
                         : dir[0]));
      int cur_i = -1;
      for (unsigned i = 0u; (i < ndrv); (i++)) {
        if ((drvs[i].ready && (drvs[i].letter == cur_d))) {
          cur_i = (int)i;
          break;
        }
      }
      for (unsigned step = 1u; (step <= ndrv); (step++)) {
        unsigned ni = (((unsigned)(cur_i + (int)step) % ndrv));
        if (drvs[ni].ready) {
          (void)snprintf(dir, sizeof(dir), "%c:/", drvs[ni].letter);
          count = load_dir(api, dir, ents, exts, filter_on);
          sel = 0u;
          top = 0u;
          break;
        }
      }
    } else if (((k == 'a') || (k == 'A'))) {
      if ((exts && (exts[0] != '\0'))) {
        filter_on = (!filter_on);
        count = load_dir(api, dir, ents, exts, filter_on);
        sel = 0u;
        top = 0u;
      }
    } else if ((((k == SGX_KEY_ENTER) || (k == '\n')) ||
                (k == SGX_KEY_RIGHT))) {
      if ((count == 0u)) {
        continue;
      }
      const fsel_ent_t *e = (&ents[sel]);
      if (e->is_parent) {
        go_parent_dir(dir);
        count = load_dir(api, dir, ents, exts, filter_on);
        sel = 0u;
        top = 0u;
      } else if (e->is_dir) {
        char next[FSEL_PATH_MAX];
        join_path(next, sizeof(next), dir, e->name);
        (void)snprintf(dir, sizeof(dir), "%s", next);
        normalize_dir(dir);
        count = load_dir(api, dir, ents, exts, filter_on);
        sel = 0u;
        top = 0u;
      } else if ((k != SGX_KEY_RIGHT)) {
        join_path(out_path, out_size, dir, e->name);
        ret = 1;
        break;
      }
    }
  }

  if (free_fn) {
    free_fn(ents);
  }
  return ret;
}
