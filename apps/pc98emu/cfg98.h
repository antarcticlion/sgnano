// PC-9801SX エミュレータ設定ファイル (.e98) パーサ（2026-12-06）。
// ドライブ（fd0/fd1/hd0/hd1）・ネットワークドライブ（net_drive/net_root）・
// 音源（86/26k）・RAM 容量・マウス・起動ドライブを構成する。
#ifndef SGNANO_PC98EMU_CFG98_H
#define SGNANO_PC98EMU_CFG98_H

#include <stdbool.h>
#include <stdint.h>

#define CFG98_PATH_MAX 260u

typedef enum {
  CFG98_BOOT_AUTO = 0,
  CFG98_BOOT_FD0 = 1,
  CFG98_BOOT_HD0 = 2,
} cfg98_boot_t;

typedef struct {
  bool is_opna;       // true=86(YM2608B), false=26k(YM2203)
  uint32_t ram_kb;    // 640..4096 (既定 1536)
  cfg98_boot_t boot;  // auto / fd0 / hd0
  bool mouse_enabled; // 既定 true
  char fd[2][CFG98_PATH_MAX];
  char hd[2][CFG98_PATH_MAX];
  char net_drive; // 'D'..'Z' (0 = 無効)
  char net_root[CFG98_PATH_MAX];
} cfg98_t;

void cfg98_init_default(cfg98_t *cfg);
bool cfg98_is_e98_path(const char *path);
bool cfg98_parse(cfg98_t *cfg, const char *text, const char *base_dir);

#endif
