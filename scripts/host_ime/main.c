// ime.c（日本語・英語・ハングル）をホストで動かす（2026-10-10、2026-11-03 に言語を足した）。
//   ime <mode> <keys>          -> 日本語（今までの形）
//   ime <lang> <mode> <keys>   -> lang: ja / en / ko。mode: h = ひらがな（IME オン）、k = カタカナ
//   keys は 1 字ずつ渡す（\n は Enter、\b は BS、\e は ESC、^6 / ^7 は F6 / F7、\r は右矢印）。
//   エディタと同じく、IME が扱わなかった印字できるキーはそのまま入れる。
//   確定した文字列と、最後の未確定の文字列を "COMMIT|PREEDIT" で出す
#include <stdio.h>
#include <stdlib.h>
#include "../../src/filer/ime.c"

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    { static char sdbuf[512]; const char *sd = getenv("SGNANOIME_SD"); if (!sd) { const char *h = getenv("HOME"); snprintf(sdbuf, sizeof sdbuf, "%s/Project/sgnano_textsim/sd", h ? h : "."); sd = sdbuf; } ime_set_sd_root(sd); }
    const char *lang = argc >= 4 ? argv[1] : "ja";
    const char *mode = argc >= 4 ? argv[2] : argv[1];
    const char *keys = argc >= 4 ? argv[3] : argv[2];
    ime_set_language(lang);
    ime_set_mode(mode[0] == 'k' ? IME_KATA : IME_HIRA);
    char out[1024] = "", c[1024];
    // 受け場の大きさを変えて、切り方を見る（2026-12-11）
    const char *cn = getenv("IME_COMMIT_N");
    const unsigned n = cn ? (unsigned)atoi(cn) : 256u;
    for (const char *p = keys; *p; p++) {
        int key = (unsigned char)*p;
        if (*p == '\\' && p[1]) {
            p++;
            key = *p == 'n' ? KEY_ENTER : *p == 'b' ? KEY_BS : *p == 'e' ? KEY_ESC : *p == '6' ? KEY_F(6) : *p == '7' ? KEY_F(7) : *p == 'r' ? KEY_RIGHT : *p;
        }
        const bool used = ime_key(key, c, n);
        strcat(out, c);
        if (!used && key >= 0x20 && key < 0x7F) { const char one[2] = { (char)key, 0 }; strcat(out, one); }
    }
    printf("%s|%s\n", out, ime_preedit());
    return 0;
}
