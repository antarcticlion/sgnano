// sgnano の S: に置いた辞書を、フラッシュの像のまま指す（コピーしない）。
// SGIME_WITH_SGNANO=1 のときだけ組む。
#include "sgime_internal.h"

#ifdef SGIME_WITH_SGNANO

#include "rbfs.h"
#include "storage/sysdisk.h"
#include "filer/filer.h"

static volatile bool g_map_done;
static volatile bool g_map_ok;

static void map_done(bool ok) {
    g_map_ok = ok;
    g_map_done = true;
}

// path は "S:/SystemFiles/SgnanoIME/sgnanoime.dic"。
// ファイルが 1 つの連続した範囲に置かれているときだけ成功する
// （S: をフォーマットした直後に辞書を最初に置くと、そうなる）。
sgime_dict_t *sgime_dict_open_sgnano(const char *path,
                                     const sgime_alloc_t *alloc) {
    if (((((!path) || (!alloc)) || (!alloc->alloc)) || (!alloc->free)))
        return NULL;
    // rbfs_ra_t は ext[512] を含み約 4KB。アプリの 4KB スタックに置かず PSRAM に取る（2026-11-03）
    rbfs_ra_t *h = (rbfs_ra_t *)alloc->alloc(alloc->ctx, sizeof *h);
    if ((!h))
        return NULL;
    if ((rbfs_ra_open(path, h) != RBFS_OK)) {
        alloc->free(alloc->ctx, h);
        return NULL;
    }
    sgime_dict_t *d = NULL;
    if ((((h->n == 1) && (h->size > 72)) &&
         (h->ext[0].secs >= ((h->size + 511u) / 512u)))) {
        g_map_done = false;
        g_map_ok = false;
        const uint8_t *p = NULL;
        for (int tries = 0; (tries < 200); (tries++)) {
            if (sysdisk_map(h->ext[0].lba, h->ext[0].secs, (&p), map_done)) {
                while ((!g_map_done))
                    app_yield();
                if ((g_map_ok && p))
                    d = sgime_dict_open_memory(p, h->size, alloc);
                break;
            }
            app_yield();
        }
    }
    rbfs_ra_close(h);
    alloc->free(alloc->ctx, h);
    return d;
}

#else

sgime_dict_t *sgime_dict_open_sgnano(const char *path,
                                     const sgime_alloc_t *alloc) {
    (void)path;
    (void)alloc;
    return NULL;
}

#endif
