// lwIP の設定（2026-10-10）。NO_SYS で、処理はすべてアプリ時間（ecm_app_time -> netstack_*）に回す。
// 動的なメモリ（ヒープ・プール・pbuf）はすべて PSRAM のヒープ（LWIP_RAM_HEAP_POINTER、netstack_lwip.c が起動後に 1 度取る）から。
// PSRAM へ書くのはアプリ時間だけなので CLAUDE.md の決まりに合う。SRAM に残るのは lwIP の静的な変数（数百バイト）だけ
#ifndef SGNANO_LWIPOPTS_H
#define SGNANO_LWIPOPTS_H

#define NO_SYS 1
#define SYS_LIGHTWEIGHT_PROT                                                   \
    0 // 割り込みからは呼ばない（すべて core0 のアプリ時間）
#define LWIP_SOCKET 0
#define LWIP_NETCONN 0
#define LWIP_TIMERS 1

// メモリ: 1 つのヒープ（PSRAM）から全部
extern unsigned char *sgnano_lwip_heap;
#define LWIP_RAM_HEAP_POINTER sgnano_lwip_heap
#define MEM_SIZE (96 * 1024)
#define MEM_ALIGNMENT 4
#define MEMP_MEM_MALLOC                                                        \
    1 // プールも mem_malloc から（静的なプールの配列を SRAM に置かない）
#define MEM_LIBC_MALLOC 0
#define PBUF_POOL_SIZE 24
#define LWIP_STATS 0

// 層
#define LWIP_IPV4 1
#define LWIP_IPV6 0
#define LWIP_ARP 1
#define LWIP_ETHERNET 1
#define LWIP_ICMP 1
#define LWIP_RAW 0
#define LWIP_UDP 1
#define LWIP_TCP 1
#define LWIP_DHCP 1
#define LWIP_ACD 0
#define LWIP_DHCP_DOES_ACD_CHECK 0
#define LWIP_AUTOIP 0
#define LWIP_IGMP 0
// DNS（2026-10-10、NTP のサーバー名のため）。表は小さく（既定の 4 x 256 バイトの名前で SRAM に 1.1KB 入った）
#define LWIP_DNS 1
#define DNS_TABLE_SIZE 2
#define DNS_MAX_NAME_LENGTH 64
#define DNS_MAX_SERVERS 2

// SNTP（2026-10-10）: DHCP が配る NTP サーバーを優先し、無ければ名前（netstack_lwip.c）。1 時間ごとに合わせ直す。往復の時間も補正する
#define LWIP_DHCP_GET_NTP_SRV 1
#define LWIP_DHCP_MAX_NTP_SERVERS 1
#define SNTP_MAX_SERVERS 3
#define SNTP_SERVER_DNS 1
#define SNTP_GET_SERVERS_FROM_DHCP 1
#define SNTP_UPDATE_DELAY 3600000
#define SNTP_STARTUP_DELAY 0
#define SNTP_COMP_ROUNDTRIP 1
#define SNTP_CHECK_RESPONSE                                                    \
    2 // 返事が自分の問いへのものか（送った時刻を照らす）
void sgnano_sntp_set(unsigned long sec, unsigned long usec);
void sgnano_sntp_get(unsigned long *sec, unsigned long *usec);
#define SNTP_SET_SYSTEM_TIME_US(sec, us)                                       \
    sgnano_sntp_set((unsigned long)(sec), (unsigned long)(us))
#define SNTP_GET_SYSTEM_TIME(sec, us)                                          \
    do {                                                                       \
        unsigned long s_, u_;                                                  \
        sgnano_sntp_get(&s_, &u_);                                             \
        (sec) = s_;                                                            \
        (us) = u_;                                                             \
    } while (0)
#define LWIP_NETIF_HOSTNAME 1
#define LWIP_NETIF_STATUS_CALLBACK 1
#define LWIP_NETIF_LINK_CALLBACK 1
#define IP_REASSEMBLY 0
#define IP_FRAG 0

// TCP（USB のフルスピード、受信は最大約 64 KB/s。窓は控えめに）
#define TCP_MSS 1460
#define TCP_WND (4 * TCP_MSS)
#define TCP_SND_BUF (4 * TCP_MSS)
#define TCP_SND_QUEUELEN 16
#define MEMP_NUM_TCP_PCB 8
#define MEMP_NUM_TCP_SEG 32
#define LWIP_TCP_KEEPALIVE 1

#define LWIP_CHKSUM_ALGORITHM 3
// 乱数（TCP の初期シーケンス番号・DHCP の識別子）: pico_rand は SRAM に約 0.8KB 入るので、フラッシュの小さな関数で（netstack_lwip.c）
unsigned long sgnano_lwip_rand(void);
#define LWIP_RAND() ((u32_t)sgnano_lwip_rand())
#define LWIP_DEBUG 0

#endif
