/*
 * program.c - program storage, labels, LIST, and host-file LOAD/SAVE
 *
 * REPL programs keep their user line number as the internal execution order.
 * File-loaded programs may omit line numbers; every file line then receives
 * an internal 10,20,30,... order while explicit line numbers and labels are
 * kept as reference targets (QuickBASIC style).
 */
#include "sgbasic/compiler.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static void prog_oom(void) {
    fprintf(stderr, "SG BASIC: out of memory\n");
    abort();
}

static void prog_renum_error(void) {
    fprintf(stderr, "SG BASIC: RENUM range overflow\n");
    abort();
}

Program *program_new(void) {
    Program *p = calloc(1, sizeof(*p));
    return p;
}

void program_free(Program *p) {
    if ((!p))
        return;
    prog_clear(p);
    free(p);
}

static bool grow_lines(Program *p) {
    if ((p->nlines < p->lcap))
        return true;
    int cap = ((p->lcap ? (p->lcap * 2) : 64));
    BLine *np = realloc(p->lines, ((size_t)cap * sizeof(*np)));
    if ((!np))
        return false;
    p->lines = np;
    p->lcap = cap;
    return true;
}

static bool grow_labels(Program *p) {
    if ((p->nlabels < p->lblcap))
        return true;
    int cap = ((p->lblcap ? (p->lblcap * 2) : 32));
    Label *np = realloc(p->labels, ((size_t)cap * sizeof(*np)));
    if ((!np))
        return false;
    p->labels = np;
    p->lblcap = cap;
    return true;
}

static void upper_name(char *dst, const char *src, size_t cap) {
    size_t i = 0;
    while ((src[i] && ((i + 1) < cap))) {
        dst[i] = (char)toupper((unsigned char)src[i]);
        i++;
    }
    dst[i] = 0;
}

void label_set(Program *p, const char *name, uint16_t number) {
    char up[BASIC_MAX_NAME + 1];
    upper_name(up, name, sizeof(up));
    for (int i = 0; (i < p->nlabels); (i++)) {
        if ((!strcmp(p->labels[i].name, up))) {
            p->labels[i].number = number;
            return;
        }
    }
    if ((!grow_labels(p)))
        return;
    snprintf(p->labels[p->nlabels].name, sizeof(p->labels[p->nlabels].name),
             "%s", up);
    p->labels[p->nlabels].number = number;
    p->nlabels++;
}

int label_find(Program *p, const char *name) {
    char up[BASIC_MAX_NAME + 1];
    upper_name(up, name, sizeof(up));
    for (int i = 0; (i < p->nlabels); (i++))
        if ((!strcmp(p->labels[i].name, up)))
            return p->labels[i].number;
    return -1;
}

void labels_clear(Program *p) {
    free(p->labels);
    p->labels = NULL;
    p->nlabels = 0;
    p->lblcap = 0;
}

void labels_rebuild(Program *p) {
    labels_clear(p);
    for (int i = 0; (i < p->nlines); (i++))
        if (p->lines[i].label[0])
            label_set(p, p->lines[i].label, p->lines[i].number);
}

int prog_line_index_internal(const Program *p, uint16_t number) {
    int lo = 0, hi = ((p->nlines - 1));
    while ((lo <= hi)) {
        int mid = ((lo + ((hi - lo) / 2)));
        if ((p->lines[mid].number == number))
            return mid;
        if ((p->lines[mid].number < number))
            lo = ((mid + 1));
        else
            hi = ((mid - 1));
    }
    return -1;
}

int prog_line_index_exact(const Program *p, uint16_t number) {
    for (int i = 0; (i < p->nlines); (i++))
        if ((p->lines[i].source_number == number))
            return i;
    return prog_line_index_internal(p, number);
}

int prog_line_index_ge(const Program *p, uint16_t number) {
    int lo = 0, hi = p->nlines;
    while ((lo < hi)) {
        int mid = ((lo + ((hi - lo) / 2)));
        if ((p->lines[mid].number < number))
            lo = ((mid + 1));
        else
            hi = mid;
    }
    return lo;
}

static void set_line(Program *p, int idx, uint16_t number,
                     uint16_t source_number, const char *label,
                     const byte *text, size_t len) {
    byte *copy = malloc((len + 1));
    if ((!copy))
        prog_oom();
    memcpy(copy, text, len);
    copy[len] = 0;
    free(p->lines[idx].text);
    p->lines[idx].number = number;
    p->lines[idx].source_number = source_number;
    snprintf(p->lines[idx].label, sizeof(p->lines[idx].label), "%s",
             (label ? label : ""));
    p->lines[idx].text = copy;
    p->lines[idx].len = len;
}

void prog_insert(Program *p, uint16_t number, const byte *text, size_t len) {
    int idx = -1;
    for (int i = 0; (i < p->nlines); (i++)) {
        if ((p->lines[i].source_number == number)) {
            idx = i;
            break;
        }
    }

    if ((idx >= 0)) {
        uint16_t internal = p->lines[idx].number;
        set_line(p, idx, internal, number, "", text, len);
        labels_rebuild(p);
        return;
    }

    if ((!grow_lines(p)))
        prog_oom();

    uint16_t internal = number;
    bool collision = false;
    int max_internal = 0;
    for (int i = 0; (i < p->nlines); (i++)) {
        if ((p->lines[i].number == internal))
            collision = true;
        if ((p->lines[i].number > max_internal))
            max_internal = p->lines[i].number;
    }
    if (collision) {
        if (((max_internal + 10) > BASIC_MAX_LINENO))
            prog_renum_error();
        internal = (uint16_t)(max_internal + 10);
    }

    idx = prog_line_index_ge(p, internal);
    memmove((&p->lines[(idx + 1)]), (&p->lines[idx]),
            ((size_t)(p->nlines - idx) * sizeof(BLine)));
    memset((&p->lines[idx]), 0, sizeof(BLine));
    p->nlines++;
    set_line(p, idx, internal, number, "", text, len);
    labels_rebuild(p);
}

void prog_append(Program *p, uint16_t number, uint16_t source_number,
                 const char *label, const byte *text, size_t len) {
    if ((!grow_lines(p)))
        prog_oom();
    int idx = (p->nlines++);
    memset((&p->lines[idx]), 0, sizeof(BLine));
    set_line(p, idx, number, source_number, label, text, len);
    if ((label && label[0]))
        label_set(p, label, number);
}

bool prog_delete(Program *p, uint16_t number) {
    int idx = prog_line_index_exact(p, number);
    if ((idx < 0))
        return false;
    free(p->lines[idx].text);
    memmove((&p->lines[idx]), (&p->lines[(idx + 1)]),
            ((size_t)((p->nlines - idx) - 1) * sizeof(BLine)));
    p->nlines--;
    labels_rebuild(p);
    return true;
}

void prog_delete_range(Program *p, int start, int end) {
    if ((start > end)) {
        int t = start;
        start = end;
        end = t;
    }
    for (int i = (p->nlines - 1); (i >= 0); (i--)) {
        int shown = ((p->lines[i].source_number ? (int)p->lines[i].source_number
                                                : (int)p->lines[i].number));
        if (((shown < start) || (shown > end)))
            continue;
        free(p->lines[i].text);
        memmove((&p->lines[i]), (&p->lines[(i + 1)]),
                ((size_t)((p->nlines - i) - 1) * sizeof(BLine)));
        p->nlines--;
    }
    labels_rebuild(p);
}

void prog_replace_text(Program *p, int idx, const byte *text, size_t len) {
    if (((idx < 0) || (idx >= p->nlines)))
        return;
    set_line(p, idx, p->lines[idx].number, p->lines[idx].source_number,
             p->lines[idx].label, text, len);
}

void prog_renumber(Program *p, int new_start, int old_start, int inc) {
    if ((inc <= 0))
        prog_renum_error();
    if ((old_start < 0))
        old_start = 0;

    int (*map)[2] = malloc(((size_t)(p->nlines + 1) * sizeof(*map)));
    if ((!map))
        prog_oom();
    int nmap = 0;
    int next = new_start;
    bool any_unnumbered = false;

    for (int i = 0; (i < p->nlines); (i++)) {
        int old = p->lines[i].source_number;
        if ((old == 0))
            any_unnumbered = true;
        if (((old == 0) || (old < old_start)))
            continue;
        if ((next > BASIC_MAX_LINENO))
            prog_renum_error();
        map[nmap][0] = old;
        map[nmap][1] = next;
        nmap++;
        next += inc;
    }
    if ((nmap == 0)) {
        free(map);
        return;
    }

    for (int i = 0; (i < p->nlines); (i++)) {
        size_t nlen = 0;
        byte *nt = line_renumber(p->lines[i].text, p->lines[i].len,
                                 (const int (*)[2])map, nmap, (&nlen));
        if ((!nt))
            prog_oom();
        free(p->lines[i].text);
        p->lines[i].text = nt;
        p->lines[i].len = nlen;
    }

    for (int i = 0; (i < p->nlines); (i++)) {
        int old = p->lines[i].source_number;
        for (int m = 0; (m < nmap); (m++)) {
            if ((old == map[m][0])) {
                p->lines[i].source_number = (uint16_t)map[m][1];
                if ((!any_unnumbered))
                    p->lines[i].number = (uint16_t)map[m][1];
                break;
            }
        }
    }
    labels_rebuild(p);
    free(map);
}

void prog_clear(Program *p) {
    for (int i = 0; (i < p->nlines); (i++))
        free(p->lines[i].text);
    free(p->lines);
    p->lines = NULL;
    p->nlines = 0;
    p->lcap = 0;
    labels_clear(p);
}

void prog_list(Program *p, VM *vm, int start, int end) {
    if ((start < 0))
        start = 0;
    if ((end > BASIC_MAX_LINENO))
        end = BASIC_MAX_LINENO;

    for (int i = 0; (i < p->nlines); (i++)) {
        BLine *ln = (&p->lines[i]);
        int shown = ln->source_number;
        if ((shown && ((shown < start) || (shown > end))))
            continue;
        if (((!shown) && (!((start == 0) && (end == BASIC_MAX_LINENO)))))
            continue;

        char *s = strndup((const char *)ln->text, ln->len);
        if ((!s))
            prog_oom();
        if (shown) {
            char num[16];
            snprintf(num, sizeof(num), "%u ", (unsigned)shown);
            vm_puts(vm, num);
        }
        if (ln->label[0]) {
            vm_puts(vm, ln->label);
            vm_puts(vm, ": ");
        }
        vm_puts(vm, s);
        vm_newline(vm);
        free(s);
    }
}

static bool target_read_all(SgTarget *target, const char *path, char **out,
                            size_t *outlen) {
    SgFile *f = target->file_open(target->ctx, path, "rb");
    if ((!f))
        return false;
    size_t cap = 4096, n = 0;
    char *buf = malloc((cap + 1));
    if ((!buf)) {
        target->file_close(target->ctx, f);
        return false;
    }
    for (;;) {
        if (((n + 4096) > cap)) {
            size_t nc = ((cap * 2));
            char *p = realloc(buf, (nc + 1));
            if ((!p)) {
                free(buf);
                target->file_close(target->ctx, f);
                return false;
            }
            buf = p;
            cap = nc;
        }
        size_t got = target->file_read(target->ctx, f, (buf + n), (cap - n));
        if ((!got))
            break;
        n += got;
    }
    target->file_close(target->ctx, f);
    buf[n] = 0;
    *out = buf;
    *outlen = n;
    return true;
}

static bool target_put_str(SgTarget *target, SgFile *f, const char *s) {
    size_t n = strlen(s);
    return ((target->file_write(target->ctx, f, s, n) == n));
}

bool prog_save_ascii(Program *p, SgTarget *target, const char *path) {
    SgFile *f = target->file_open(target->ctx, path, "wb");
    if ((!f))
        return false;
    bool ok = true;
    for (int i = 0; ((i < p->nlines) && ok); (i++)) {
        BLine *ln = (&p->lines[i]);
        char *s = strndup((const char *)ln->text, ln->len);
        if ((!s)) {
            ok = false;
            break;
        }
        if (ln->source_number) {
            char num[16];
            snprintf(num, sizeof(num), "%u ", (unsigned)ln->source_number);
            ok = target_put_str(target, f, num);
        }
        if ((ok && ln->label[0])) {
            ok = ((target_put_str(target, f, ln->label) &&
                   target_put_str(target, f, ": ")));
        }
        if (ok)
            ok = ((target_put_str(target, f, s) &&
                   target_put_str(target, f, "\n")));
        free(s);
    }
    if ((target->file_close(target->ctx, f) != 0))
        ok = false;
    return ok;
}

typedef struct {
    uint16_t source;
    char label[BASIC_MAX_NAME + 1];
    char *text;
} LoadLine;

static bool parse_load_line(char *line, LoadLine *out) {
    char *p = line;
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    if ((!(*p)))
        return false;

    out->source = 0;
    out->label[0] = 0;
    if (isdigit((unsigned char)(*p))) {
        unsigned long n = strtoul(p, (&p), 10);
        if ((n > BASIC_MAX_LINENO))
            return false;
        out->source = (uint16_t)n;
        while ((((*p) == ' ') || ((*p) == '\t')))
            p++;
    }

    if ((isalpha((unsigned char)(*p)) || ((*p) == '_'))) {
        char *q = p;
        size_t n = 0;
        while ((((isalnum((unsigned char)(*q)) || ((*q) == '.')) ||
                 ((*q) == '_')) &&
                (n < BASIC_MAX_NAME))) {
            out->label[(n++)] = (char)toupper((unsigned char)(*q));
            q++;
        }
        if (((*q) == ':')) {
            out->label[n] = 0;
            p = ((q + 1));
            while ((((*p) == ' ') || ((*p) == '\t')))
                p++;
        } else {
            out->label[0] = 0;
        }
    }

    out->text = p;
    return true;
}

bool prog_load_ascii(Program *p, SgTarget *target, const char *path) {
    char *data = NULL;
    size_t dlen = 0;
    if ((!target_read_all(target, path, (&data), (&dlen))))
        return false;

    LoadLine *lines = NULL;
    int n = 0, cap = 0;
    bool ok = true;
    bool all_numbered = true;

    char *lineptr = data;
    while ((lineptr < (data + dlen))) {
        char *nl = memchr(lineptr, '\n', (size_t)((data + dlen) - lineptr));
        if (nl)
            *nl = 0;
        size_t got = strlen(lineptr);
        while (((got > 0) &&
                ((lineptr[(got - 1)] == '\n') || (lineptr[(got - 1)] == '\r'))))
            lineptr[(--got)] = 0;
        LoadLine ll;
        if (parse_load_line(lineptr, (&ll))) {
            if ((n >= cap)) {
                int nc = ((cap ? (cap * 2) : 64));
                LoadLine *lp = realloc(lines, ((size_t)nc * sizeof(LoadLine)));
                if ((!lp)) {
                    ok = false;
                    break;
                }
                lines = lp;
                cap = nc;
            }
            lines[n].source = ll.source;
            snprintf(lines[n].label, sizeof(lines[n].label), "%s", ll.label);
            lines[n].text = strdup(ll.text);
            if ((!lines[n].text)) {
                ok = false;
                break;
            }
            if ((ll.source == 0))
                all_numbered = false;
            n++;
        }
        if ((!nl))
            break;
        lineptr = ((nl + 1));
    }
    free(data);
    if ((!ok)) {
        for (int i = 0; (i < n); (i++))
            free(lines[i].text);
        free(lines);
        return false;
    }

    prog_clear(p);
    if (all_numbered) {
        for (int i = 0; (i < n); (i++)) {
            byte *tok = NULL;
            size_t tlen = 0;
            line_normalize(lines[i].text, strlen(lines[i].text), (&tok),
                           (&tlen));
            if ((!tok)) {
                ok = false;
                break;
            }
            int idx = prog_line_index_exact(p, lines[i].source);
            if (((idx >= 0) &&
                 (p->lines[idx].source_number == lines[i].source))) {
                free(tok);
                ok = false;
                break;
            }
            prog_insert(p, lines[i].source, tok, tlen);
            free(tok);
            idx = prog_line_index_exact(p, lines[i].source);
            if ((lines[i].label[0] && (idx >= 0))) {
                snprintf(p->lines[idx].label, sizeof(p->lines[idx].label), "%s",
                         lines[i].label);
                label_set(p, lines[i].label, p->lines[idx].number);
            }
        }
    } else {
        for (int i = 0; (i < n); (i++)) {
            byte *tok = NULL;
            size_t tlen = 0;
            line_normalize(lines[i].text, strlen(lines[i].text), (&tok),
                           (&tlen));
            if ((!tok)) {
                ok = false;
                break;
            }
            uint16_t internal = (uint16_t)((i + 1) * 10);
            prog_append(p, internal, lines[i].source, lines[i].label, tok,
                        tlen);
            free(tok);
        }
    }

    for (int i = 0; (i < n); (i++))
        free(lines[i].text);
    free(lines);
    if ((!ok))
        prog_clear(p);
    return ok;
}

bool prog_merge_ascii(Program *p, SgTarget *target, const char *path) {
    char *data = NULL;
    size_t dlen = 0;
    if ((!target_read_all(target, path, (&data), (&dlen))))
        return false;

    LoadLine *lines = NULL;
    int n = 0, cap = 0;
    bool ok = true;

    char *lineptr = data;
    while ((lineptr < (data + dlen))) {
        char *nl = memchr(lineptr, '\n', (size_t)((data + dlen) - lineptr));
        if (nl)
            *nl = 0;
        size_t got = strlen(lineptr);
        while (((got > 0) &&
                ((lineptr[(got - 1)] == '\n') || (lineptr[(got - 1)] == '\r'))))
            lineptr[(--got)] = 0;
        LoadLine ll;
        if (parse_load_line(lineptr, (&ll))) {
            if ((n >= cap)) {
                int nc = ((cap ? (cap * 2) : 64));
                LoadLine *lp = realloc(lines, ((size_t)nc * sizeof(LoadLine)));
                if ((!lp)) {
                    ok = false;
                    break;
                }
                lines = lp;
                cap = nc;
            }
            lines[n].source = ll.source;
            snprintf(lines[n].label, sizeof(lines[n].label), "%s", ll.label);
            lines[n].text = strdup(ll.text);
            if ((!lines[n].text)) {
                ok = false;
                break;
            }
            n++;
        }
        if ((!nl))
            break;
        lineptr = ((nl + 1));
    }
    free(data);
    if ((!ok)) {
        for (int i = 0; (i < n); (i++))
            free(lines[i].text);
        free(lines);
        return false;
    }

    bool has_unnumbered = false;
    int max_internal = 0;
    for (int i = 0; (i < p->nlines); (i++)) {
        if ((p->lines[i].source_number == 0))
            has_unnumbered = true;
        if ((p->lines[i].number > max_internal))
            max_internal = p->lines[i].number;
    }
    for (int i = 0; (i < n); (i++))
        if ((lines[i].source == 0))
            has_unnumbered = true;

    for (int i = 0; ((i < n) && ok); (i++)) {
        byte *tok = NULL;
        size_t tlen = 0;
        line_normalize(lines[i].text, strlen(lines[i].text), (&tok), (&tlen));
        if ((!tok)) {
            ok = false;
            break;
        }

        if (((lines[i].source == 0) || has_unnumbered)) {
            max_internal += 10;
            if ((max_internal > BASIC_MAX_LINENO)) {
                free(tok);
                ok = false;
                break;
            }
            prog_append(p, (uint16_t)max_internal, lines[i].source,
                        lines[i].label, tok, tlen);
        } else {
            prog_insert(p, lines[i].source, tok, tlen);
            int idx = prog_line_index_exact(p, lines[i].source);
            if (((idx >= 0) && lines[i].label[0])) {
                snprintf(p->lines[idx].label, sizeof(p->lines[idx].label), "%s",
                         lines[i].label);
                label_set(p, lines[i].label, p->lines[idx].number);
            }
        }
        free(tok);
    }

    for (int i = 0; (i < n); (i++))
        free(lines[i].text);
    free(lines);
    return ok;
}
