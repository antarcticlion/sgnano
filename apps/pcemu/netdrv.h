// PC-9801SX エミュレータ DOS ネットワークドライブ リダイレクタ（2026-12-06）。
// DOS 4.0+/FreeDOS(98) の INT 2Fh AX=11xxh リダイレクタ規約で sgnano の
// ネイティブドライブを任意のドライブ文字（既定 Z:）へ読み書きマウントする。
#ifndef SGNANO_PC98EMU_NETDRV98_H
#define SGNANO_PC98EMU_NETDRV98_H

#include "pc.h"
#include <stdbool.h>
#include <stdint.h>

#define NETDRV98_MAX_OPEN 16u
#define NETDRV98_MAX_SEARCH 4u
#define NETDRV98_MAX_ENTS 256u
#define NETDRV98_PATH_MAX 260u

typedef struct {
  char name[96];
  uint32_t size;
  bool is_dir;
  uint8_t attr;
} netdrv98_dirent_t;

typedef struct {
  void *user;
  bool (*stat_fn)(void *user, const char *path, bool *is_dir, uint32_t *size,
                  uint8_t *attr);
  uint32_t (*list_fn)(void *user, const char *dir, netdrv98_dirent_t *out,
                      uint32_t max_out);
  void *(*open_fn)(void *user, const char *path, bool create, bool trunc,
                   uint32_t *size_out);
  void (*close_fn)(void *user, void *fh);
  int32_t (*read_fn)(void *user, void *fh, uint32_t off, uint8_t *dst,
                     uint32_t len);
  int32_t (*write_fn)(void *user, void *fh, uint32_t off, const uint8_t *src,
                      uint32_t len, uint32_t *new_size);
  bool (*trunc_fn)(void *user, const char *path, void **fh_io,
                   uint32_t new_size);
  bool (*remove_fn)(void *user, const char *path);
  bool (*mkdir_fn)(void *user, const char *path);
  bool (*rename_fn)(void *user, const char *old_p, const char *new_p);
} netdrv98_vfs_t;

typedef struct {
  bool used;
  void *fh;
  char host_path[NETDRV98_PATH_MAX];
  uint32_t size;
} netdrv98_file_t;

typedef struct {
  bool active;
  char host_dir[NETDRV98_PATH_MAX];
  char pat11[11];
  uint8_t search_attr;
  uint32_t next_idx;
  uint32_t count;
  netdrv98_dirent_t *ents;
} netdrv98_search_t;

typedef struct {
  char drive_letter; // 'D'..'Z'
  uint8_t drive_idx; // 0='A'..25='Z'
  char host_root[NETDRV98_PATH_MAX];
  netdrv98_vfs_t vfs;
  void *(*alloc_fn)(uint32_t bytes);
  void (*free_fn)(void *ptr);

  bool dos_ready;
  uint32_t lol_lin;
  uint32_t sda_lin;
  uint32_t cds_lin;
  uint8_t lastdrive;
  uint32_t cds_size;     // CDS 1 つの大きさ（DOS 4-6: 88、FreeDOS 1.x: 112）
  uint16_t cds_flags_off; // cdsFlags の位置（88: 0x43、112: 0x44）
  uint16_t cds_bslash_off; // backslash の位置（88: 0x4F、112: 0x5A）

  netdrv98_file_t files[NETDRV98_MAX_OPEN];
  netdrv98_search_t searches[NETDRV98_MAX_SEARCH];
  uint32_t search_rr;
} netdrv98_t;

void netdrv98_init(netdrv98_t *nd, char drive_letter, const char *host_root,
                   const netdrv98_vfs_t *vfs, void *(*alloc_fn)(uint32_t),
                   void (*free_fn)(void *));
void netdrv98_shutdown(netdrv98_t *nd);
void netdrv98_attach(netdrv98_t *nd, pc_machine_t *pc);

#endif
