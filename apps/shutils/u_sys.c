// システム・プロセス・実行系 SGX コマンド群
// 2026-12-14: date, sleep, uname, id, logname, who, tty, logger, env, timeout, xargs, sh
#include "shutil.h"

#if defined(CMD_DATE) || defined(CMD_WHO)
static void utc_to_ymdhms(uint64_t sec, int *Y, int *M, int *D, int *h, int *m, int *s, int *wd) {
    uint64_t days = sec / 86400ULL;
    uint32_t rem = (uint32_t)(sec % 86400ULL);
    *h = (int)(rem / 3600u);
    *m = (int)((rem % 3600u) / 60u);
    *s = (int)(rem % 60u);
    *wd = (int)((days + 4ULL) % 7ULL); // 0=Sun
    int64_t z = (int64_t)days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int64_t y = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    *D = (int)(doy - (153u * mp + 2u) / 5u + 1u);
    *M = (int)(mp + (mp < 10u ? 3u : -9u));
    *Y = (int)(y + (*M <= 2 ? 1 : 0));
}
#endif

#if defined(CMD_DATE)
static int run_date(int argc, char **argv) {
    bool utc = false;
    const char *fmt = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-u") == 0) utc = true;
        else if (argv[i][0] == '+') fmt = argv[i] + 1;
    }
    uint64_t sec = su_utc_us() / 1000000ULL;
    uint64_t disp = utc ? sec : (sec + 9ULL * 3600ULL); // JST
    int Y, M, D, h, m, s, wd;
    utc_to_ymdhms(disp, &Y, &M, &D, &h, &m, &s, &wd);
    static const char *const wdn[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    char out[256];
    if (!fmt) {
        snprintf(out, sizeof out, "%04d-%02d-%02d %02d:%02d:%02d %s (%s)\n",
                 Y, M, D, h, m, s, utc ? "UTC" : "JST", wdn[wd]);
        su_puts(out);
        return 0;
    }
    uint32_t o = 0;
    for (const char *p = fmt; *p && o + 16u < sizeof out; p++) {
        if (*p != '%' || !p[1]) { out[o++] = *p; continue; }
        p++;
        int n = 0;
        if (*p == 'Y') n = snprintf(out + o, sizeof out - o, "%04d", Y);
        else if (*p == 'm') n = snprintf(out + o, sizeof out - o, "%02d", M);
        else if (*p == 'd') n = snprintf(out + o, sizeof out - o, "%02d", D);
        else if (*p == 'H') n = snprintf(out + o, sizeof out - o, "%02d", h);
        else if (*p == 'M') n = snprintf(out + o, sizeof out - o, "%02d", m);
        else if (*p == 'S') n = snprintf(out + o, sizeof out - o, "%02d", s);
        else if (*p == 'a') n = snprintf(out + o, sizeof out - o, "%s", wdn[wd]);
        else if (*p == 's') n = snprintf(out + o, sizeof out - o, "%llu", (unsigned long long)sec);
        else if (*p == '%') out[o++] = '%';
        else { out[o++] = '%'; out[o++] = *p; }
        if (n > 0) o += (uint32_t)n;
    }
    out[o++] = '\n';
    out[o] = '\0';
    su_out(out, o);
    return 0;
}
SU_MAIN(run_date)

#elif defined(CMD_SLEEP)
static int run_sleep(int argc, char **argv) {
    if (argc < 2) { su_err("usage: sleep SECONDS\n"); return 1; }
    double sec = strtod(argv[1], NULL);
    if (sec < 0.0) return 1;
    uint32_t total_ms = (uint32_t)(sec * 1000.0);
    uint32_t done = 0;
    while (done < total_ms && !su_stop()) {
        uint32_t step = total_ms - done;
        if (step > 50u) step = 50u;
        su_sleep_us(step * 1000u);
        done += step;
    }
    return 0;
}
SU_MAIN(run_sleep)

#elif defined(CMD_UNAME)
static int run_uname(int argc, char **argv) {
    bool s = false, n = false, r = false, v = false, m = false, o = false;
    bool any = false;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] != '-') { su_err("usage: uname [-asnrvmo]\n"); return 1; }
        for (const char *p = argv[i] + 1; *p; p++) {
            any = true;
            if (*p == 'a') s = n = r = v = m = o = true;
            else if (*p == 's') s = true;
            else if (*p == 'n') n = true;
            else if (*p == 'r') r = true;
            else if (*p == 'v') v = true;
            else if (*p == 'm' || *p == 'p') m = true;
            else if (*p == 'o') o = true;
            else { su_err("usage: uname [-asnrvmo]\n"); return 1; }
        }
    }
    if (!any) s = true;
    bool first = true;
    const char *items[6] = {
        s ? "sgnano" : NULL,
        n ? "sgnano" : NULL,
        r ? "alpha4" : NULL,
        v ? "M33BEATOS" : NULL,
        m ? "RP2350B" : NULL,
        o ? "sgnano/RP2350" : NULL,
    };
    for (int k = 0; k < 6; k++) {
        if (!items[k]) continue;
        if (!first) su_puts(" ");
        su_puts(items[k]);
        first = false;
    }
    su_puts("\n");
    return 0;
}
SU_MAIN(run_uname)

#elif defined(CMD_ID)
static int run_id(int argc, char **argv) {
    bool u = false, g = false, n = false;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-') {
            for (const char *p = argv[i] + 1; *p; p++) {
                if (*p == 'u') u = true;
                else if (*p == 'g' || *p == 'G') g = true;
                else if (*p == 'n') n = true;
            }
        }
    }
    if (u || g) {
        su_puts(n ? "sgnano\n" : "0\n");
        return 0;
    }
    su_puts("uid=0(sgnano) gid=0(sgnano) groups=0(sgnano)\n");
    return 0;
}
SU_MAIN(run_id)

#elif defined(CMD_LOGNAME)
static int run_logname(int argc, char **argv) {
    (void)argc; (void)argv;
    su_puts("sgnano\n");
    return 0;
}
SU_MAIN(run_logname)

#elif defined(CMD_WHO)
static int run_who(int argc, char **argv) {
    (void)argc; (void)argv;
    uint64_t sec = su_utc_us() / 1000000ULL + 9ULL * 3600ULL;
    int Y, M, D, h, m, s, wd;
    utc_to_ymdhms(sec, &Y, &M, &D, &h, &m, &s, &wd);
    char b[96];
    snprintf(b, sizeof b, "sgnano   tty0         %04d-%02d-%02d %02d:%02d\n", Y, M, D, h, m);
    su_puts(b);
    return 0;
}
SU_MAIN(run_who)

#elif defined(CMD_TTY)
static int run_tty(int argc, char **argv) {
    bool silent = (argc > 1 && strcmp(argv[1], "-s") == 0);
    bool tty = su_stdout_tty();
    if (!silent) su_puts(tty ? "/dev/tty0\n" : "not a tty\n");
    return tty ? 0 : 1;
}
SU_MAIN(run_tty)

#elif defined(CMD_LOGGER)
static int run_logger(int argc, char **argv) {
    const char *tag = "user";
    int i = 1;
    if (i + 1 < argc && strcmp(argv[i], "-t") == 0) {
        tag = argv[i + 1];
        i += 2;
    }
    char line[320];
    int o = snprintf(line, sizeof line, "[%s] ", tag);
    if (o < 0) o = 0;
    if (i < argc) {
        for (; i < argc && (size_t)o + 2 < sizeof line; i++) {
            int n = snprintf(line + o, sizeof line - (size_t)o, "%s%s", argv[i], (i + 1 < argc) ? " " : "");
            if (n > 0) o += n;
        }
    } else {
        uint32_t sl = 0;
        char *sb = su_read_stdin(&sl);
        if (sb) {
            uint32_t cp = (sl < sizeof line - (uint32_t)o - 2u) ? sl : (uint32_t)(sizeof line - (uint32_t)o - 2u);
            if (cp) memcpy(line + o, sb, cp);
            o += (int)cp;
            su_free(sb);
        }
    }
    if ((size_t)o + 1 < sizeof line) line[o++] = '\n';
    line[o] = '\0';
    su_log(line, (uint32_t)o);
    return 0;
}
SU_MAIN(run_logger)

#elif defined(CMD_ENV)
static int run_env(int argc, char **argv) {
    int i = 1;
    while (i < argc && (strcmp(argv[i], "-i") == 0 || strchr(argv[i], '=') != NULL)) i++;
    if (i >= argc) {
        su_puts("PATH=S:/bin S:/sbin A:/bin\nOS=sgnano\n");
        return 0;
    }
#ifdef SGX_HOST_TEST
    return 0;
#else
    char path[260];
    if (strchr(argv[i], '/') || strchr(argv[i], ':'))
        snprintf(path, sizeof path, "%s", argv[i]);
    else
        snprintf(path, sizeof path, "S:/bin/%s.sgx", argv[i]);
    int id = su_spawn(path, argc - i, (const char *const *)(argv + i));
    if (id < 0) { su_err("env: cannot spawn command\n"); return 127; }
    int rc = 0;
    sgx->program_wait(id, SGX_WAIT_FOREVER, &rc);
    return rc;
#endif
}
SU_MAIN(run_env)

#elif defined(CMD_TIMEOUT)
static int run_timeout(int argc, char **argv) {
    if (argc < 3) { su_err("usage: timeout SECONDS COMMAND [ARG...]\n"); return 125; }
    double sec = strtod(argv[1], NULL);
    if (sec < 0.0) sec = 0.0;
    uint32_t us = (uint32_t)(sec * 1000000.0);
#ifdef SGX_HOST_TEST
    (void)us;
    return 0;
#else
    char path[260];
    if (strchr(argv[2], '/') || strchr(argv[2], ':'))
        snprintf(path, sizeof path, "%s", argv[2]);
    else
        snprintf(path, sizeof path, "S:/bin/%s.sgx", argv[2]);
    int id = su_spawn(path, argc - 2, (const char *const *)(argv + 2));
    if (id < 0) { su_err("timeout: cannot spawn command\n"); return 127; }
    int rc = 0;
    if (sgx->program_wait(id, us, &rc) != 0) {
        sgx->program_stop(id);
        sgx->program_wait(id, 2000000u, &rc);
        return 124;
    }
    return rc;
#endif
}
SU_MAIN(run_timeout)

#elif defined(CMD_XARGS)
static int run_xargs(int argc, char **argv) {
    int max_args = 0;
    bool nul_sep = false;
    bool trace = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "-0") == 0) { nul_sep = true; i++; }
        else if (strcmp(argv[i], "-t") == 0) { trace = true; i++; }
        else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) { max_args = atoi(argv[i + 1]); i += 2; }
        else break;
    }
    const char *cmd = (i < argc) ? argv[i] : "echo";
    int base_n = (i < argc) ? (argc - i) : 1;

    uint32_t len = 0;
    char *in = su_read_stdin(&len);
    if (!in) return 1;

    // 項目は 2 バイトに 1 つまで。以前は 1,024 個で黙って打ち切っていた（2026-12-19）
    const uint32_t max_toks = len / 2u + 1u;
    char **toks = (char **)su_alloc(max_toks * (uint32_t)sizeof(char *));
    const char **av = (const char **)su_alloc(((uint32_t)base_n + 66u) * (uint32_t)sizeof(char *));
    if (!toks || !av) {
        su_err("xargs: out of memory\n");
        su_free(toks);
        su_free(av);
        su_free(in);
        return 1;
    }
    uint32_t nt = 0;
    {
        uint32_t p = 0;
        while (p < len && nt < max_toks) {
            if (nul_sep) {
                uint32_t s = p;
                while (p < len && in[p] != '\0') p++;
                if (p > s) toks[nt++] = in + s;
                if (p < len) p++;
            } else {
                while (p < len && (in[p] == ' ' || in[p] == '\t' || in[p] == '\r' || in[p] == '\n')) p++;
                if (p >= len) break;
                uint32_t s = p;
                while (p < len && in[p] != ' ' && in[p] != '\t' && in[p] != '\r' && in[p] != '\n') p++;
                in[p] = '\0';
                toks[nt++] = in + s;
                p++;
            }
        }
    }

    int rc = 0;
    uint32_t idx = 0;
    while (idx < nt && !su_stop()) {
        uint32_t take = (max_args > 0 && (uint32_t)max_args < nt - idx) ? (uint32_t)max_args : (nt - idx);
        if (take > 64u) take = 64u;
        int ac = 0;
        if (i < argc) {
            for (int k = 0; k < base_n; k++) av[ac++] = argv[i + k];
        } else {
            av[ac++] = "echo";
        }
        for (uint32_t k = 0; k < take; k++) av[ac++] = toks[idx + k];
        av[ac] = NULL;
        if (trace) {
            for (int k = 0; k < ac; k++) { su_err(av[k]); su_err(k + 1 < ac ? " " : "\n"); }
        }
        if (strcmp(cmd, "echo") == 0) {
            for (int k = 1; k < ac; k++) { su_puts(av[k]); su_puts(k + 1 < ac ? " " : "\n"); }
        } else {
#ifndef SGX_HOST_TEST
            char path[260];
            if (strchr(cmd, '/') || strchr(cmd, ':')) snprintf(path, sizeof path, "%s", cmd);
            else snprintf(path, sizeof path, "S:/bin/%s.sgx", cmd);
            int id = su_spawn(path, ac, av);
            if (id < 0) { su_err("xargs: cannot spawn "); su_err(cmd); su_err("\n"); rc = 127; break; }
            int c = 0;
            sgx->program_wait(id, SGX_WAIT_FOREVER, &c);
            if (c != 0) rc = 123;
#endif
        }
        idx += take;
    }
    su_free(av);
    su_free(toks);
    su_free(in);
    return rc;
}
SU_MAIN(run_xargs)

#elif defined(CMD_SH)
static int run_sh(int argc, char **argv) {
    // sgsh はファーム組み込みシェル。引数なしは案内、-c は簡易コマンド起動
    if (argc >= 3 && strcmp(argv[1], "-c") == 0) {
        const char *cmd = argv[2];
        char *buf = (char *)su_alloc((uint32_t)strlen(cmd) + 1u);
        if (!buf) return 1;
        memcpy(buf, cmd, strlen(cmd) + 1u);
        const char *av[32];
        int ac = 0;
        char *p = buf;
        while (*p && ac < 31) {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p) break;
            av[ac++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            if (*p) *p++ = '\0';
        }
        av[ac] = NULL;
        int rc = 0;
        if (ac > 0) {
            if (strcmp(av[0], "echo") == 0) {
                for (int k = 1; k < ac; k++) { su_puts(av[k]); su_puts(k + 1 < ac ? " " : "\n"); }
            } else {
#ifndef SGX_HOST_TEST
                char path[260];
                if (strchr(av[0], '/') || strchr(av[0], ':')) snprintf(path, sizeof path, "%s", av[0]);
                else snprintf(path, sizeof path, "S:/bin/%s.sgx", av[0]);
                int id = su_spawn(path, ac, av);
                if (id < 0) { su_err("sh: command not found: "); su_err(av[0]); su_err("\n"); rc = 127; }
                else sgx->program_wait(id, SGX_WAIT_FOREVER, &rc);
#endif
            }
        }
        su_free(buf);
        return rc;
    }
    su_puts("sgsh is the built-in shell (use 'source FILE' inside sgsh for scripts).\n");
    return 0;
}
SU_MAIN(run_sh)

#else
#error "Select one CMD_* macro for u_sys.c"
#endif
