// ユーザー辞書（編集画面から足せる語）。S: の user.tsv に保存する。
#include "sgime_internal.h"

static void user_entry_free(sgime_t *ime, sgime_user_entry_t *e) {
    if (e->reading)
        ime->alloc.free(ime->alloc.ctx, e->reading);
    if (e->surface)
        ime->alloc.free(ime->alloc.ctx, e->surface);
    if (e->kana)
        ime->alloc.free(ime->alloc.ctx, e->kana);
    memset(e, 0, sizeof *e);
}

bool sgime_user_init(sgime_t *ime) {
    ime->users = NULL;
    ime->n_users = ((ime->cap_users = 0));
    ime->user_dirty = false;
    return true;
}

void sgime_user_dispose(sgime_t *ime) {
    if ((!ime))
        return;
    for (uint32_t i = 0; (i < ime->n_users); (i++))
        user_entry_free(ime, (&ime->users[i]));
    if (ime->users)
        ime->alloc.free(ime->alloc.ctx, ime->users);
    ime->users = NULL;
    ime->n_users = ((ime->cap_users = 0));
}

void sgime_user_clear_internal(sgime_t *ime) {
    for (uint32_t i = 0; (i < ime->n_users); (i++))
        user_entry_free(ime, (&ime->users[i]));
    ime->n_users = 0;
    ime->user_dirty = true;
}

static int user_cost_value(int cost, int fallback) {
    if ((cost <= 0))
        cost = (((fallback > 0) ? fallback : SGIME_USER_COST_DEFAULT));
    if ((cost < SGIME_USER_COST_MIN))
        cost = SGIME_USER_COST_MIN;
    if ((cost > SGIME_USER_COST_MAX))
        cost = SGIME_USER_COST_MAX;
    return cost;
}

static uint8_t find_class_by_pos(const sgime_dict_t *dict, const char *pos) {
    if (((!dict) || (!pos)))
        return ((dict ? (uint8_t)dict->unknown_class : 0));
    size_t n = strlen(pos);
    for (uint32_t i = 0; (i < dict->n_classes); (i++)) {
        const char *name = sgime_dict_class_name_of(dict, (uint8_t)i);
        if (((strncmp(name, pos, n) == 0) &&
             ((name[n] == '\0') || (name[n] == '/'))))
            return (uint8_t)i;
    }
    return (uint8_t)dict->unknown_class;
}

int sgime_user_add_internal(sgime_t *ime, const char *reading,
                            const char *surface, const char *pos, int cost) {
    if ((((!ime) || (!reading)) || (!surface)))
        return SGIME_ERR_ARGUMENT;
    size_t rlen = strlen(reading), slen = strlen(surface);
    if (((((rlen == 0) || (rlen > 72)) || (slen == 0)) || (slen > 64)))
        return SGIME_ERR_ARGUMENT;
    uint8_t kana[32];
    int klen = sgime_kana_encode(reading, rlen, kana, sizeof kana);
    if (((klen <= 0) || (klen > 24)))
        return SGIME_ERR_ARGUMENT;

    // 同じ (読み, 表記) があれば、コストだけ更新する。
    for (uint32_t i = 0; (i < ime->n_users); (i++)) {
        sgime_user_entry_t *e = (&ime->users[i]);
        if (((((e->kana_len == (uint8_t)klen) &&
               (memcmp(e->kana, kana, (size_t)klen) == 0)) &&
              (strlen(e->surface) == slen)) &&
             (memcmp(e->surface, surface, slen) == 0))) {
            e->cost = (int16_t)user_cost_value(cost, e->cost);
            e->class_id = find_class_by_pos(ime->dict, pos);
            ime->user_dirty = true;
            return (int)i;
        }
    }
    if ((ime->n_users >= ime->cap_users)) {
        uint32_t ncap = ((ime->cap_users ? (ime->cap_users * 2) : 32));
        sgime_user_entry_t *nu = (sgime_user_entry_t *)ime->alloc.alloc(
            ime->alloc.ctx, ((size_t)ncap * sizeof *nu));
        if ((!nu))
            return SGIME_ERR_MEMORY;
        if (ime->users) {
            memcpy(nu, ime->users, ((size_t)ime->n_users * sizeof *nu));
            ime->alloc.free(ime->alloc.ctx, ime->users);
        }
        ime->users = nu;
        ime->cap_users = ncap;
    }
    sgime_user_entry_t *e = (&ime->users[ime->n_users]);
    memset(e, 0, sizeof *e);
    e->reading = (char *)ime->alloc.alloc(ime->alloc.ctx, (rlen + 1));
    e->surface = (char *)ime->alloc.alloc(ime->alloc.ctx, (slen + 1));
    e->kana = (uint8_t *)ime->alloc.alloc(ime->alloc.ctx, (size_t)klen);
    if ((((!e->reading) || (!e->surface)) || (!e->kana))) {
        user_entry_free(ime, e);
        return SGIME_ERR_MEMORY;
    }
    memcpy(e->reading, reading, (rlen + 1));
    memcpy(e->surface, surface, (slen + 1));
    memcpy(e->kana, kana, (size_t)klen);
    e->kana_len = (uint8_t)klen;
    e->class_id = find_class_by_pos(ime->dict, pos);
    e->cost = (int16_t)user_cost_value(cost, SGIME_USER_COST_DEFAULT);
    ime->user_dirty = true;
    return (int)(ime->n_users++);
}

int sgime_user_match(const sgime_t *ime, const uint8_t *kana, uint32_t len,
                     const sgime_user_entry_t **out, uint32_t max) {
    if (((!ime) || (!kana)))
        return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; (i < ime->n_users); (i++)) {
        const sgime_user_entry_t *e = (&ime->users[i]);
        if (((e->kana_len <= len) &&
             (memcmp(kana, e->kana, e->kana_len) == 0))) {
            if ((out && (n < max)))
                out[n] = e;
            n++;
        }
    }
    return (int)n;
}

static int parse_int(const char *s) {
    int v = 0, neg = 0;
    if ((!s))
        return 0;
    if (((*s) == '-')) {
        neg = 1;
        s++;
    }
    while ((((*s) >= '0') && ((*s) <= '9'))) {
        v = (((v * 10) + ((*s) - '0')));
        s++;
    }
    return ((neg ? (-v) : v));
}

static int u32_to_dec(char *out, int v) {
    char tmp[16];
    int n = 0;
    unsigned u = (((v < 0) ? 0u : (unsigned)v));
    if ((u == 0))
        tmp[(n++)] = '0';
    while (u) {
        tmp[(n++)] = (char)('0' + (u % 10));
        u /= 10;
    }
    for (int i = 0; (i < n); (i++))
        out[i] = tmp[((n - 1) - i)];
    out[n] = '\0';
    return n;
}

int sgime_user_load_io(sgime_t *ime) {
    if ((((!ime) || (!ime->io)) || (!ime->io->read)))
        return SGIME_ERR_IO;
    size_t size = 0;
    int r = ime->io->read(ime->io->ctx, ime->user_path, NULL, 0, (&size));
    if ((r == -1))
        return SGIME_OK;
    if ((((r != 0) || (size == 0)) || (size > (512u * 1024u))))
        return SGIME_ERR_IO;
    char *buf = (char *)ime->alloc.alloc(ime->alloc.ctx, (size + 1));
    if ((!buf))
        return SGIME_ERR_MEMORY;
    size_t got = 0;
    r = ime->io->read(ime->io->ctx, ime->user_path, buf, size, (&got));
    if (((r != 0) || (got < size))) {
        ime->alloc.free(ime->alloc.ctx, buf);
        return SGIME_ERR_IO;
    }
    buf[got] = '\0';
    sgime_user_clear_internal(ime);
    char *p = buf;
    while ((*p)) {
        char *nl = strchr(p, '\n');
        if (nl)
            *nl = '\0';
        if (((*p) != '#')) {
            char *cols[4] = {0};
            int nc = 0;
            char *q = p;
            cols[(nc++)] = q;
            while (((*q) && (nc < 4))) {
                if (((*q) == '\t')) {
                    *q = '\0';
                    cols[(nc++)] = ((q + 1));
                }
                q++;
            }
            if ((nc >= 2)) {
                int cost = (((nc >= 4) ? parse_int(cols[3]) : 0));
                sgime_user_add_internal(ime, cols[0], cols[1],
                                        ((nc >= 3) ? cols[2] : NULL), cost);
            }
        }
        if ((!nl))
            break;
        p = ((nl + 1));
    }
    ime->alloc.free(ime->alloc.ctx, buf);
    ime->user_dirty = false;
    return SGIME_OK;
}

int sgime_user_save_io(sgime_t *ime) {
    if ((((!ime) || (!ime->io)) || (!ime->io->write)))
        return SGIME_ERR_IO;
    sgime_buf_t b;
    sgime_buf_init((&b));
    const char *head = "# sgnanoime user dictionary\n"
                       "# reading<TAB>surface<TAB>pos<TAB>cost\n";
    if ((!sgime_buf_append(ime, (&b), head, strlen(head)))) {
        sgime_buf_free(ime, (&b));
        return SGIME_ERR_MEMORY;
    }
    for (uint32_t i = 0; (i < ime->n_users); (i++)) {
        const sgime_user_entry_t *e = (&ime->users[i]);
        const char *pos = sgime_dict_class_name_of(ime->dict, e->class_id);
        char cost[16];
        int cn = u32_to_dec(cost, e->cost);
        if (((((((((!sgime_buf_append(ime, (&b), e->reading,
                                      strlen(e->reading))) ||
                   (!sgime_buf_append(ime, (&b), "\t", 1))) ||
                  (!sgime_buf_append(ime, (&b), e->surface,
                                     strlen(e->surface)))) ||
                 (!sgime_buf_append(ime, (&b), "\t", 1))) ||
                (!sgime_buf_append(ime, (&b), pos, strlen(pos)))) ||
               (!sgime_buf_append(ime, (&b), "\t", 1))) ||
              (!sgime_buf_append(ime, (&b), cost, (size_t)cn))) ||
             (!sgime_buf_append(ime, (&b), "\n", 1)))) {
            sgime_buf_free(ime, (&b));
            return SGIME_ERR_MEMORY;
        }
    }
    if (ime->io->mkdir) {
        char dir[128];
        size_t n = strlen(ime->user_path);
        if ((n >= sizeof dir))
            n = ((sizeof dir - 1));
        memcpy(dir, ime->user_path, n);
        dir[n] = '\0';
        char *slash = strrchr(dir, '/');
        if (slash) {
            if ((slash == dir))
                slash[1] = '\0';
            else
                *slash = '\0';
            ime->io->mkdir(ime->io->ctx, dir);
        }
    }
    int r = ime->io->write(ime->io->ctx, ime->user_path, b.p, b.len);
    sgime_buf_free(ime, (&b));
    if ((r != 0))
        return SGIME_ERR_IO;
    ime->user_dirty = false;
    return SGIME_OK;
}

int sgime_user_load(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if ((!sgime_lang_is_ja(ime)))
        return SGIME_ERR_UNSUPPORTED;
    int r = sgime_user_load_io(ime);
    ime->last_error = r;
    return r;
}

int sgime_user_save(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if ((!sgime_lang_is_ja(ime)))
        return SGIME_ERR_UNSUPPORTED;
    int r = sgime_user_save_io(ime);
    ime->last_error = r;
    return r;
}

int sgime_user_add(sgime_t *ime, const char *reading, const char *surface,
                   const char *pos, int cost) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if (((!sgime_lang_is_ja(ime)) || (!ime->dict)))
        return SGIME_ERR_UNSUPPORTED;
    int r = sgime_user_add_internal(ime, reading, surface, pos, cost);
    if ((r < 0))
        ime->last_error = r;
    return r;
}

int sgime_user_remove(sgime_t *ime, int index) {
    if ((((!ime) || (index < 0)) || (index >= (int)ime->n_users)))
        return SGIME_ERR_ARGUMENT;
    if ((!sgime_lang_is_ja(ime)))
        return SGIME_ERR_UNSUPPORTED;
    user_entry_free(ime, (&ime->users[index]));
    if ((((uint32_t)index + 1) < ime->n_users))
        memmove((&ime->users[index]), (&ime->users[(index + 1)]),
                ((size_t)((ime->n_users - (uint32_t)index) - 1) *
                 sizeof *ime->users));
    ime->n_users--;
    ime->user_dirty = true;
    return SGIME_OK;
}

void sgime_user_clear(sgime_t *ime) {
    if ((ime && sgime_lang_is_ja(ime)))
        sgime_user_clear_internal(ime);
}

int sgime_user_count(const sgime_t *ime) {
    return ((sgime_lang_is_ja(ime) ? (int)ime->n_users : 0));
}

const char *sgime_user_reading(const sgime_t *ime, int index) {
    if ((((!sgime_lang_is_ja(ime)) || (index < 0)) ||
         (index >= (int)ime->n_users)))
        return NULL;
    return ime->users[index].reading;
}

const char *sgime_user_surface(const sgime_t *ime, int index) {
    if ((((!sgime_lang_is_ja(ime)) || (index < 0)) ||
         (index >= (int)ime->n_users)))
        return NULL;
    return ime->users[index].surface;
}

int sgime_user_cost(const sgime_t *ime, int index) {
    if ((((!sgime_lang_is_ja(ime)) || (index < 0)) ||
         (index >= (int)ime->n_users)))
        return 0;
    return ime->users[index].cost;
}

const char *sgime_user_pos(const sgime_t *ime, int index) {
    if ((((!sgime_lang_is_ja(ime)) || (index < 0)) ||
         (index >= (int)ime->n_users)))
        return "";
    return sgime_dict_class_name_of(ime->dict, ime->users[index].class_id);
}
