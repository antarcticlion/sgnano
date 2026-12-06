// 試験用の NTFS のイメージにフォルダとファイルを作る（2026-10-09、test_fs.py）。libntfs-3g を直接使う（マウントは権限が無くてできないため）。
//   ntfsmk <image> mkdir /a/b
//   ntfsmk <image> put /a/b/name <local file>
//   ntfsmk <image> frag /name <bytes> <seed>   2 つのファイルへ交互に少しずつ書いて、断片化したファイルを作る（/name と /name.pad）
//   ntfsmk <image> rm /a/name                  消す（穴を作って、あとで書くファイルを断片化させる）
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <ntfs-3g/types.h>
#include <ntfs-3g/volume.h>
#include <ntfs-3g/inode.h>
#include <ntfs-3g/dir.h>
#include <ntfs-3g/attrib.h>
#include <ntfs-3g/unistr.h>

static ntfs_inode *create(ntfs_volume *vol, const char *path, mode_t type) {
    char parent[512];
    snprintf(parent, sizeof parent, "%s", path);
    char *slash = strrchr(parent, '/');
    const char *name = slash + 1;
    if (slash == parent) strcpy(parent, "/"); else *slash = 0;
    name = path + (name - parent);
    ntfs_inode *dir = ntfs_pathname_to_inode(vol, NULL, parent);
    if (!dir) { perror(parent); exit(2); }
    ntfschar *u = NULL;
    const int ul = ntfs_mbstoucs(name, &u);
    if (ul < 0) { perror("name"); exit(2); }
    ntfs_inode *ni = ntfs_create(dir, const_cpu_to_le32(0), u, (u8)ul, type);
    if (!ni) { perror(path); exit(2); }
    free(u);
    ntfs_inode_close(dir);
    return ni;
}

static void put_bytes(ntfs_inode *ni, const unsigned char *buf, size_t n, s64 at) {
    ntfs_attr *na = ntfs_attr_open(ni, AT_DATA, AT_UNNAMED, 0);
    if (!na) { perror("attr"); exit(2); }
    if (ntfs_attr_pwrite(na, at, (s64)n, buf) != (s64)n) { perror("write"); exit(2); }
    ntfs_attr_close(na);
}

int main(int argc, char **argv) {
    if (argc < 4) return 1;
    ntfs_volume *vol = ntfs_mount(argv[1], 0);
    if (!vol) { perror("mount"); return 2; }
    if (!strcmp(argv[2], "mkdir")) ntfs_inode_close(create(vol, argv[3], S_IFDIR));
    else if (!strcmp(argv[2], "put") && argc >= 5) {
        FILE *f = fopen(argv[4], "rb");
        if (!f) { perror(argv[4]); return 2; }
        fseek(f, 0, SEEK_END); const long n = ftell(f); fseek(f, 0, SEEK_SET);
        unsigned char *b = malloc((size_t)n + 1u);
        if (fread(b, 1, (size_t)n, f) != (size_t)n) return 2;
        fclose(f);
        ntfs_inode *ni = create(vol, argv[3], S_IFREG);
        for (long off = 0; off < n; off += 1L << 20)       // 1MB ずつ（大きな 1 回の書き込みは途中までしか書かれないことがある）
            put_bytes(ni, b + off, (size_t)(n - off < (1L << 20) ? n - off : (1L << 20)), off);
        ntfs_inode_close(ni);
        free(b);
    } else if (!strcmp(argv[2], "frag") && argc >= 6) {
        const long n = atol(argv[4]);
        unsigned s = (unsigned)atol(argv[5]);
        char pad[512];
        snprintf(pad, sizeof pad, "%s.pad", argv[3]);
        ntfs_inode *a = create(vol, argv[3], S_IFREG), *b = create(vol, pad, S_IFREG);
        unsigned char chunk[8192];
        for (long off = 0; off < n; off += (long)sizeof chunk) {
            const size_t m = (size_t)(n - off < (long)sizeof chunk ? n - off : (long)sizeof chunk);
            for (size_t i = 0; i < m; i++) { s = s * 1103515245u + 12345u; chunk[i] = (unsigned char)(s >> 16); }
            put_bytes(a, chunk, m, off);
            put_bytes(b, chunk, 4096, off / 2);            // 間に別のファイルを挟んで、a のクラスタを飛び飛びにする
        }
        ntfs_inode_close(a); ntfs_inode_close(b);
    } else if (!strcmp(argv[2], "rm")) {
        char parent[512];
        snprintf(parent, sizeof parent, "%s", argv[3]);
        char *slash = strrchr(parent, '/');
        const char *name = argv[3] + (slash - parent) + 1;
        if (slash == parent) strcpy(parent, "/"); else *slash = 0;
        ntfs_inode *dir = ntfs_pathname_to_inode(vol, NULL, parent), *ni = ntfs_pathname_to_inode(vol, NULL, argv[3]);
        if (!dir || !ni) { perror(argv[3]); return 2; }
        ntfschar *u = NULL;
        const int ul = ntfs_mbstoucs(name, &u);
        if (ntfs_delete(vol, argv[3], ni, dir, u, (u8)ul)) { perror("delete"); return 2; }
        free(u);
    } else return 1;
    ntfs_umount(vol, FALSE);
    return 0;
}
