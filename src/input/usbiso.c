// ISO9660 の解析。仕様は usbiso.h を参照。
//
// 【構造】
//   LBA 16 から**ボリューム記述子**が並ぶ。1つ 2048 バイトで、
//   [0] が型（1=基本、2=補助(Joliet)、255=終端）、[1..5] が "CD001"。
//   基本記述子の [156..189] に**ルートディレクトリのレコード**（34バイト）が入っている。
//
// 【ディレクトリレコード】
//   [0] レコード長 / [2..9] 位置 LBA（両エンディアン、前半が LSB 側）
//   [10..17] 大きさ / [25] 属性（bit1 = ディレクトリ）
//   [32] 名前の長さ / [33..] 名前
//   名前 0x00 は "."、0x01 は ".."。ファイル名は末尾に ";1"（版数）が付く。
//
// 【Joliet】補助記述子の [88..90] が `25 2F 40|43|45` なら Joliet。
//   名前は **UTF-16BE**。基本記述子より優先して使う（日本語がそのまま読める）。

#include "input/usbiso.h"

#include <stdio.h>
#include <string.h>

#ifndef SGNANO_LOG_UTF8
#define SGNANO_LOG_UTF8 1
#endif

enum { ST_IDLE = 0, ST_VD, ST_ROOT };

static uint8_t iso_state;
static bool (*iso_reader)(uint32_t lba);
static uint32_t iso_bps = 2048;
static uint32_t iso_lba;      // いま読んでいる位置
static uint32_t iso_vd_index; // ボリューム記述子の何個目か
static uint32_t iso_root_lba, iso_root_len;
static bool iso_joliet;
static uint32_t iso_left; // ルートで読み残しているバイト数
static uint32_t iso_entries;
static char iso_volume[33];

// 両エンディアンで記録された32bitの、前半（LSB 側）を取る
static uint32_t rd32le(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}

// ASCII だけ取り出し、末尾の空白を落とす
static void trim_ascii(char *dst, const uint8_t *src, unsigned n) {
    unsigned e = n;
    while (((e > 0) && ((src[(e - 1)] == ' ') || (src[(e - 1)] == 0))))
        e--;
    for (unsigned i = 0; (i < e); (i++))
        dst[i] = ((((src[i] >= 0x20) && (src[i] < 0x7F)) ? (char)src[i] : '?'));
    dst[e] = 0;
}

// UTF-16BE をログへ。既定は UTF-8（端末を UTF-8 表示にしてあるため）
static void print_u16be(const uint8_t *p, unsigned bytes) {
    for (unsigned i = 0; ((i + 1) < bytes); (i += 2)) {
        uint32_t c = ((((uint32_t)p[i] << 8) | p[(i + 1)]));
        if ((!c))
            break;
        if ((((c >= 0xD800) && (c < 0xDC00)) &&
             ((i + 3) < bytes))) { // サロゲートペア
            const uint32_t lo = ((((uint32_t)p[(i + 2)] << 8) | p[(i + 3)]));
            if (((lo >= 0xDC00) && (lo < 0xE000))) {
                c = (((0x10000u + ((c - 0xD800u) << 10)) + (lo - 0xDC00u)));
                i += 2;
            }
        }
#if SGNANO_LOG_UTF8
        if ((c < 0x80))
            putchar((char)c);
        else if ((c < 0x800)) {
            putchar((char)(0xC0 | (c >> 6)));
            putchar((char)(0x80 | (c & 0x3F)));
        } else if ((c < 0x10000)) {
            putchar((char)(0xE0 | (c >> 12)));
            putchar((char)(0x80 | ((c >> 6) & 0x3F)));
            putchar((char)(0x80 | (c & 0x3F)));
        } else {
            putchar((char)(0xF0 | (c >> 18)));
            putchar((char)(0x80 | ((c >> 12) & 0x3F)));
            putchar((char)(0x80 | ((c >> 6) & 0x3F)));
            putchar((char)(0x80 | (c & 0x3F)));
        }
#else
        if (((c >= 0x20) && (c < 0x7F)))
            putchar((char)c);
        else
            printf("%cu%04X", 92, (unsigned)c);
#endif
    }
}

static bool iso_read(uint32_t lba) {
    iso_lba = lba;
    if ((!iso_reader))
        return false;
    return iso_reader(lba);
}

void usbiso_open(bool (*reader)(uint32_t lba), uint32_t block_size) {
    if ((iso_state != ST_IDLE)) {
        printf("[iso] busy\n");
        return;
    }
    iso_reader = reader;
    iso_bps = ((block_size ? block_size : 2048));
    iso_vd_index = 0;
    iso_root_lba = ((iso_root_len = 0));
    iso_joliet = false;
    iso_entries = 0;
    iso_volume[0] = 0;
    printf("[iso] reading the volume descriptors from LBA 16\n");
    iso_state = ST_VD;
    iso_read(16);
}

// ボリューム記述子を1つ見る。false なら終端に達した
static bool take_vd(const uint8_t *b) {
    if ((memcmp((&b[1]), "CD001", 5) != 0)) {
        printf("[iso] LBA %lu is not a volume descriptor\n",
               (unsigned long)iso_lba);
        return false;
    }
    const uint8_t type = b[0];
    if ((type == 255))
        return false; // 終端

    if (((type == 1) || (type == 2))) {
        const bool joliet =
            (((((type == 2) && (b[88] == 0x25)) && (b[89] == 0x2F)) &&
              (((b[90] == 0x40) || (b[90] == 0x43)) || (b[90] == 0x45))));
        if (((type == 1) || joliet)) {
            const uint8_t *root = (&b[156]); // ルートディレクトリのレコード
            const uint32_t lba = rd32le((&root[2]));
            const uint32_t len = rd32le((&root[10]));
            if ((type == 1)) {
                trim_ascii(iso_volume, (&b[40]), 32);
                printf("[iso] primary volume \"%s\", %lu blocks x %lu B\n",
                       iso_volume, (unsigned long)rd32le((&b[80])),
                       (unsigned long)(b[128] | (b[129] << 8)));
            } else {
                printf("[iso] Joliet volume found (names are UTF-16)\n");
            }
            // Joliet があればそちらを使う（名前が Unicode で読めるため）
            if (((!iso_root_lba) || joliet)) {
                iso_root_lba = lba;
                iso_root_len = len;
                iso_joliet = joliet;
            }
        }
    }
    return true;
}

// ディレクトリの1セクタぶんを出す
static void list_sector(const uint8_t *b, unsigned bytes) {
    for (unsigned o = 0; ((o + 33) <= bytes);) {
        const uint8_t rec = b[o];
        if ((!rec))
            break; // このセクタはここまで
        if (((o + rec) > bytes))
            break;
        const uint8_t *e = (&b[o]);
        const uint8_t flags = e[25];
        const uint8_t nlen = e[32];
        const uint32_t size = rd32le((&e[10]));
        const uint8_t *name = (&e[33]);
        if (((nlen == 1) && ((name[0] == 0x00) || (name[0] == 0x01)))) {
            o += rec;
            continue; // "." と ".." は飛ばす
        }
        iso_entries++;
        if ((flags & 0x02))
            printf("[iso]   <dir>  ");
        else
            printf("[iso]   %8lu  ", (unsigned long)size);
        if (iso_joliet) {
            print_u16be(name, nlen);
        } else {
            for (unsigned i = 0; (i < nlen); (i++)) {
                if ((name[i] == ';'))
                    break; // 末尾の版数 ";1" は出さない
                putchar((((name[i] >= 0x20) && (name[i] < 0x7F)) ? (char)name[i]
                                                                 : '?'));
            }
        }
        printf("\n");
        o += rec;
    }
}

bool usbiso_sector_ready(const uint8_t *data, bool ok) {
    if ((!ok)) {
        printf("[iso] read of LBA %lu failed\n", (unsigned long)iso_lba);
        iso_state = ST_IDLE;
        return false;
    }
    switch (iso_state) {
    case ST_VD:
        if ((take_vd(data) && ((++iso_vd_index) < 8))) { // 記述子は数個で終わる
            return iso_read((16 + iso_vd_index));
        }
        if ((!iso_root_lba)) {
            printf("[iso] no root directory found\n");
            iso_state = ST_IDLE;
            return false;
        }
        printf("[iso] root directory: LBA %lu, %lu bytes%s\n",
               (unsigned long)iso_root_lba, (unsigned long)iso_root_len,
               (iso_joliet ? " (Joliet)" : ""));
        iso_left = iso_root_len;
        iso_state = ST_ROOT;
        return iso_read(iso_root_lba);

    case ST_ROOT: {
        const unsigned n =
            (((iso_left > iso_bps) ? (unsigned)iso_bps : (unsigned)iso_left));
        list_sector(data, n);
        iso_left -= n;
        if (iso_left)
            return iso_read((iso_lba + 1));
        printf("[iso] %lu entries in the root directory\n",
               (unsigned long)iso_entries);
        iso_state = ST_IDLE;
        return true;
    }
    default:
        iso_state = ST_IDLE;
        return true;
    }
}
