// Doom の OPL2 の BGM（apps/doom/dg_opl.c、2026-11-13）のホスト試験の口。scripts/test_doomopl.py から。
//   main out.vgm         : 合成の GENMIDI（音色はどれも素直な 2 演算子）と、A4 を 4 分音符で 4 回・C5 の 2 声の音色・打楽器を鳴らす
//                          MIDI を作り、VGM へ直して書く
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dg_opl.h"

static uint8_t gm[8 + 175 * 36];
static void put_vlq(uint8_t **p, uint32_t v) {
    uint8_t b[4]; int n = 0;
    b[n++] = v & 0x7F; while (v >>= 7) b[n++] = (uint8_t)(0x80 | (v & 0x7F));
    while (n) *(*p)++ = b[--n];
}
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    memcpy(gm, "#OPL_II#", 8);
    for (unsigned i = 0; i < 175; i++) {
        uint8_t *p = gm + 8 + i * 36;
        p[0] = i == 1 ? 4 : (i >= 128 ? 1 : 0);  // 1 番は 2 声、打楽器は固定の音程
        p[2] = 128 + 10; p[3] = 60;              // 2 声目は少しずらす、固定の音程は C4
        for (unsigned k = 0; k < 2; k++) {
            uint8_t *q = p + 4 + k * 16;
            q[0] = 0x21; q[1] = 0xF0; q[2] = 0x0F; q[3] = 0; q[4] = 0; q[5] = 0x3F;   // モジュレータ（黙らせる: 減衰最大）
            q[6] = 0x00;                                                        // FM（モジュレータは聞こえない）
            q[7] = 0x21; q[8] = 0xF0; q[9] = 0x0F; q[10] = 0; q[11] = 0; q[12] = 0x00;   // 0x20 の bit5 = 持続（EGT）   // キャリア（正弦、音量最大）
            q[14] = 0; q[15] = 0;
        }
    }
    static uint8_t mid[4096]; uint8_t *p = mid;
    memcpy(p, "MThd\0\0\0\6\0\0\0\1\0\x60", 14); p += 14;   // 形式 0・1 トラック・4 分音符 96
    memcpy(p, "MTrk\0\0\0\0", 8); uint8_t *tl = p + 4; p += 8; uint8_t *t0 = p;
    put_vlq(&p, 0); *p++ = 0xFF; *p++ = 0x51; *p++ = 3; *p++ = 0x07; *p++ = 0xA1; *p++ = 0x20;   // 500000 µs（120 BPM）
    put_vlq(&p, 0); *p++ = 0xC0; *p++ = 0;                  // 音色 0
    for (int k = 0; k < 4; k++) {                           // A4 を 4 回（4 分音符 = 0.5 秒）
        put_vlq(&p, 0); *p++ = 0x90; *p++ = 69; *p++ = 100;
        put_vlq(&p, 96); *p++ = 0x80; *p++ = 69; *p++ = 0;
    }
    put_vlq(&p, 0); *p++ = 0xC1; *p++ = 1;                  // チャンネル 2 は 2 声の音色
    put_vlq(&p, 0); *p++ = 0x91; *p++ = 72; *p++ = 100;
    put_vlq(&p, 96); *p++ = 0x81; *p++ = 72; *p++ = 0;
    put_vlq(&p, 0); *p++ = 0x99; *p++ = 36; *p++ = 100;     // 打楽器
    put_vlq(&p, 48); *p++ = 0x89; *p++ = 36; *p++ = 0;
    put_vlq(&p, 0); *p++ = 0xFF; *p++ = 0x2F; *p++ = 0;
    const uint32_t tn = (uint32_t)(p - t0);
    tl[0] = (uint8_t)(tn >> 24); tl[1] = (uint8_t)(tn >> 16); tl[2] = (uint8_t)(tn >> 8); tl[3] = (uint8_t)tn;
    uint32_t n = 0;
    uint8_t *v = dg_opl_vgm(mid, (uint32_t)(p - mid), gm, sizeof gm, false, &n);
    if (!v) { fprintf(stderr, "conversion failed\n"); return 1; }
    FILE *f = fopen(argv[1], "wb"); fwrite(v, 1, n, f); fclose(f);
    printf("vgm %u bytes\n", n);
    uint8_t *vl = dg_opl_vgm(mid, (uint32_t)(p - mid), gm, sizeof gm, true, &n);
    uint32_t loff = 0; memcpy(&loff, vl + 0x1C, 4);
    printf("loop offset %u (want %u)\n", loff, 0x100u - 0x1Cu);
    return 0;
}
