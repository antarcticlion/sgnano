// sgmod 基盤: 名前で引ける再配置可能モジュール目録・動的 SRAM ローダー（2026-11-27）。
// - OS-9 のモジュール思想（先頭にマジック・名前・種別・版・CRC・再配置表、目録で共有管理）を
//   Cortex-M33 ネイティブ向けに自前設計。
// - SRAM の空き領域（vmem_alloc）のどこへでも再配置してロードでき、SRAM 不足時はフラッシュの
//   フォールバック入口（fallback_init）でそのまま実行できる。
#ifndef SGNANO_MOD_SGMOD_H
#define SGNANO_MOD_SGMOD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SGMOD_MAGIC 0x444F4D53u // "SMOD" (LE)
#define SGMOD_VERSION 1u
#define SGMOD_NAME_MAX 24u
#define SGMOD_MAX_MODULES 32u

enum {
    SGMOD_KIND_DRIVER = 1, // デバイスドライバ
    SGMOD_KIND_AUDIO = 2,  // 音源・DSP（ymfm 等）
    SGMOD_KIND_FS = 3,     // ファイルマネージャ
    SGMOD_KIND_LIB = 4,    // 共有ライブラリ
};

enum {
    SGMOD_F_SRAM_PREFER = ((1u << 0)), // 可能なら SRAM へロード
    SGMOD_F_FLASH_OK = ((1u << 1)),  // SRAM 不足時はフラッシュフォールバック可
    SGMOD_F_REENTRANT = ((1u << 2)), // 複数呼び手での共有可
};

enum {
    SGMOD_OK = 0,
    SGMOD_EINVAL = -1,
    SGMOD_ENOENT = -2,
    SGMOD_ENOMEM = -3,
    SGMOD_EEXIST = -4,
    SGMOD_ECRC = -5,
    SGMOD_EBUSY = -6,
    SGMOD_ENOTSUP = -7,
};

#ifdef __cplusplus
extern "C" {
#endif

// モジュール先頭ヘッダ（64 B、4 バイト境界）。
// 後ろに image_size - sizeof(sgmod_hdr_t) のコード/RODATA/DATA、さらに reloc_count * 4 B の再配置オフセット列が続く。
typedef struct {
    uint32_t magic;            // SGMOD_MAGIC
    uint16_t version;          // SGMOD_VERSION
    uint16_t kind;             // SGMOD_KIND_*
    uint32_t flags;            // SGMOD_F_*
    char name[SGMOD_NAME_MAX]; // NUL 終端モジュール名（例: "ymfm.opl"）
    uint32_t image_size;       // ヘッダ含むイメージ総バイト数（4 の倍数）
    uint32_t bss_size;         // .bss バイト数
    uint32_t reloc_count;      // R_ARM_ABS32 相当の 32bit 再配置エントリ数
    uint32_t
        entry_off; // イメージ先頭からの入口オフセット（ARM Thumb は bit0 = 1）
    uint32_t reserved[2]; // 将来の拡張用（0）
    uint32_t
        crc32; // 本欄を 0 とみなした (image_size + reloc_count * 4) 全体の CRC32
} sgmod_hdr_t;

#ifdef __cplusplus
static_assert((sizeof(sgmod_hdr_t) == 64u), "sgmod_hdr_t must be 64 bytes");
#else
_Static_assert((sizeof(sgmod_hdr_t) == 64u), "sgmod_hdr_t must be 64 bytes");
#endif

// モジュール入口へ渡すコンテキスト
typedef struct {
    uint32_t version; // SGMOD_VERSION
    bool
        in_sram; // true: SRAM へ再配置ロード済 / false: フラッシュフォールバック
    void *base;  // ロード先先頭（フラッシュフォールバック時は NULL）
    uint32_t size;        // 確保サイズ（image_size + bss_size）
    const void *host_api; // 呼び出し側（ファーム等）から渡す API 表
} sgmod_ctx_t;

// モジュール初期化関数の型: 成功なら 0、失敗なら負のエラーコード。iface に vtable を書き出す。
typedef int (*sgmod_init_fn)(const sgmod_ctx_t *ctx, void *iface,
                             uint32_t iface_size);

// SRAM 確保・解放・命令キャッシュ同期の差し替え口（実機は vmem_alloc / vmem_free、ホスト試験は malloc / free）
typedef struct {
    void *(*alloc_sram)(size_t bytes, size_t align, const char *tag);
    void (*free_sram)(void *ptr);
    void (*sync_code)(void *base, uint32_t bytes);
    // テスト用フック: 非 NULL なら再配置後の entry_off 実行をこれに委譲する（ホスト x86 試験用）
    int (*invoke_relocated)(void *base, uint32_t entry_off,
                            const sgmod_ctx_t *ctx, void *iface,
                            uint32_t iface_size);
} sgmod_alloc_t;

// sgmod_link() が返すハンドル
typedef struct {
    int slot;      // 目録スロット番号（< 0 は無効）
    bool in_sram;  // SRAM 上で動作中か
    void *base;    // SRAM ロード先（フラッシュ時は NULL）
    uint32_t size; // 確保バイト数
} sgmod_handle_t;

// 目録参照用情報（mdir / 診断用）
typedef struct {
    char name[SGMOD_NAME_MAX];
    uint16_t kind;
    uint16_t ref_count;
    uint32_t flags;
    uint32_t image_size;
    uint32_t bss_size;
    bool loaded;
    bool in_sram;
    void *base;
} sgmod_info_t;

void sgmod_init(const sgmod_alloc_t *alloc);
uint32_t sgmod_crc32(const void *data, uint32_t len);
int sgmod_validate(const void *blob, uint32_t blob_size, sgmod_hdr_t *out_hdr);

// ROM（フラッシュ）上のモジュールイメージを目録へ登録する。fallback_init は SRAM 不足時のフラッシュ実行入口（NULL 可）。
int sgmod_register_rom(const void *blob, uint32_t blob_size,
                       sgmod_init_fn fallback_init);
int sgmod_unregister(const char *name);

// 名前でモジュールをリンクする。SRAM 確保できれば再配置ロード、できなければ fallback_init で実行。
int sgmod_link(const char *name, const void *host_api, void *iface,
               uint32_t iface_size, sgmod_handle_t *out);
int sgmod_unlink(sgmod_handle_t *h);

// 目録の参照
unsigned sgmod_count(void);
int sgmod_find(const char *name);
bool sgmod_info(unsigned idx, sgmod_info_t *out);

#ifdef __cplusplus
}
#endif

#endif
