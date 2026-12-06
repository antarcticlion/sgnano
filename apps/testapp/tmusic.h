// テスト用アプリの MP3 版・VGM 版の音楽（2026-11-13、ユーザー指示）。音楽の口（music_play、SGX ABI 4.4）でくり返し鳴らす。
// TESTAPP_MUSIC: 1 = MP3（WTF4CH.mp3）、2 = VGM（WTF4CH.vgz）。曲は同じフォルダ、無ければ S:/testapp・A:/testapp から探す
// （jumps の MP3 版・VGM 版と同じ探し方）。m で一時停止・再開。プログラムが終わるとファームが止める。
#ifndef TESTAPP_TMUSIC_H
#define TESTAPP_TMUSIC_H
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

static void tm_say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
    sgx->term_write("\n", 1);
}
static bool tm_find(char *path, unsigned n) {
#if TESTAPP_MUSIC == 1
    static const char *const names[] = {
        "WTF4CH.mp3", "WTF4CH.MP3", "S:/testapp/WTF4CH.mp3",
        "A:/testapp/WTF4CH.mp3", "A:/testapp/WTF4CH.MP3"};
#else
    static const char *const names[] = {
        "WTF4CH.vgz", "WTF4CH.VGZ", "S:/testapp/WTF4CH.vgz",
        "A:/testapp/WTF4CH.vgz", "A:/testapp/WTF4CH.VGZ"};
#endif
    for (unsigned i = 0; (i < (sizeof names / sizeof names[0])); (i++)) {
        sgx_stat_t st;
        if (((sgx->stat(names[i], (&st)) == SGX_OK) && (!st.is_dir))) {
            snprintf(path, n, "%s", names[i]);
            return true;
        }
    }
    return false;
}
static void tm_start(void) {
    char path[160], b[200];
    if ((!tm_find(path, sizeof path))) {
        snprintf(b, sizeof b,
                 "music: %s is not in %s, S:/testapp or A:/testapp -- no music",
                 ((TESTAPP_MUSIC == 1) ? "WTF4CH.mp3" : "WTF4CH.vgz"),
                 sgx->program_dir());
        tm_say(b);
        return;
    }
    const int e = sgx->music_play(path, SGX_MUSIC_LOOP);
    sgx_music_info_t mi;
    memset((&mi), 0, sizeof mi);
    sgx->music_info((&mi));
    if ((e == SGX_OK))
        snprintf(b, sizeof b, "music: %s (%s, looped; m pauses)", path,
                 ((TESTAPP_MUSIC == 1) ? "MP3" : "VGM"));
    else
        snprintf(b, sizeof b, "music: %s: %s", path,
                 (mi.error[0] ? mi.error : "could not play"));
    tm_say(b);
}
static void tm_key(int c) {
    if (((c & 0xFFFF) != 'm'))
        return;
    sgx_music_info_t mi;
    memset((&mi), 0, sizeof mi);
    sgx->music_info((&mi));
    if ((mi.state == SGX_MUSIC_PLAYING))
        sgx->music_pause(true);
    else if ((mi.state == SGX_MUSIC_PAUSED))
        sgx->music_pause(false);
}
#endif
