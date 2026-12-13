// IBM PC/AT（486SX）エミュレータ設定ファイル (.epc) パーサ（2026-12-06）。
// ドライブ（fd0/fd1/hd0/hd1）・ネットワークドライブ（net_drive/net_root）・
// RAM 容量・起動ドライブを構成する。書式は 98 エミュレータの .e98 と同じ。
#ifndef SGNANO_APPS_PCEMU_CFGPC_H
#define SGNANO_APPS_PCEMU_CFGPC_H

#include <stdbool.h>
#include <stdint.h>

#define CFGPC_PATH_MAX 260u

typedef enum {
  CFGPC_BOOT_AUTO = 0,
  CFGPC_BOOT_FD0 = 1,
  CFGPC_BOOT_HD0 = 2,
} cfgpc_boot_t;

typedef enum {
  CFGPC_CPU_486SX = 0,
  CFGPC_CPU_486DX = 1,
  CFGPC_CPU_PENTIUM = 2,
  CFGPC_CPU_P6 = 3,
} cfgpc_cpu_t;

typedef struct {
  uint32_t ram_kb;    // 1024..16384（既定 4096）
  cfgpc_boot_t boot;  // auto / fd0 / hd0
  cfgpc_cpu_t cpu;    // 486sx / 486dx / pentium / p6（既定 486sx）
  char fd[2][CFGPC_PATH_MAX];
  char hd[2][CFGPC_PATH_MAX];
  char net_drive; // 'D'..'Z' (0 = 無効)
  char net_root[CFGPC_PATH_MAX];
} cfgpc_t;

void cfgpc_init_default(cfgpc_t *cfg);
bool cfgpc_is_epc_path(const char *path);
bool cfgpc_parse(cfgpc_t *cfg, const char *text, const char *base_dir);

#endif
