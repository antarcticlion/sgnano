// シェルの POSIX IPC のコマンド（2026-12-12、α4。src/ipc/ipc.h、SGX ABI 5.42
// と同じ層）
//   ipcs                      名前の表の一覧
//   ipcrm [-m|-q|-s|-x] name...  消す（-m 共有メモリ・-q キュー・-s
// セマフォ・-x ミューテックス、無ければ全部の種類）
//   shm create NAME SIZE | write NAME OFFSET TEXT... | read NAME [OFFSET
// [LEN]] | dump NAME [OFFSET [LEN]]
//       | info NAME | rm NAME
//   mq create NAME [MAXMSG [MSGSIZE]] | send [-p PRIO] [-t SEC] NAME TEXT... |
// recv [-p] [-t SEC] NAME
//      | info NAME | rm NAME
//   sem create NAME [VALUE] | post NAME | wait [-t SEC] NAME | value NAME | rm
// NAME
// 開いた口はコマンドの終わりで閉じる（名前の付いたものは rm まで残る）。
// 待つのは Ctrl-C で止まる。
// SGX の表（SA）を通さずに ipc.c を直に呼ぶ: Ruby の system
// から走る画面なしのシェル（sys_api）でも使えるように。
#include "ipc/ipc.h"
#include "sgx_api.h"
#include "sh_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool stop(void) {
    return sh_intr();
}
static const char *why(int e) {
    switch ((-e)) {
    case SGX_ENOENT:
        return "no such name";
    case SGX_EEXIST:
        return "already exists";
    case SGX_EINVAL:
        return "invalid argument";
    case SGX_ENOMEM:
        return "out of memory or the table is full";
    case SGX_EBADF:
        return "closed";
    case SGX_EMSGSIZE:
        return "message too long";
    case SGX_ETIMEDOUT:
        return "timed out";
    case SGX_ECANCELED:
        return "interrupted";
    case SGX_ENOTSUP:
        return "not available here";
    default:
        return "error";
    }
}
static int fail(io_t *io, const char *cmd, int rc) {
    io_eprintf(io, "%s: %s\n", cmd, why(rc));
    return 1;
}
static const char *kind_name(int k) {
    static const char *const n[] = {"?", "shm", "mq", "sem", "mutex"};
    return n[(((k >= 0) && (k <= 4)) ? k : 0)];
}
// -t の秒 -> マイクロ秒（省くといつまでも）
static uint32_t secs(const char *s) {
    const double v = strtod(s, NULL);
    if ((v <= 0.0))
        return 0;
    if ((v >= 4000.0))
        return ((IPC_WAIT_FOREVER - 1u));
    return (uint32_t)((v * 1000000.0));
}
// argv[i..] を空白でつなぐ
static uint32_t join(char *out, uint32_t max, int argc, char **argv, int i) {
    uint32_t n = 0;
    for (; (i < argc); (i++)) {
        const uint32_t l = (uint32_t)strlen(argv[i]);
        if ((n && (n < max)))
            out[(n++)] = ' ';
        const uint32_t k = ((((n + l) > max) ? (max - n) : l));
        memcpy((out + n), argv[i], k);
        n += k;
    }
    return n;
}

int c_ipcs(int argc, char **argv, io_t *io) {
    (void)argc;
    (void)argv;
    ipc_info_t *in = sh_alloc((sizeof(ipc_info_t) * IPC_NAMES));
    if ((!in))
        return fail(io, "ipcs", -SGX_ENOMEM);
    const int n = ipc_list(in, IPC_NAMES);
    io_printf(io, "KIND   NAME                             REFS  DETAIL\n");
    for (int i = 0; ((i < n) && (i < IPC_NAMES)); (i++)) {
        const ipc_info_t *e = (&in[i]);
        char d[64];
        if ((e->kind == IPC_SHM))
            snprintf(d, sizeof d, "%lu bytes", (unsigned long)e->size);
        else if ((e->kind == IPC_MQ))
            snprintf(d, sizeof d, "%lu/%lu msgs, %lu bytes each",
                     (unsigned long)e->curmsgs, (unsigned long)e->maxmsg,
                     (unsigned long)e->size);
        else if ((e->kind == IPC_SEM))
            snprintf(d, sizeof d, "value %ld", (long)e->value);
        else
            snprintf(d, sizeof d, "%s",
                     ((e->value > 0) ? "locked" : "unlocked"));
        io_printf(io, "%-6s %-32s %4u  %s%s\n", kind_name(e->kind),
                  (e->name[0] ? e->name : "(no name)"), (unsigned)e->refs, d,
                  (e->unlinked ? " (removed)" : ""));
    }
    sh_free(in);
    return 0;
}

int c_ipcrm(int argc, char **argv, io_t *io) {
    // 印はその後ろの名前に効く（ipcrm -q a b -s c）。印の無い名前はどの種類でも
    static const char flag[] = "mqsx"; // IPC_SHM MQ SEM MUTEX の順
    int kind = 0, names = 0, bad = 0;
    for (int i = 1; (i < argc); (i++)) {
        if (((argv[i][0] == '-') && argv[i][1])) {
            const char *at = strchr(flag, argv[i][1]);
            if (((!at) || argv[i][2])) {
                io_eprintf(io, "usage: ipcrm [-m|-q|-s|-x] name...\n");
                return 1;
            }
            kind = (((int)(at - flag) + 1));
            continue;
        }
        names++;
        const int rc = ipc_unlink(kind, argv[i]);
        if ((rc < 0)) {
            io_eprintf(io, "ipcrm: %s: %s\n", argv[i], why(rc));
            bad = 1;
        }
    }
    if ((!names)) {
        io_eprintf(io, "usage: ipcrm [-m|-q|-s|-x] name...\n");
        return 1;
    }
    return bad;
}

// shm read: 0 の手前まで（文字列として）。exact なら len の長さだけ
static void shm_read(io_t *io, const uint8_t *m, uint32_t len, bool exact) {
    uint32_t n = 0;
    while ((((n < len) && m[n]) || (exact && (n < len))))
        n++;
    char buf[256];
    for (uint32_t k = 0; (k < n); (k += sizeof buf)) {
        uint32_t c = ((n - k));
        if ((c > sizeof buf))
            c = sizeof buf;
        memcpy(buf, (m + k), c);
        io_write(io, buf, c);
    }
    io_write(io, "\n", 1);
}

// shm dump の 1 行（16 バイトまで）
static void shm_dump_line(io_t *io, const uint8_t *m, uint32_t at,
                          uint32_t n) {
    char line[96];
    int p = snprintf(line, sizeof line, "%08lx ", (unsigned long)at);
    for (uint32_t j = 0; (j < 16u); (j++))
        p += (((j < n) ? snprintf((line + p), (sizeof line - (size_t)p),
                                  " %02x", m[(at + j)])
                       : snprintf((line + p), (sizeof line - (size_t)p),
                                  "   ")));
    p += snprintf((line + p), (sizeof line - (size_t)p), "  ");
    for (uint32_t j = 0; (j < n); (j++)) {
        const uint8_t c = m[(at + j)];
        line[(p++)] = (char)((((c >= 0x20u) && (c < 0x7Fu)) ? c : '.'));
    }
    line[(p++)] = '\n';
    io_write(io, line, (uint32_t)p);
}

// shm dump: 16 進と字で。長すぎる出力にしない（4KB まで）
static void shm_dump(io_t *io, const uint8_t *m, uint32_t off, uint32_t len) {
    if ((len > 4096u))
        len = 4096u;
    for (uint32_t k = 0; (k < len); (k += 16u))
        shm_dump_line(io, m, (off + k), (((len - k) < 16u) ? (len - k) : 16u));
}

// shm read / dump 名前 [位置 [長さ]]（長さは残りまで）
static int shm_view(const char *op, int argc, char **argv, const uint8_t *m,
                    uint32_t size, uint32_t off, io_t *io) {
    uint32_t len = (((argc > 4) ? (uint32_t)strtoul(argv[4], NULL, 0)
                                : (size - off)));
    if ((len > (size - off)))
        len = ((size - off));
    if ((!strcmp(op, "read"))) {
        shm_read(io, (m + off), len, (argc > 4));
        return 0;
    }
    if ((!strcmp(op, "dump"))) {
        shm_dump(io, m, off, len);
        return 0;
    }
    return -1;
}

static int shm_cmd(int argc, char **argv, io_t *io, const void *own) {
    const char *op = argv[1];
    if ((argc < 3))
        return -1;
    if ((!strcmp(op, "rm"))) {
        const int rc = ipc_unlink(IPC_SHM, argv[2]);
        return (((rc < 0) ? fail(io, "shm rm", rc) : 0));
    }
    if ((!strcmp(op, "create"))) {
        if ((argc < 4))
            return -1;
        const int h = ipc_shm_open(own, argv[2], (IPC_CREAT | IPC_EXCL),
                                   (uint32_t)strtoul(argv[3], NULL, 0));
        return (((h < 0) ? fail(io, "shm create", h) : 0));
    }
    const int h = ipc_shm_open(own, argv[2], 0, 0);
    if ((h < 0))
        return fail(io, "shm", h);
    uint32_t size = 0;
    uint8_t *m = ipc_shm_addr(h, (&size));
    const uint32_t off =
        (((argc > 3) ? (uint32_t)strtoul(argv[3], NULL, 0) : 0u));
    if ((off > size)) {
        io_eprintf(io, "shm: offset out of range (size %lu)\n",
                   (unsigned long)size);
        return 1;
    }
    if ((!strcmp(op, "info"))) {
        io_printf(io, "%s: %lu bytes at 0x%08lx\n", argv[2],
                  (unsigned long)size, (unsigned long)(uintptr_t)m);
        return 0;
    }
    if ((!strcmp(op, "write"))) {
        if ((argc < 5))
            return -1;
        const uint32_t n = join((char *)(m + off), (size - off), argc, argv, 4);
        io_printf(io, "%lu bytes\n", (unsigned long)n);
        return 0;
    }
    return shm_view(op, argc, argv, m, size, off, io);
}

typedef struct {
    unsigned prio;
    uint32_t t;
    bool show_prio;
} mq_opt_t;

// -p 優先度（send）・-p（recv で優先度を出す）・-t 秒。
// 名前の位置か、誤りなら -1
static int mq_opts(int argc, char **argv, const char *op, mq_opt_t *o) {
    int i = 2;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++)) {
        if ((((!strcmp(argv[i], "-p")) && (!strcmp(op, "send"))) &&
             ((i + 1) < argc)))
            o->prio = (unsigned)strtoul(argv[(++i)], NULL, 0);
        else if (((!strcmp(argv[i], "-p")) && (!strcmp(op, "recv"))))
            o->show_prio = true;
        else if (((!strcmp(argv[i], "-t")) && ((i + 1) < argc)))
            o->t = secs(argv[(++i)]);
        else
            return -1;
    }
    return (((i >= argc) ? -1 : i));
}

// mq create 名前 [個数 [大きさ]]。i は個数の位置
static int mq_create(int argc, char **argv, int i, const char *name,
                     io_t *io, const void *own) {
    const uint32_t mx =
        (((i < argc) ? (uint32_t)strtoul(argv[i], NULL, 0) : 0u));
    const uint32_t ms =
        ((((i + 1) < argc) ? (uint32_t)strtoul(argv[(i + 1)], NULL, 0) : 0u));
    const int h = ipc_mq_open(own, name, (IPC_CREAT | IPC_EXCL), mx, ms);
    return (((h < 0) ? fail(io, "mq create", h) : 0));
}

// mq recv: 1 つ受けて出す
static int mq_recv(int h, char *buf, uint32_t size, mq_opt_t *o, io_t *io) {
    const int n = ipc_mq_receive(h, buf, size, (&o->prio), o->t, stop);
    if ((n < 0))
        return fail(io, "mq recv", n);
    if (o->show_prio)
        io_printf(io, "[%u] ", o->prio);
    io_write(io, buf, (uint32_t)n);
    io_write(io, "\n", 1);
    return 0;
}

// mq send / recv（受け場を取ってから）
static int mq_xfer(int h, const char *op, int argc, char **argv, int i,
                   mq_opt_t *o, uint32_t msgsize, io_t *io) {
    char *buf = sh_alloc((msgsize + 1u));
    if ((!buf))
        return fail(io, "mq", -SGX_ENOMEM);
    int rc = -1;
    if (((!strcmp(op, "send")) && (i < argc))) {
        const uint32_t n = join(buf, msgsize, argc, argv, i);
        rc = ipc_mq_send(h, buf, n, o->prio, o->t, stop);
        if ((rc < 0))
            rc = fail(io, "mq send", rc);
    } else if ((!strcmp(op, "recv")))
        rc = mq_recv(h, buf, msgsize, o, io);
    sh_free(buf);
    return rc;
}

static int mq_cmd(int argc, char **argv, io_t *io, const void *own) {
    const char *op = argv[1];
    mq_opt_t o = {0, IPC_WAIT_FOREVER, false};
    int i = mq_opts(argc, argv, op, (&o));
    if ((i < 0))
        return -1;
    const char *name = argv[(i++)];
    if ((!strcmp(op, "rm"))) {
        const int rc = ipc_unlink(IPC_MQ, name);
        return (((rc < 0) ? fail(io, "mq rm", rc) : 0));
    }
    if ((!strcmp(op, "create")))
        return mq_create(argc, argv, i, name, io, own);
    const int h = ipc_mq_open(own, name, 0, 0, 0);
    if ((h < 0))
        return fail(io, "mq", h);
    ipc_mq_attr_t at;
    (void)ipc_mq_getattr(h, (&at));
    if ((!strcmp(op, "info"))) {
        io_printf(io, "%s: %lu/%lu messages, up to %lu bytes each\n", name,
                  (unsigned long)at.curmsgs, (unsigned long)at.maxmsg,
                  (unsigned long)at.msgsize);
        return 0;
    }
    return mq_xfer(h, op, argc, argv, i, (&o), at.msgsize, io);
}

static int sem_cmd(int argc, char **argv, io_t *io, const void *own) {
    const char *op = argv[1];
    uint32_t t = IPC_WAIT_FOREVER;
    int i = 2;
    if ((((i + 1) < argc) && (!strcmp(argv[i], "-t")))) {
        t = secs(argv[(i + 1)]);
        i += 2;
    }
    if ((i >= argc))
        return -1;
    const char *name = argv[(i++)];
    if ((!strcmp(op, "rm"))) {
        const int rc = ipc_unlink(IPC_SEM, name);
        return (((rc < 0) ? fail(io, "sem rm", rc) : 0));
    }
    if ((!strcmp(op, "create"))) {
        const int h = ipc_sem_open(
            own, name, (IPC_CREAT | IPC_EXCL),
            ((i < argc) ? (uint32_t)strtoul(argv[i], NULL, 0) : 0u));
        return (((h < 0) ? fail(io, "sem create", h) : 0));
    }
    const int h = ipc_sem_open(own, name, 0, 0);
    if ((h < 0))
        return fail(io, "sem", h);
    int rc;
    if ((!strcmp(op, "post"))) {
        rc = ipc_sem_post(h);
    } else if ((!strcmp(op, "wait"))) {
        rc = ipc_sem_wait(h, t, stop);
    } else if ((!strcmp(op, "value"))) {
        rc = ipc_sem_getvalue(h);
        if ((rc >= 0)) {
            io_printf(io, "%d\n", rc);
            rc = 0;
        }
    } else {
        return -1;
    }
    return (((rc < 0) ? fail(io, op, rc) : 0));
}

// shm / mq / sem の入口。口の持ち主はこの呼び出しの間だけの印（終わりで全部閉じ
// る）
static int run(int (*fn)(int, char **, io_t *, const void *), int argc,
               char **argv, io_t *io, const char *usage) {
    char own = 0;
    int rc = -1;
    if ((argc >= 2))
        rc = fn(argc, argv, io, (&own));
    ipc_close_owner((&own));
    if ((rc < 0)) {
        io_eprintf(io, "usage: %s\n", usage);
        return 1;
    }
    return rc;
}
int c_shm(int argc, char **argv, io_t *io) {
    return run(shm_cmd, argc, argv, io,
               "shm create NAME SIZE | write NAME OFFSET TEXT... | read NAME "
               "[OFFSET [LEN]] | dump NAME [OFFSET [LEN]] | info NAME "
               "| rm NAME");
}
int c_mq(int argc, char **argv, io_t *io) {
    return run(mq_cmd, argc, argv, io,
               "mq create NAME [MAXMSG [MSGSIZE]] | send [-p PRIO] [-t SEC] "
               "NAME TEXT... | recv [-p] [-t SEC] NAME | info NAME | rm NAME");
}
int c_sem(int argc, char **argv, io_t *io) {
    return run(sem_cmd, argc, argv, io,
               "sem create NAME [VALUE] | post NAME | wait [-t SEC] NAME | "
               "value NAME | rm NAME");
}
