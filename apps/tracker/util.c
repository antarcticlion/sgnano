// Small helpers shared by the tracker modules.
#include "tracker.h"

#include <stdio.h>
#include <string.h>

void sb_init(StrBuf *sb, char *buf, size_t cap) {
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0;
    if ((cap > 0))
        buf[0] = '\0';
}

void sb_clear(StrBuf *sb) {
    sb->len = 0;
    if ((sb->cap > 0))
        sb->buf[0] = '\0';
}

void sb_add(StrBuf *sb, const char *s) {
    if ((((!s) || (sb->cap == 0)) || ((sb->len + 1) >= sb->cap)))
        return;
    const size_t room = (((sb->cap - sb->len) - 1));
    size_t n = strlen(s);
    if ((n > room))
        n = room;
    memcpy((sb->buf + sb->len), s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

void sb_addf(StrBuf *sb, const char *fmt, ...) {
    if (((sb->cap == 0) || ((sb->len + 1) >= sb->cap)))
        return;
    va_list ap;
    va_start(ap, fmt);
    const int r = vsnprintf((sb->buf + sb->len), (sb->cap - sb->len), fmt, ap);
    va_end(ap);
    if ((r < 0)) {
        sb->buf[sb->len] = '\0';
        return;
    }
    const size_t n = (size_t)r;
    const size_t room = (((sb->cap - sb->len) - 1));
    sb->len += (((n > room) ? room : n));
    sb->buf[sb->len] = '\0';
}

void sb_pad(StrBuf *sb, int width, char pad) {
    if ((width < 0))
        width = 0;
    if ((sb->len > (size_t)width)) {
        sb->len = (size_t)width;
        if ((sb->cap > 0))
            sb->buf[((sb->len < sb->cap) ? sb->len : (sb->cap - 1))] = '\0';
    }
    while (((sb->len < (size_t)width) && ((sb->len + 1) < sb->cap))) {
        sb->buf[(sb->len++)] = pad;
        sb->buf[sb->len] = '\0';
    }
}

int util_clamp(int v, int lo, int hi) {
    if ((v < lo))
        return lo;
    if ((v > hi))
        return hi;
    return v;
}

void util_pad(char *dst, size_t cap, const char *src, int width, char pad) {
    StrBuf sb;
    sb_init((&sb), dst, cap);
    sb_add((&sb), src);
    sb_pad((&sb), width, pad);
}

void util_dec2(int v, char out[3]) {
    v = util_clamp(v, 0, 99);
    snprintf(out, 3, "%02d", v);
}

void util_dec3(int v, char out[4]) {
    v = util_clamp(v, 0, 999);
    snprintf(out, 4, "%03d", v);
}

void util_hex2(int v, char out[3]) {
    snprintf(out, 3, "%02X", (v & 0xFF));
}

static const char *const NOTE_NAMES[12] = {"C-", "C#", "D-", "D#", "E-", "F-",
                                           "F#", "G-", "G#", "A-", "A#", "B-"};

void util_note_name(int n, char out[4]) {
    n = util_clamp(n, 0, 127);
    int oct = (((n / 12) - 1));
    if ((oct < 0))
        oct = 0;
    snprintf(out, 4, "%s%d", NOTE_NAMES[(n % 12)], oct);
}

void util_note_text(int n, char out[4]) {
    if ((n == NOTE_EMPTY)) {
        memcpy(out, "---", 4);
    } else if ((n == NOTE_OFF)) {
        memcpy(out, "OFF", 4);
    } else if (((n < 0) || (n > 127))) {
        memcpy(out, "???", 4);
    } else {
        util_note_name(n, out);
    }
}

int util_hex_value(int k) {
    if (((k >= '0') && (k <= '9')))
        return ((k - '0'));
    if (((k >= 'A') && (k <= 'F')))
        return (((k - 'A') + 10));
    if (((k >= 'a') && (k <= 'f')))
        return (((k - 'a') + 10));
    return -1;
}

bool util_printable(int k) {
    return (((k >= 32) && (k <= 126)));
}

int util_upper_char(int k) {
    if (((k >= 'a') && (k <= 'z')))
        return ((k - 32));
    return k;
}

static bool filename_char_ok(int k) {
    if (((k < 32) || (k > 126)))
        return false;
    return ((strchr("/\\:*?\"<>|", k) == NULL));
}

void util_clean_filename(const char *s, char *out, size_t cap) {
    size_t n = 0;
    if ((cap == 0))
        return;
    for (size_t i = 0; (((s[i] != '\0') && (n < 40)) && ((n + 1) < cap));
         (i++)) {
        const unsigned char k = (unsigned char)s[i];
        if (filename_char_ok(k))
            out[(n++)] = (char)k;
    }
    out[n] = '\0';
    // String#strip (only spaces can reach this point).
    size_t start = 0;
    while (((start < n) && (out[start] == ' ')))
        start++;
    size_t end = n;
    while (((end > start) && (out[(end - 1)] == ' ')))
        end--;
    if (((start > 0) && (end > start)))
        memmove(out, (out + start), (end - start));
    n = ((end - start));
    out[n] = '\0';
    // No leading dots (hidden files).
    start = 0;
    while (((start < n) && (out[start] == '.')))
        start++;
    if (((start > 0) && (start < n)))
        memmove(out, (out + start), (n - start));
    n -= start;
    out[n] = '\0';
}

void util_clean_title(const char *s, char *out, size_t cap) {
    size_t n = 0;
    if ((cap == 0))
        return;
    for (size_t i = 0; (((s[i] != '\0') && (n < MAX_TITLE)) && ((n + 1) < cap));
         (i++)) {
        const unsigned char k = (unsigned char)s[i];
        if (((k >= 32) && (k <= 126)))
            out[(n++)] = (char)k;
    }
    out[n] = '\0';
}

static bool name_has_smf_ext(const char *name, size_t len) {
    if ((len >= 4)) {
        const char *p = (((name + len) - 4));
        if (((((util_upper_char((unsigned char)p[0]) == '.') &&
               (util_upper_char((unsigned char)p[1]) == 'S')) &&
              (util_upper_char((unsigned char)p[2]) == 'M')) &&
             (util_upper_char((unsigned char)p[3]) == 'F')))
            return true;
        if (((((util_upper_char((unsigned char)p[0]) == '.') &&
               (util_upper_char((unsigned char)p[1]) == 'M')) &&
              (util_upper_char((unsigned char)p[2]) == 'I')) &&
             (util_upper_char((unsigned char)p[3]) == 'D')))
            return true;
    }
    return false;
}

static bool name_has_song_ext(const char *name, size_t len) {
    if ((len < 4))
        return false;
    const char *p = (((name + len) - 4));
    return (((util_upper_char((unsigned char)p[0]) == '.') &&
             ((((util_upper_char((unsigned char)p[1]) == 'S') &&
                (util_upper_char((unsigned char)p[2]) == 'G')) &&
               (util_upper_char((unsigned char)p[3]) == 'T')) ||
              name_has_smf_ext(name, len))));
}

bool util_has_song_ext(const char *name) {
    return name_has_song_ext(name, strlen(name));
}

bool util_has_smf_ext(const char *name) {
    return name_has_smf_ext(name, strlen(name));
}

bool util_name_has_song_ext(const char *name, size_t len) {
    return name_has_song_ext(name, len);
}

void util_with_song_ext(const char *name, char *out, size_t cap) {
    StrBuf sb;
    sb_init((&sb), out, cap);
    sb_add((&sb), name);
    if ((!util_has_song_ext(name)))
        sb_add((&sb), SONG_EXT);
}

// ---------------------------------------------------------------------------
// Paths (the SGX file API uses "A:/dir/name" or paths relative to the program)
// ---------------------------------------------------------------------------
static bool path_is_drive_absolute(const char *p) {
    return ((((p[0] != '\0') && (p[1] == ':')) &&
             (((p[0] >= 'A') && (p[0] <= 'Z')) ||
              ((p[0] >= 'a') && (p[0] <= 'z')))));
}

void path_join(char *out, size_t cap, const char *dir, const char *name) {
    if ((cap == 0))
        return;
    if (((((!dir) || (dir[0] == '\0')) || (name[0] == '/')) ||
         path_is_drive_absolute(name))) {
        StrBuf sb;
        sb_init((&sb), out, cap);
        sb_add((&sb), name);
        return;
    }
    StrBuf sb;
    sb_init((&sb), out, cap);
    sb_add((&sb), dir);
    const size_t n = sb.len;
    if ((((n > 0) && (sb.buf[(n - 1)] != '/')) && (sb.buf[(n - 1)] != '\\')))
        sb_add((&sb), "/");
    sb_add((&sb), name);
}

static void path_strip_trailing(char *p) {
    size_t n = strlen(p);
    while (((n > 1) && ((p[(n - 1)] == '/') || (p[(n - 1)] == '\\')))) {
        // Keep "A:/" (and the root slash).
        if (((n == 3) && (p[1] == ':')))
            break;
        if (((n == 1) && (p[0] == '/')))
            break;
        p[(--n)] = '\0';
    }
}

void path_parent(const char *path, char *out, size_t cap) {
    if ((cap == 0))
        return;
    char tmp[TRK_PATH_MAX];
    StrBuf sb;
    sb_init((&sb), tmp, sizeof tmp);
    sb_add((&sb), (path ? path : ""));
    for (size_t i = 0; (i < sb.len); (i++)) {
        if ((tmp[i] == '\\'))
            tmp[i] = '/';
    }
    path_strip_trailing(tmp);

    const bool drive = path_is_drive_absolute(tmp);
    size_t cut = (size_t)-1;
    for (size_t i = strlen(tmp); (i > 0); (i--)) {
        if ((tmp[(i - 1)] == '/')) {
            cut = ((i - 1));
            break;
        }
    }
    StrBuf o;
    sb_init((&o), out, cap);
    if (drive) {
        if (((cut == (size_t)-1) || (cut <= 2))) {
            sb_add((&o), "A:/");
            out[0] = tmp[0];
            out[1] = ':';
            out[2] = '/';
            out[3] = '\0';
        } else {
            for (size_t i = 0; (i < cut); (i++)) {
                char c[2] = {tmp[i], '\0'};
                sb_add((&o), c);
            }
        }
    } else {
        if ((cut == (size_t)-1)) {
            sb_add((&o), ".");
        } else if ((cut == 0)) {
            sb_add((&o), "/");
        } else {
            for (size_t i = 0; (i < cut); (i++)) {
                char c[2] = {tmp[i], '\0'};
                sb_add((&o), c);
            }
        }
    }
}

void path_basename(const char *path, char *out, size_t cap) {
    if ((cap == 0))
        return;
    char tmp[TRK_PATH_MAX];
    StrBuf sb;
    sb_init((&sb), tmp, sizeof tmp);
    sb_add((&sb), (path ? path : ""));
    for (size_t i = 0; (i < sb.len); (i++)) {
        if ((tmp[i] == '\\'))
            tmp[i] = '/';
    }
    path_strip_trailing(tmp);
    const char *base = strrchr(tmp, '/');
    base = ((base ? (base + 1) : tmp));
    StrBuf o;
    sb_init((&o), out, cap);
    sb_add((&o), base);
}

void path_dirname(const char *path, char *out, size_t cap) {
    path_parent(path, out, cap);
}
