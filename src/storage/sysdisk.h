// システムのドライブ S:（2026-10-24、ユーザー指示。2026-11-02 に 4MB へ移した）: 内蔵フラッシュの 0x00800000 から 4MB（フォント ROM の手前）を FAT12 のボリュームにする。
// usbfat（src/input/usbfat.c）の下の機器の 1 つ（usbfat_use_msc(USBFAT_SYS)）。説明は sysdisk.c
#ifndef SGNANO_STORAGE_SYSDISK_H
#define SGNANO_STORAGE_SYSDISK_H

#include <stdbool.h>
#include <stdint.h>

#define SYSDISK_BLOCK 4096u // 消去の単位 = クラスタ
#ifdef SGNANO_SYSDISK_DYNAMIC
// ヘッドレス構成 sgcore（2026-12-20）: ファームの後ろからフラッシュの末尾までを S: にする
void sysdisk_configure(uint32_t offset, uint32_t bytes);
uint32_t sysdisk_offset(void);
uint32_t sysdisk_bytes(void);
uint32_t sysdisk_sectors(void);
#define SYSDISK_OFFSET (sysdisk_offset())
#define SYSDISK_BYTES (sysdisk_bytes())
#define SYSDISK_SECTORS (sysdisk_sectors())
#else
#define SYSDISK_OFFSET 0x00800000u // フラッシュの中の位置（8MB 目）
#ifdef SGNANO_SYSDISK_8M
// 旧 sgcore 8MB 固定（互換用）
#define SYSDISK_BYTES 0x00800000u
#else
#define SYSDISK_BYTES 0x00400000u  // 4MB（0x00C00000 からはフォント ROM）
#endif
#define SYSDISK_SECTORS (SYSDISK_BYTES / 512u)
#endif

// 消せない・名前を変えられないシステムのフォルダ（ルートに。フォーマットのとき作る。属性はシステム）
#define SYSDISK_DIRS 3u
extern const char *const
    sysdisk_dirs[SYSDISK_DIRS]; // "SystemSettings", "SystemFiles", "SystemLogs"
#define SYSDISK_CMD_DIRS 2u // ルートの bin / sbin（2026-11-02。保護はしない）
extern const char *const sysdisk_cmd_dirs[SYSDISK_CMD_DIRS];
bool sysdisk_protected(
    const char *
        path); // path（ドライブの中、"/" で始まってもよい）がそのフォルダのどれか

void sysdisk_reserve(
    void); // 起動時に書き溜め（SRAM 4KB）を取っておく（2026-11-13、#78）
void sysdisk_init(
    void); // 起動時（表示を始める前）: ブートセクタを確かめ、だめならフォーマット
bool sysdisk_ready(void);

// 空き容量とデフラグ（2026-11-02。S: だけ。USB のドライブは fs_free / usbfat_free を使う）
uint32_t sysdisk_clusters(void); // データのクラスタ数（1,021）
uint32_t sysdisk_free_clusters(void);
uint64_t sysdisk_free_bytes(void);
bool sysdisk_cluster_map(
    uint8_t *out,
    unsigned max); // 1 クラスタ 1 バイト（0 = 空き、1 = 使用）。max >= clusters
// S: の FAT12 を検査する。repair = true なら、ファイルの大きさを実際の鎖に合わせ、余分な鎖・未接続クラスタを
// 空きにし、`.`/`..` の項目と FAT2 を直す。直した数などを out に返す（2026-11-12）
typedef struct {
    uint32_t files, dirs, size_fixed, freed, cross, bad, fat2_fixed;
} sysdisk_check_t;
bool sysdisk_check(bool repair, sysdisk_check_t *out);
// デフラグ: 使っているファイルを、そのファイルより低い空きの所へ順に写す（フォルダは動かさない）。
// start でファイルの一覧を作り、step を 1 回ずつ呼ぶ（1 回で 4KB のブロックを 1 つ書く）。終わったら finished = true
bool sysdisk_defrag_start(uint32_t *files, uint32_t *clusters);
// back = true: ファイルを高いクラスタ側へ寄せる（前詰めの逆）。false: 従来の低い側へ
bool sysdisk_defrag_start_dir(uint32_t *files, uint32_t *clusters, bool back);
bool sysdisk_defrag_step(uint32_t *done, uint32_t *total, uint32_t *done_files,
                         uint32_t *files, bool *finished);
// エンフラグ（2026-11-02、デフラグの試験と鑑賞用）: 2 クラスタ以上のファイルの鎖を、空きクラスタから
// ランダムに選んだ所へ写して、FAT の鎖をずたずたに組み直す。step の形は defrag と同じ
bool sysdisk_enfrag_start(uint32_t *files, uint32_t *clusters);
bool sysdisk_enfrag_step(uint32_t *done, uint32_t *total, uint32_t *done_files,
                         uint32_t *files, bool *finished);
void sysdisk_enfrag_seed(uint32_t seed);
// 空きクラスタを 0 で書く（消す）。start で空きの数を返し、step を 1 回ずつ呼ぶ
bool sysdisk_zero_start(uint32_t *clusters);
bool sysdisk_zero_step(uint32_t *done, uint32_t *total, bool *finished);
bool sysdisk_work_active(void);
void sysdisk_work_abort(void); // 途中でやめる（mruby の ESC など）
// live = true: 書き込みの間も表示面を隠さない（SGX の defrag が地図を描き続けるため）。
// モード 7 のビットマップは SRAM を走査するので、フラッシュの QMI とぶつからない。
// 画面を隠す従来の道（Ruby）は false のまま。作業が終われば false に戻る
void sysdisk_work_live(bool live);
// usbfat から: n セクタ（512 B）を読む・書く。預かって true（終わりは sysdisk_app_time の中で done）。塞がっていれば false
typedef void (*sysdisk_done_fn)(bool ok);
bool sysdisk_io(bool write, uint32_t lba, uint32_t n, uint8_t *p,
                sysdisk_done_fn done);
// 読むだけのとき、フラッシュの中をそのまま指す（写さない。2026-10-28）。*p は done の前に決まる。
// アプリ時間にだけ進める（書き溜めがあれば先に書き出す）。始められなければ false
// ファイルの場所（2026-11-16、時刻の記録）: フォルダの並びを直に読んで、頭のクラスタのセクタ（lba）と大きさを返す。usbfat を通さない
bool sysdisk_find(const char *path, uint32_t *lba, uint32_t *size);
void sysdisk_read_block(uint32_t lba, uint8_t *dst); // 4KB（書き溜めも見る）
// ファイルの off バイト目（512 の倍数）のセクタ。FAT の鎖をたどるので、ファイル
// が連続していなくてもよい。デフラグで動くので、使うたびに引く（2026-12-12）
bool sysdisk_file_lba(const char *path, uint32_t off, uint32_t *lba);
// ファイルの一部をその場で読む（待たない）。off・len は 512 の倍数
bool sysdisk_file_read(const char *path, uint32_t off, uint8_t *dst,
                       uint32_t len);
bool sysdisk_map(uint32_t lba, uint32_t n, const uint8_t **p,
                 sysdisk_done_fn done);
// フラッシュの像（実機は XIP のキャッシュを通らない窓、ホスト試験は配列）。off は SYSDISK_OFFSET からの位置
const uint8_t *sysdisk_flash_map(uint32_t off);
void sysdisk_app_time(
    void); // アプリ時間に毎フレーム（読み書きを進め、書き溜めを書き出す）
bool sysdisk_busy(void);  // 預かった読み書きか、書き出していない書き溜めがある
void sysdisk_flush(void); // 書き溜めをすぐ書き出す（再起動の前）

typedef struct {
    uint32_t reads, writes, erases, programs, skipped, formats, fails;
} sysdisk_stats_t;
extern sysdisk_stats_t sysdisk_stats;

// フラッシュの読み・消して書く（実機は sysdisk.c、ホスト試験は試しの側が用意する）。off は SYSDISK_OFFSET からの位置
void sysdisk_flash_read(uint32_t off, uint8_t *dst, uint32_t n);
void sysdisk_flash_erase_block(uint32_t off);
void sysdisk_flash_program_block(
    uint32_t off, const uint8_t *src); // 4KB。1 -> 0 にしか変えられない

#endif
