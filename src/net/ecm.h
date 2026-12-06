// USB の LAN アダプタ（CDC-ECM、2026-10-10）。RTL8153 は構成を ECM に切り替えて使う。
// 動かすのはファイラーの間だけ（受信・送信のバッファ約 3KB をファイラーのアリーナから借りる。テスト用アプリへ移るときに返す）。
// 手順と IP の処理はアプリ時間（フラッシュ）。USB の完了の受け口だけ SRAM（ecm_drv.c）
#ifndef SGNANO_NET_ECM_H
#define SGNANO_NET_ECM_H

#include <stdbool.h>
#include <stdint.h>

// アプリ時間に毎フレーム呼ぶ。run = ネットワークを動かしてよい（ファイラー）
void ecm_app_time(bool run);
// テスト用アプリへ移る前に: 受信を取り下げてバッファを返す（ECM の構成・MAC はそのまま。ファイラーに戻れば続ける）
void ecm_stop(void);
void ecm_set_enabled(
    bool on); // LAN を止めてバッファを返す / 再開する（2026-10-30）
bool ecm_is_enabled(void);
// LAN のタスク（2026-10-23）: 起動時に 1 回。以後アプリ時間には ecm_app_time_task() を呼ぶ（LAN のタスクを起こして終わりを待つ）
void ecm_task_start(void);
// 起動時にLANの送受信バッファをSRAMへ先に取る（2026-11-19。冷たい関数をフラッシュへ移して空けた分で、
// HDDの区画より先に確保する）。取れなければ claim 時にキャッシュ付き PSRAM へ回る。
void ecm_app_time_task(void);
uint32_t
ecm_task_stack_unused(void); // LAN のタスクのスタックの使っていない量（バイト）
extern uint32_t lan_task_runs, lan_task_late, lan_task_max_us;
// 状態を 1 行で（例 "LAN 0BDA:8153 00:E0:4C:68:00:01 link up 100M, 192.168.1.23/24 rx 10 tx 4"）。LAN が無ければ false
bool ecm_status(char *buf, unsigned n);
// フレームの送受信は netif.h の link_*（リンク層の口）

#endif
