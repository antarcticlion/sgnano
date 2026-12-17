// Unix 系 FS / マルチユーザー独自コマンド群（FAT 系ではスタブ動作）
// 2026-12-14: chgrp, chmod, chown, ln, mkfifo, readlink, mesg, nice, nohup, renice, stty
#include "shutil.h"

#if defined(CMD_CHGRP) || defined(CMD_CHMOD) || defined(CMD_CHOWN)
static int run_perm_stub(int argc, char **argv) {
    const char *nm =
#if defined(CMD_CHGRP)
        "chgrp";
#elif defined(CMD_CHMOD)
        "chmod";
#else
        "chown";
#endif
    if (argc < 3) {
        char b[96];
        snprintf(b, sizeof b, "usage: %s MODE/OWNER FILE...\n", nm);
        su_err(b);
        return 1;
    }
    (void)argv;
    // FAT 系ファイルシステムでは POSIX 権限・所有者は非対応のため no-op（将来 UFS/ext4 対応時に実装）
    return 0;
}
SU_MAIN(run_perm_stub)

#elif defined(CMD_LN)
static int run_ln(int argc, char **argv) {
    (void)argc; (void)argv;
    su_err("ln: links are not supported on FAT/exFAT filesystems (stub)\n");
    return 1;
}
SU_MAIN(run_ln)

#elif defined(CMD_MKFIFO)
static int run_mkfifo(int argc, char **argv) {
    (void)argc; (void)argv;
    su_err("mkfifo: named pipes are not supported on FAT/exFAT filesystems (use mq)\n");
    return 1;
}
SU_MAIN(run_mkfifo)

#elif defined(CMD_READLINK)
static int run_readlink(int argc, char **argv) {
    bool canon = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "-f") == 0 || strcmp(argv[i], "-e") == 0 || strcmp(argv[i], "-m") == 0) {
            canon = true;
            i++;
        } else {
            i++;
        }
    }
    if (i >= argc) {
        su_err("usage: readlink [-f] FILE\n");
        return 1;
    }
    if (canon) {
        char out[320];
        su_norm_path(argv[i], out, sizeof out);
        su_puts(out);
        su_puts("\n");
        return 0;
    }
    // シンボリックリンク非対応のため status 1
    return 1;
}
SU_MAIN(run_readlink)

#elif defined(CMD_MESG)
static int run_mesg(int argc, char **argv) {
    if (argc <= 1) {
        su_puts("is y\n");
        return 0;
    }
    if (strcmp(argv[1], "y") == 0 || strcmp(argv[1], "n") == 0)
        return 0;
    su_err("usage: mesg [y|n]\n");
    return 2;
}
SU_MAIN(run_mesg)

#elif defined(CMD_NICE) || defined(CMD_NOHUP)
static int run_exec_stub(int argc, char **argv) {
    int i = 1;
#if defined(CMD_NICE)
    if (i < argc && strcmp(argv[i], "-n") == 0 && i + 1 < argc) i += 2;
    else if (i < argc && argv[i][0] == '-' && isdigit((unsigned char)argv[i][1])) i++;
    if (i >= argc) {
        su_puts("0\n");
        return 0;
    }
#else
    if (i >= argc) {
        su_err("usage: nohup COMMAND [ARG...]\n");
        return 125;
    }
#endif
#ifdef SGX_HOST_TEST
    (void)argv;
    return 0;
#else
    char path[260];
    if (strchr(argv[i], '/') || strchr(argv[i], ':'))
        snprintf(path, sizeof path, "%s", argv[i]);
    else
        snprintf(path, sizeof path, "S:/bin/%s.sgx", argv[i]);
    int id = sgx->spawn(path, argc - i, (const char *const *)(argv + i));
    if (id < 0) {
        su_err("cannot spawn ");
        su_err(argv[i]);
        su_err("\n");
        return 127;
    }
    int rc = 0;
    sgx->program_wait(id, SGX_WAIT_FOREVER, &rc);
    return rc;
#endif
}
SU_MAIN(run_exec_stub)

#elif defined(CMD_RENICE)
static int run_renice(int argc, char **argv) {
    if (argc < 3) {
        su_err("usage: renice PRIORITY PID...\n");
        return 1;
    }
    (void)argv;
    // RTOS タスク優先度の動的変更は未対応（スタブ）
    return 0;
}
SU_MAIN(run_renice)

#elif defined(CMD_STTY)
static int run_stty(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "size") == 0) {
        su_puts("30 80\n");
        return 0;
    }
    if (argc <= 1 || strcmp(argv[1], "-a") == 0 || strcmp(argv[1], "-g") == 0) {
        su_puts("speed 921600 baud; rows 30; columns 80;\n");
        return 0;
    }
    // その他のライン設定変更はスタブ
    return 0;
}
SU_MAIN(run_stty)

#else
#error "Select one CMD_* macro for u_stub.c"
#endif
