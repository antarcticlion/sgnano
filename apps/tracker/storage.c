// .SGT file access through the SGX file API.
#include "tracker.h"

#include <stdio.h>
#include <string.h>

// One song image.  Kept out of the stack (SGX tasks have 16 KB by default).
static uint8_t file_buf[SMF_MAX_BYTES];

const char *storage_error(int e) {
    if ((sgx && sgx->strerror)) {
        const char *s = sgx->strerror(e);
        if ((s && (s[0] != '\0')))
            return s;
    }
    return "I/O error";
}

static bool fail(char *err, size_t errlen, const char *text) {
    if ((err && errlen))
        snprintf(err, errlen, "%s", text);
    return false;
}

bool storage_song_save(Song *song, const char *path, char *err, size_t errlen) {
    size_t len = 0;
    const bool smf = util_has_smf_ext(path);
    const bool ok = ((
        smf ? song_to_smf(song, file_buf, sizeof file_buf, (&len), err, errlen)
            : song_to_bytes(song, file_buf, sizeof file_buf, (&len), err,
                            errlen)));
    if ((!ok))
        return false;
    const int rc = sgx->write_file(path, file_buf, (uint32_t)len);
    if ((rc != SGX_OK)) {
        return fail(err, errlen, storage_error(rc));
    }
    return true;
}

bool storage_song_load(const char *path, Song *out, char *err, size_t errlen) {
    sgx_stat_t st;
    int rc = sgx->stat(path, (&st));
    if ((rc != SGX_OK))
        return fail(err, errlen, storage_error(rc));
    if (st.is_dir)
        return fail(err, errlen, "is a directory");
    if ((st.size > sizeof file_buf))
        return fail(err, errlen, "file is too large");

    uint32_t got = 0;
    rc = sgx->read_file(path, file_buf, sizeof file_buf, (&got));
    if ((rc != SGX_OK))
        return fail(err, errlen, storage_error(rc));
    if (((uint32_t)got != st.size))
        return fail(err, errlen, "truncated file");

    return ((util_has_smf_ext(path)
                 ? smf_to_song(file_buf, got, out, err, errlen)
                 : song_from_bytes(file_buf, got, out, err, errlen)));
}
