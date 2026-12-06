// 常駐コードの動的ロード（SPEC_dynload.md、2026-11-28 ユーザー決定の方式 C）。
// 区画（ld/dynmod.cmake の SGNANO_DYNMODS）を、使うときだけ SRAM へ写し、使わないときはフラッシュのまま動かす。
// 外からの呼び出しは SRAM の跳び台（__wrap_関数）を通り、跳び台の飛び先を写した先 / フラッシュの元へ向け替える。
#ifndef SGNANO_MOD_DYNLOAD_H
#define SGNANO_MOD_DYNLOAD_H

#include <stdbool.h>
#include <stdint.h>

// USB のタスクから 1 周ごとに（usb_lock の外で）。機器の有無を見て、区画を載せる・下ろす
void dynload_poll(void);

// 試し: true の間は区画を全部下ろして載せない（フラッシュのままの道を確かめる。遠隔コマンド DYN HOLD / DYN FREE）
void dynload_hold(bool on);
bool dynload_hold_get(
    void); // いまの hold（SGX の起動で一時的に true にし、終わったら戻す。2026-11-30）
bool dynload_all_in_flash(
    void); // 全部の区画がフラッシュに戻り終えた（下ろし中の返却も済んだ）

// 診断（遠隔コマンド DYN）: 区画の数と、i 番目の様子
typedef struct {
    const char *name;
    uint32_t code_bytes; // 写す大きさ
    uint32_t relocs;     // 区画の中を指す番地の置き場の数
    uint32_t tramps;     // 跳び台の数
    bool in_sram;        // いま SRAM に載っている
    void *sram;          // 載っている番地
    uint32_t loads, unloads,
        skipped; // 載せた・下ろした・SRAM が足りず載せなかった回数
} dynload_info_t;
unsigned dynload_count(void);
bool dynload_info(unsigned i, dynload_info_t *out);

#endif
