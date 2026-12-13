// PC-9801SX エミュレータ設定ファイル (.e98) パーサ（2026-12-06）。
#include "cfg98.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char to_low(char c) {
  if (((c >= 'A') && (c <= 'Z'))) {
    return (char)(c + ('a' - 'A'));
  }
  return c;
}

static bool eq_ci(const char *a, const char *b) {
  while (((*a) && (*b))) {
    if ((to_low((*a)) != to_low((*b)))) {
      return false;
    }
    a++;
    b++;
  }
  return (((*a) == (*b)));
}

static bool is_ws(char c) {
  return (((((c == ' ') || (c == '\t')) || (c == '\r')) || (c == '\n')));
}

static void resolve_path(char *out, size_t out_sz, const char *base_dir,
                         const char *val) {
  if (((!val) || (val[0] == '\0'))) {
    out[0] = '\0';
    return;
  }
  if (((val[1] == ':') || (val[0] == '/'))) {
    (void)snprintf(out, out_sz, "%s", val);
    return;
  }
  if ((base_dir && (base_dir[0] != '\0'))) {
    size_t blen = strlen(base_dir);
    if ((base_dir[(blen - 1u)] == '/')) {
      (void)snprintf(out, out_sz, "%s%s", base_dir, val);
    } else {
      (void)snprintf(out, out_sz, "%s/%s", base_dir, val);
    }
  } else {
    (void)snprintf(out, out_sz, "%s", val);
  }
}

void cfg98_init_default(cfg98_t *cfg) {
  memset(cfg, 0, sizeof(*cfg));
  cfg->is_opna = true;
  cfg->ram_kb = 1536u;
  cfg->boot = CFG98_BOOT_AUTO;
  cfg->mouse_enabled = true;
}

bool cfg98_is_e98_path(const char *path) {
  if ((!path)) {
    return false;
  }
  size_t n = strlen(path);
  if ((n < 4u)) {
    return false;
  }
  return eq_ci(((path + n) - 4u), ".e98");
}

bool cfg98_parse(cfg98_t *cfg, const char *text, const char *base_dir) {
  if (((!cfg) || (!text))) {
    return false;
  }
  const char *p = text;
  while ((*p)) {
    const char *line = p;
    const char *nl = strchr(p, '\n');
    size_t len = ((nl ? (size_t)(nl - line) : strlen(line)));
    p = ((nl ? (nl + 1) : (line + len)));

    // 前後空白とコメント (# / ;) を除去
    size_t s = 0u;
    while (((s < len) && is_ws(line[s]))) {
      s++;
    }
    if (((s >= len) || (((line[s] == '#') || (line[s] == ';')) ||
                        (line[s] == '[')))) {
      continue;
    }
    size_t e = len;
    for (size_t i = s; (i < len); (i++)) {
      if (((line[i] == '#') || (line[i] == ';'))) {
        e = i;
        break;
      }
    }
    while (((e > s) && is_ws(line[(e - 1u)]))) {
      e--;
    }
    const char *eq = memchr((line + s), '=', (e - s));
    if ((!eq)) {
      continue;
    }
    size_t ke = (size_t)(eq - line);
    while (((ke > s) && is_ws(line[(ke - 1u)]))) {
      ke--;
    }
    size_t vs = (((size_t)(eq - line) + 1u));
    while (((vs < e) && is_ws(line[vs]))) {
      vs++;
    }
    if (((ke <= s) || ((ke - s) >= 32u))) {
      continue;
    }
    char key[32];
    memcpy(key, (line + s), (ke - s));
    key[(ke - s)] = '\0';

    char val[CFG98_PATH_MAX];
    size_t vlen = ((e - vs));
    if ((vlen >= sizeof(val))) {
      vlen = ((sizeof(val) - 1u));
    }
    memcpy(val, (line + vs), vlen);
    val[vlen] = '\0';

    if ((eq_ci(key, "sound") || eq_ci(key, "audio"))) {
      if ((eq_ci(val, "26k") || eq_ci(val, "opn"))) {
        cfg->is_opna = false;
      } else {
        cfg->is_opna = true;
      }
    } else if ((eq_ci(key, "ram_kb") || eq_ci(key, "ram"))) {
      uint32_t kb = (uint32_t)strtoul(val, NULL, 10);
      if ((kb < 640u)) {
        kb = 640u;
      } else if ((kb > 4096u)) {
        kb = 4096u;
      }
      cfg->ram_kb = kb;
    } else if (eq_ci(key, "boot")) {
      if (eq_ci(val, "fd0")) {
        cfg->boot = CFG98_BOOT_FD0;
      } else if (eq_ci(val, "hd0")) {
        cfg->boot = CFG98_BOOT_HD0;
      } else {
        cfg->boot = CFG98_BOOT_AUTO;
      }
    } else if (eq_ci(key, "mouse")) {
      cfg->mouse_enabled =
          ((((!eq_ci(val, "off")) && (!eq_ci(val, "0"))) &&
            (!eq_ci(val, "false"))));
    } else if (eq_ci(key, "fd0")) {
      resolve_path(cfg->fd[0], sizeof(cfg->fd[0]), base_dir, val);
    } else if (eq_ci(key, "fd1")) {
      resolve_path(cfg->fd[1], sizeof(cfg->fd[1]), base_dir, val);
    } else if (eq_ci(key, "hd0")) {
      resolve_path(cfg->hd[0], sizeof(cfg->hd[0]), base_dir, val);
    } else if (eq_ci(key, "hd1")) {
      resolve_path(cfg->hd[1], sizeof(cfg->hd[1]), base_dir, val);
    } else if (eq_ci(key, "net_drive")) {
      char c = val[0];
      if (((c >= 'a') && (c <= 'z'))) {
        c = (char)(c - ('a' - 'A'));
      }
      if (((c >= 'D') && (c <= 'Z'))) {
        cfg->net_drive = c;
      } else {
        cfg->net_drive = '\0';
      }
    } else if (eq_ci(key, "net_root")) {
      resolve_path(cfg->net_root, sizeof(cfg->net_root), base_dir, val);
    }
  }
  return true;
}
