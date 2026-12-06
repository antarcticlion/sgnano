// smf2vgm の引数（scripts/smf2vgm.py と同じ名前）。ホストの試しと実機の SGX が使う
#include "s2v_args.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char USAGE[] =
    "usage: smf2vgm in.mid out.vgz [options]\n"
    "  --chip c352|c140|segapcm|auto|ym2151   (default c352; auto = segapcm if <= 14 voices)\n"
    "  --sf2 FILE        SoundFont 2 (repeatable, up to 4)\n"
    "  --title T  --author A  --loop  --tail SEC (default 2.0)\n"
    "  --compact         1 layer, resample to 64KB, 64 banks\n"
    "  --layers N  --max-sample BYTES  --resample  --max-banks N\n"
    "  --no-layer-gain      do not add the dropped layers' volume to the kept ones\n"
    "  --rom-budget BYTES   total sample size; over it, samples are decimated (not cut),\n"
    "                       the ones played high above their root first\n"
    "  --env-ms MS (3)  --env-max-ms MS (50)  --volume-step N (1)\n"
    "  --level N         gzip effort 1..4095 (default 128)\n"
    "output: .vgz is gzip, anything else is a plain .vgm\n";

const char *s2v_usage(void) {
    return USAGE;
}

void s2v_args_init(s2v_args_t *a) {
    memset(a, 0, sizeof *a);
    s2v_default_opts((&a->o));
}

int s2v_parse_args(int argc, char **argv, s2v_args_t *a, char *err, size_t n) {
    s2v_args_init(a);
    const int r = s2v_parse_more(argc, argv, 1, true, a, err, n);
    if ((((!r) && (!a->help)) && (!a->in))) {
        snprintf(err, n, "no input file");
        return -1;
    }
    return r;
}

// 続けて読む（設定ファイルの引数の上にコマンドの引数を重ねる）。files = ファイルの名前を受ける。--sf2 は後から来た並びで置き換える
int s2v_parse_more(int argc, char **argv, int first, bool files, s2v_args_t *a,
                   char *err, size_t n) {
    unsigned npos = ((a->in ? (a->out ? 2u : 1u) : 0u));
    bool sf_reset = false;
    for (int i = first; (i < argc); (i++)) {
        const char *s = argv[i];
        const char *v = ((((i + 1) < argc) ? argv[(i + 1)] : NULL));
#define NEED()                                                                 \
    do {                                                                       \
        if (!v) {                                                              \
            snprintf(err, n, "%s needs a value", s);                           \
            return -1;                                                         \
        }                                                                      \
        i++;                                                                   \
    } while (0)
        if ((!strcmp(s, "--chip"))) {
            NEED();
            if ((!strcmp(v, "c352")))
                a->o.chip = S2V_C352;
            else if ((!strcmp(v, "c140")))
                a->o.chip = S2V_C140;
            else if ((!strcmp(v, "segapcm")))
                a->o.chip = S2V_SEGAPCM;
            else if ((!strcmp(v, "auto")))
                a->o.chip = S2V_AUTO;
            else if ((!strcmp(v, "ym2151")))
                a->o.chip = S2V_YM2151;
            else {
                snprintf(err, n, "unknown chip: %s", v);
                return -1;
            }
        } else if ((!strcmp(s, "--sf2"))) {
            NEED();
            if ((!sf_reset)) {
                a->o.nsf2 = 0;
                sf_reset = true;
            }
            if ((a->o.nsf2 >= S2V_MAX_SF2)) {
                snprintf(err, n, "too many --sf2 (max %d)", S2V_MAX_SF2);
                return -1;
            }
            a->o.sf2[(a->o.nsf2++)] = v;
        } else if ((!strcmp(s, "--title"))) {
            NEED();
            a->o.title = v;
        } else if ((!strcmp(s, "--author"))) {
            NEED();
            a->o.author = v;
        } else if ((!strcmp(s, "--date"))) {
            NEED();
            a->o.date = v;
        } else if ((!strcmp(s, "--converter"))) {
            NEED();
            a->o.converter = v;
        } else if ((!strcmp(s, "--loop")))
            a->o.loop = true;
        else if ((!strcmp(s, "--tail"))) {
            NEED();
            a->o.tail = atof(v);
        } else if ((!strcmp(s, "--compact")))
            a->o.compact = true;
        else if ((!strcmp(s, "--layers"))) {
            NEED();
            a->o.layers = atoi(v);
        } else if ((!strcmp(s, "--max-sample"))) {
            NEED();
            a->o.max_sample = atoi(v);
        } else if ((!strcmp(s, "--resample")))
            a->o.resample = true;
        else if ((!strcmp(s, "--max-banks"))) {
            NEED();
            a->o.max_banks = atoi(v);
        } else if ((!strcmp(s, "--rom-budget"))) {
            NEED();
            a->o.rom_budget = atoi(v);
        } else if ((!strcmp(s, "--no-layer-gain")))
            a->o.no_layer_gain = true;
        else if ((!strcmp(s, "--env-ms"))) {
            NEED();
            a->o.env_ms = atof(v);
        } else if ((!strcmp(s, "--env-max-ms"))) {
            NEED();
            a->o.env_max_ms = atof(v);
        } else if ((!strcmp(s, "--volume-step"))) {
            NEED();
            a->o.volume_step = atoi(v);
        } else if ((!strcmp(s, "--level"))) {
            NEED();
            a->level = atoi(v);
        } else if (((!strcmp(s, "-h")) || (!strcmp(s, "--help")))) {
            a->help = true;
            return 0;
        } else if (((s[0] == '-') && (s[1] == '-'))) {
            snprintf(err, n, "unknown option: %s", s);
            return -1;
        } else if ((!files)) {
            snprintf(err, n, "unexpected word: %s", s);
            return -1;
        } else if ((npos == 0)) {
            a->in = s;
            npos++;
        } else if ((npos == 1)) {
            a->out = s;
            npos++;
        } else {
            snprintf(err, n, "too many file names: %s", s);
            return -1;
        }
#undef NEED
    }
    return 0;
}

bool s2v_out_is_gz(const char *path) {
    const size_t l = strlen(path);
    return (((l >= 4) && ((!strcmp(((path + l) - 4), ".vgz")) ||
                          (!strcmp(((path + l) - 4), ".VGZ")))));
}
