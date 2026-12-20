// sgnano iconv C API のホスト単体試験（2026-12-18、ASan + UBSan）
#include <errno.h>
#include <iconv.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_ok = 0;
static int g_ng = 0;

#define CHECK(cond, msg)                                                   \
    do {                                                                   \
        if (cond) {                                                        \
            g_ok++;                                                        \
        } else {                                                           \
            g_ng++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);  \
        }                                                                  \
    } while (0)

static iconv_t open_ok(const char *to, const char *from, const char *name) {
    iconv_t cd = iconv_open(to, from);
    if ((cd == (iconv_t)-1)) {
        fprintf(stderr, "FAIL %s: iconv_open(%s, %s) errno=%d\n", name, to,
                from, errno);
        g_ng++;
    } else {
        g_ok++;
    }
    return cd;
}

static void check_conv(const char *name, const char *to, const char *from,
                       const void *in, size_t in_len, const void *exp,
                       size_t exp_len, bool flush) {
    iconv_t cd = open_ok(to, from, name);
    if ((cd == (iconv_t)-1))
        return;
    char inbuf[512];
    char outbuf[1024];
    memset(inbuf, 0, sizeof inbuf);
    memset(outbuf, 0, sizeof outbuf);
    if ((in_len > sizeof inbuf))
        in_len = sizeof inbuf;
    memcpy(inbuf, in, in_len);
    char *ip = inbuf;
    size_t il = in_len;
    char *op = outbuf;
    size_t ol = sizeof outbuf;
    size_t r = iconv(cd, (&ip), (&il), (&op), (&ol));
    if ((flush && (r != (size_t)-1))) {
        size_t r2 = iconv(cd, NULL, NULL, (&op), (&ol));
        if ((r2 == (size_t)-1))
            r = (size_t)-1;
    }
    size_t got = (size_t)(op - outbuf);
    bool ok = (((((r != (size_t)-1) && (il == 0)) && (got == exp_len)) &&
              ((exp_len == 0) || (memcmp(outbuf, exp, exp_len) == 0))));
    if ((!ok)) {
        fprintf(stderr,
                "FAIL %s: r=%ld errno=%d il=%zu got=%zu exp=%zu\n",
                name, (long)r, errno, il, got, exp_len);
        fprintf(stderr, "  got:");
        for (size_t i = 0; ((i < got) && (i < 64)); (i++))
            fprintf(stderr, " %02X", (unsigned char)outbuf[i]);
        fprintf(stderr, "\n  exp:");
        const unsigned char *eb = (const unsigned char *)exp;
        for (size_t i = 0; ((i < exp_len) && (i < 64)); (i++))
            fprintf(stderr, " %02X", eb[i]);
        fprintf(stderr, "\n");
        g_ng++;
    } else {
        g_ok++;
    }
    CHECK((iconv_close(cd) == 0), name);
}

static void test_open_close(void) {
    CHECK(((iconv_open("NOPE", "UTF-8") == (iconv_t)-1) && (errno == EINVAL)),
          "unknown destination rejected");
    CHECK(((iconv_open("UTF-8", "NOPE") == (iconv_t)-1) && (errno == EINVAL)),
          "unknown source rejected");
    CHECK(((iconv_open(NULL, "UTF-8") == (iconv_t)-1) && (errno == EINVAL)),
          "NULL destination rejected");
    CHECK(((iconv_open("UTF-8", "") == (iconv_t)-1) && (errno == EINVAL)),
          "empty source rejected");
    CHECK(((iconv_close(NULL) == -1) && (errno == EBADF)), "iconv_close(NULL)");
    CHECK(((iconv_close((iconv_t)-1) == -1) && (errno == EBADF)),
          "iconv_close(-1)");
    char *in = NULL;
    size_t il = 0;
    CHECK(((iconv((iconv_t)-1, (&in), (&il), (&in), (&il)) == (size_t)-1) &&
              (errno == EBADF)),
          "iconv(-1)");
    static const char *const pairs[][2] = {
        {"utf-8", "us-ascii"}, {"UTF8", "ISO646-US"},
        {"Shift-JIS", "MS_KANJI"}, {"sjis", "csShiftJIS"},
        {"ISO2022JP", "csISO2022JP"}, {"eucjp", "EUC_JP"},
        {"UTF-16LE", "ucs-2le"}, {"UTF-16BE", "unicodebig"}};
    for (size_t i = 0; (i < (sizeof pairs / sizeof pairs[0])); (i++)) {
        iconv_t cd = iconv_open(pairs[i][0], pairs[i][1]);
        CHECK((cd != (iconv_t)-1), pairs[i][0]);
        if ((cd != (iconv_t)-1))
            CHECK((iconv_close(cd) == 0), pairs[i][0]);
    }
    iconv_t cd = open_ok("UTF-8", "UTF-8", "empty input open");
    if ((cd != (iconv_t)-1)) {
        char out[8];
        char *op = out;
        size_t ol = sizeof out;
        CHECK(((iconv(cd, NULL, NULL, (&op), (&ol)) == 0) && (op == out)),
              "reset on stateless");
        CHECK((iconv_close(cd) == 0), "close stateless");
    }
}

static void test_utf8_utf16(void) {
    // A, e-acute, hiragana a, emoji U+1F600
    static const uint8_t u8[] = {0x41, 0xC3, 0xA9, 0xE3, 0x81, 0x82,
                                 0xF0, 0x9F, 0x98, 0x80};
    static const uint8_t le[] = {0x41, 0x00, 0xE9, 0x00, 0x42, 0x30,
                                 0x3D, 0xD8, 0x00, 0xDE};
    static const uint8_t be[] = {0x00, 0x41, 0x00, 0xE9, 0x30, 0x42,
                                 0xD8, 0x3D, 0xDE, 0x00};
    check_conv("utf8->utf16le", "UTF-16LE", "UTF-8", u8, sizeof u8, le,
               sizeof le, false);
    check_conv("utf8->utf16be", "UTF-16BE", "UTF-8", u8, sizeof u8, be,
               sizeof be, false);
    check_conv("utf16le->utf8", "UTF-8", "UTF-16LE", le, sizeof le, u8,
               sizeof u8, false);
    check_conv("utf16be->utf8", "UTF-8", "UTF-16BE", be, sizeof be, u8,
               sizeof u8, false);
    static const uint8_t bom_le[] = {0xFF, 0xFE, 0x41, 0x00};
    static const uint8_t bom_be[] = {0xFE, 0xFF, 0x00, 0x41};
    check_conv("utf16le BOM skip", "UTF-8", "UTF-16LE", bom_le,
               sizeof bom_le, "A", 1, false);
    check_conv("utf16be BOM skip", "UTF-8", "UTF-16BE", bom_be,
               sizeof bom_be, "A", 1, false);
    check_conv("utf16le no BOM emit", "UTF-16LE", "UTF-8", "A", 1, "\x41\x00",
               2, false);
    // invalid / incomplete inputs
    iconv_t cd = open_ok("UTF-8", "UTF-16LE", "utf16 errors");
    if ((cd != (iconv_t)-1)) {
        static const uint8_t lone_hi[] = {0x00, 0xD8, 0x41, 0x00};
        static const uint8_t lone_lo[] = {0x00, 0xDC};
        static const uint8_t odd[] = {0x41};
        char out[32];
        char *op = out;
        size_t ol = sizeof out;
        char *ip = (char *)lone_hi;
        size_t il = sizeof lone_hi;
        CHECK((((iconv(cd, (&ip), (&il), (&op), (&ol)) == (size_t)-1) &&
                  (errno == EILSEQ)) && (il == sizeof lone_hi)),
              "utf16 lone high surrogate EILSEQ");
        CHECK((iconv(cd, NULL, NULL, NULL, NULL) == 0), "reset after EILSEQ");
        ip = (char *)lone_lo;
        il = sizeof lone_lo;
        op = out;
        ol = sizeof out;
        CHECK(((iconv(cd, (&ip), (&il), (&op), (&ol)) == (size_t)-1) &&
                  (errno == EILSEQ)),
              "utf16 lone low surrogate EILSEQ");
        CHECK((iconv(cd, NULL, NULL, NULL, NULL) == 0), "reset after EILSEQ 2");
        ip = (char *)odd;
        il = sizeof odd;
        op = out;
        ol = sizeof out;
        CHECK((((iconv(cd, (&ip), (&il), (&op), (&ol)) == (size_t)-1) &&
                  (errno == EINVAL)) && (il == sizeof odd)),
              "utf16 odd tail EINVAL");
        CHECK((iconv_close(cd) == 0), "close utf16 errors");
    }
    cd = open_ok("UTF-16LE", "UTF-8", "utf8 errors enc");
    if ((cd != (iconv_t)-1)) {
        static const uint8_t overlong[] = {0xC0, 0xAF};
        static const uint8_t surrogate[] = {0xED, 0xA0, 0x80};
        static const uint8_t too_high[] = {0xF4, 0x90, 0x80, 0x80};
        static const uint8_t partial[] = {0xE3, 0x81};
        static const uint8_t *const bad[] = {overlong, surrogate, too_high};
        static const size_t badn[] = {sizeof overlong, sizeof surrogate,
                                      sizeof too_high};
        for (int i = 0; (i < 3); (i++)) {
            char in[8];
            char out[32];
            memcpy(in, bad[i], badn[i]);
            char *ip = in;
            size_t il = badn[i];
            char *op = out;
            size_t ol = sizeof out;
            CHECK((((iconv(cd, (&ip), (&il), (&op), (&ol)) == (size_t)-1) &&
                      (errno == EILSEQ)) && (il == badn[i])),
                  "invalid utf8 EILSEQ");
            CHECK((iconv(cd, NULL, NULL, NULL, NULL) == 0), "reset after utf8");
        }
        char in[8];
        char out[32];
        memcpy(in, partial, sizeof partial);
        char *ip = in;
        size_t il = sizeof partial;
        char *op = out;
        size_t ol = sizeof out;
        CHECK((((iconv(cd, (&ip), (&il), (&op), (&ol)) == (size_t)-1) &&
                  (errno == EINVAL)) && (il == sizeof partial)),
              "incomplete utf8 EINVAL");
        CHECK((iconv_close(cd) == 0), "close utf8 errors");
    }
}

static void test_japanese(void) {
    static const uint8_t ja_u8[] = {0xE6, 0x97, 0xA5, 0xE6, 0x9C, 0xAC,
                                    0xE8, 0xAA, 0x9E}; // 日本語
    static const uint8_t ja_sjis[] = {0x93, 0xFA, 0x96, 0x7B, 0x8C, 0xEA};
    static const uint8_t ja_euc[] = {0xC6, 0xFC, 0xCB, 0xDC, 0xB8, 0xEC};
    static const uint8_t ja_iso[] = {0x1B, 0x24, 0x42, 0x46, 0x7C, 0x4B,
                                     0x5C, 0x38, 0x6C};
    static const uint8_t ja_iso_flush[] = {0x1B, 0x24, 0x42, 0x46, 0x7C,
                                           0x4B, 0x5C, 0x38, 0x6C, 0x1B,
                                           0x28, 0x42};
    check_conv("ja utf8->sjis", "Shift_JIS", "UTF-8", ja_u8, sizeof ja_u8,
               ja_sjis, sizeof ja_sjis, false);
    check_conv("ja utf8->euc", "EUC-JP", "UTF-8", ja_u8, sizeof ja_u8,
               ja_euc, sizeof ja_euc, false);
    check_conv("ja utf8->iso", "ISO-2022-JP", "UTF-8", ja_u8, sizeof ja_u8,
               ja_iso, sizeof ja_iso, false);
    check_conv("ja utf8->iso flush", "ISO-2022-JP", "UTF-8", ja_u8,
               sizeof ja_u8, ja_iso_flush, sizeof ja_iso_flush, true);
    check_conv("ja sjis->utf8", "UTF-8", "SHIFT_JIS", ja_sjis,
               sizeof ja_sjis, ja_u8, sizeof ja_u8, false);
    check_conv("ja euc->utf8", "UTF-8", "EUC-JP", ja_euc, sizeof ja_euc,
               ja_u8, sizeof ja_u8, false);
    check_conv("ja iso->utf8", "UTF-8", "ISO-2022-JP", ja_iso, sizeof ja_iso,
               ja_u8, sizeof ja_u8, false);
    // Shift_JIS halfwidth kana and EUC-JP halfwidth kana
    static const uint8_t kana_u8[] = {0xEF, 0xBD, 0xB1}; // U+FF71
    static const uint8_t kana_sjis[] = {0xB1};
    static const uint8_t kana_euc[] = {0x8E, 0xB1};
    check_conv("kana sjis->utf8", "UTF-8", "Shift_JIS", kana_sjis, 1,
               kana_u8, 3, false);
    check_conv("kana utf8->sjis", "Shift_JIS", "UTF-8", kana_u8, 3,
               kana_sjis, 1, false);
    check_conv("kana euc->utf8", "UTF-8", "EUC-JP", kana_euc, 2, kana_u8, 3,
               false);
    // JIS X 0212 (EUC-JP SS3): U+02D8
    static const uint8_t j212_u8[] = {0xCB, 0x98};
    static const uint8_t j212_euc[] = {0x8F, 0xA2, 0xAF};
    check_conv("jis0212 euc->utf8", "UTF-8", "EUC-JP", j212_euc, 3, j212_u8,
               2, false);
    check_conv("jis0212 utf8->euc", "EUC-JP", "UTF-8", j212_u8, 2, j212_euc,
               3, false);
    // JIS X 0208:1978 vs 1990 in ISO-2022-JP
    static const uint8_t iso78_in[] = {0x1B, 0x24, 0x40, 0x30, 0x22};
    static const uint8_t iso90_in[] = {0x1B, 0x24, 0x42, 0x30, 0x22};
    static const uint8_t u555e[] = {0xE5, 0x95, 0x9E};
    static const uint8_t u5516[] = {0xE5, 0x94, 0x96};
    check_conv("iso JIS1978", "UTF-8", "ISO-2022-JP", iso78_in,
               sizeof iso78_in, u555e, sizeof u555e, false);
    check_conv("iso JIS1990", "UTF-8", "ISO-2022-JP", iso90_in,
               sizeof iso90_in, u5516, sizeof u5516, false);
    // backslash / tilde conventions (GNU/FreeBSD iconv)
    static const uint8_t bs_sjis[] = {0x5C, 0x7E};
    static const uint8_t bs_u8[] = {0xC2, 0xA5, 0xE2, 0x80, 0xBE};
    static const uint8_t yen_in[] = {0xC2, 0xA5, 0xE2, 0x80, 0xBE, 0x5C, 0x7E};
    static const uint8_t yen_sjis[] = {0x5C, 0x7E, 0x5C, 0x7E};
    check_conv("sjis backslash/tilde", "UTF-8", "Shift_JIS", bs_sjis, 2,
               bs_u8, 5, false);
    check_conv("utf8 yen/tilde -> sjis", "Shift_JIS", "UTF-8", yen_in, 7,
               yen_sjis, 4, false);
    static const uint8_t iso_yen[] = {0x1B, 0x28, 0x4A, 0x5C, 0x7E, 0x1B,
                                      0x28, 0x42, 0x5C, 0x7E};
    check_conv("utf8 yen/tilde -> iso", "ISO-2022-JP", "UTF-8", yen_in, 7,
               iso_yen, sizeof iso_yen, false);
    // FreeBSD JIS X 0208:1990 table maps 0x213D to U+2014; both U+2014 and
    // U+2015 encode back to 0x213D.
    static const uint8_t jis213d_euc[] = {0xA1, 0xBD};
    static const uint8_t jis213d_sjis[] = {0x81, 0x5C};
    static const uint8_t u2014[] = {0xE2, 0x80, 0x94};
    static const uint8_t u2015[] = {0xE2, 0x80, 0x95};
    check_conv("euc 0x213d", "UTF-8", "EUC-JP", jis213d_euc, 2, u2014, 3,
               false);
    check_conv("sjis 0x213d", "UTF-8", "Shift_JIS", jis213d_sjis, 2, u2014,
               3, false);
    check_conv("u2015 -> euc", "EUC-JP", "UTF-8", u2015, 3, jis213d_euc, 2,
               false);
    check_conv("u2015 -> sjis", "Shift_JIS", "UTF-8", u2015, 3,
               jis213d_sjis, 2, false);
    // ASCII-only destination fails on Japanese
    iconv_t cd = open_ok("ASCII", "UTF-8", "ascii fail");
    if ((cd != (iconv_t)-1)) {
        static const uint8_t in[] = {0x41, 0xE6, 0x97, 0xA5, 0x42};
        char out[16];
        char *ip = (char *)in;
        size_t il = sizeof in;
        char *op = out;
        size_t ol = sizeof out;
        size_t r = iconv(cd, (&ip), (&il), (&op), (&ol));
        CHECK(((((((r == (size_t)-1) && (errno == EILSEQ)) &&
                   ((op - out) == 1)) &&
                  (out[0] == 'A')) && (il == 4)) &&
                 ((const uint8_t *)ip == (&in[1]))),
              "ASCII destination EILSEQ after A");
        ip++;
        il--;
        CHECK((((iconv(cd, (&ip), (&il), (&op), (&ol)) == (size_t)-1) &&
                  (errno == EILSEQ)) && (il == 3)),
              "retry still sees invalid char");
        CHECK((iconv_close(cd) == 0), "close ascii fail");
    }
}

static void test_state_and_e2big(void) {
    // E2BIG: A + emoji -> UTF-16LE, output only 3 bytes
    iconv_t cd = open_ok("UTF-16LE", "UTF-8", "E2BIG");
    if ((cd != (iconv_t)-1)) {
        static const uint8_t in[] = {0x41, 0xF0, 0x9F, 0x98, 0x80};
        char out[16];
        char inbuf[8];
        memcpy(inbuf, in, sizeof in);
        char *ip = inbuf;
        size_t il = sizeof in;
        char *op = out;
        size_t ol = 3;
        size_t r = iconv(cd, (&ip), (&il), (&op), (&ol));
        CHECK(((((((r == (size_t)-1) && (errno == E2BIG)) &&
                   ((op - out) == 2)) &&
                  (ol == 1)) && (il == 4)) &&
                 (ip == (&inbuf[1]))),
              "E2BIG keeps unconverted emoji");
        op = out;
        ol = sizeof out;
        r = iconv(cd, (&ip), (&il), (&op), (&ol));
        CHECK((((((((r == 0) && (il == 0)) && ((op - out) == 4)) &&
                  ((unsigned char)out[0] == 0x3D)) &&
                  ((unsigned char)out[1] == 0xD8)) &&
                  ((unsigned char)out[2] == 0x00)) &&
                  ((unsigned char)out[3] == 0xDE)),
              "E2BIG retry converts emoji");
        CHECK((iconv_close(cd) == 0), "close E2BIG");
    }
    // ISO-2022-JP stateful input and flush/reset
    cd = open_ok("UTF-8", "ISO-2022-JP", "iso state");
    if ((cd != (iconv_t)-1)) {
        static const uint8_t shift[] = {0x1B, 0x24, 0x42};
        static const uint8_t jis[] = {0x21, 0x21};
        static const uint8_t idt[] = {0xE3, 0x80, 0x80};
        char in[8];
        char out[16];
        memcpy(in, shift, sizeof shift);
        char *ip = in;
        size_t il = sizeof shift;
        char *op = out;
        size_t ol = sizeof out;
        CHECK((((iconv(cd, (&ip), (&il), (&op), (&ol)) == 0) &&
                (il == 0)) && (op == out)),
              "shift sequence only consumed");
        memcpy(in, jis, sizeof jis);
        ip = in;
        il = sizeof jis;
        op = out;
        ol = sizeof out;
        CHECK(((((iconv(cd, (&ip), (&il), (&op), (&ol)) == 0) && (il == 0)) &&
                  ((op - out) == 3)) && (memcmp(out, idt, 3) == 0)),
              "JIS char after shift sequence");
        CHECK((iconv_close(cd) == 0), "close iso state");
    }
    // partial escape and split character
    cd = open_ok("UTF-8", "ISO-2022-JP", "iso partial");
    if ((cd != (iconv_t)-1)) {
        static const uint8_t part1[] = {0x1B, 0x24};
        static const uint8_t bad[] = {0x1B, 0x28, 0x58};
        static const uint8_t part2[] = {0x1B, 0x24, 0x42, 0x21};
        static const uint8_t full[] = {0x1B, 0x24, 0x42, 0x21, 0x21};
        static const uint8_t idt[] = {0xE3, 0x80, 0x80};
        char in[8];
        char out[16];
        memcpy(in, part1, sizeof part1);
        char *ip = in;
        size_t il = sizeof part1;
        char *op = out;
        size_t ol = sizeof out;
        CHECK(((((iconv(cd, (&ip), (&il), (&op), (&ol)) == (size_t)-1) &&
                  (errno == EINVAL)) && (il == sizeof part1)) && (op == out)),
              "partial escape EINVAL");
        memcpy(in, bad, sizeof bad);
        ip = in;
        il = sizeof bad;
        op = out;
        ol = sizeof out;
        CHECK((((iconv(cd, (&ip), (&il), (&op), (&ol)) == (size_t)-1) &&
                  (errno == EILSEQ)) && (il == sizeof bad)),
              "invalid escape EILSEQ");
        memcpy(in, part2, sizeof part2);
        ip = in;
        il = sizeof part2;
        op = out;
        ol = sizeof out;
        CHECK(((((iconv(cd, (&ip), (&il), (&op), (&ol)) == (size_t)-1) &&
                  (errno == EINVAL)) && (il == sizeof part2)) && (op == out)),
              "split JIS char EINVAL");
        memcpy(in, full, sizeof full);
        ip = in;
        il = sizeof full;
        op = out;
        ol = sizeof out;
        CHECK(((((iconv(cd, (&ip), (&il), (&op), (&ol)) == 0) && (il == 0)) &&
                  ((op - out) == 3)) && (memcmp(out, idt, 3) == 0)),
              "split JIS char full retry");
        CHECK((iconv_close(cd) == 0), "close iso partial");
    }
    // destination ISO-2022-JP flush buffer too small, then reset discards
    cd = open_ok("ISO-2022-JP", "UTF-8", "iso flush");
    if ((cd != (iconv_t)-1)) {
        static const uint8_t in[] = {0xE3, 0x80, 0x80}; // U+3000
        char inbuf[4];
        char out[16];
        memcpy(inbuf, in, sizeof in);
        char *ip = inbuf;
        size_t il = sizeof in;
        char *op = out;
        size_t ol = sizeof out;
        CHECK((((iconv(cd, (&ip), (&il), (&op), (&ol)) == 0) && (il == 0)) &&
                  ((op - out) == 5)),
              "iso encode JIS char");
        char small[1];
        op = small;
        ol = 2;
        CHECK((((iconv(cd, NULL, NULL, (&op), (&ol)) == (size_t)-1) &&
                  (errno == E2BIG)) && (op == small)),
              "iso flush E2BIG");
        op = out;
        ol = sizeof out;
        CHECK((((((iconv(cd, NULL, NULL, (&op), (&ol)) == 0) &&
                  ((op - out) == 3)) &&
                 ((unsigned char)out[0] == 0x1B)) &&
                ((unsigned char)out[1] == '(')) &&
               ((unsigned char)out[2] == 'B')),
              "iso flush emits ESC ( B");
        op = out;
        ol = sizeof out;
        CHECK(((iconv(cd, NULL, NULL, (&op), (&ol)) == 0) && (op == out)),
              "iso flush second time no bytes");
        // put into JIS state again, then discard reset
        ip = inbuf;
        il = sizeof in;
        op = out;
        ol = sizeof out;
        CHECK(((iconv(cd, (&ip), (&il), (&op), (&ol)) == 0) &&
               ((op - out) == 5)),
              "iso re-enter JIS state");
        CHECK((iconv(cd, NULL, NULL, NULL, NULL) == 0),
              "discard flush allowed");
        op = out;
        ol = sizeof out;
        CHECK(((iconv(cd, NULL, NULL, (&op), (&ol)) == 0) && (op == out)),
              "discarded flush reset state");
        CHECK((iconv_close(cd) == 0), "close iso flush");
    }
    // unmappable char is EILSEQ and the descriptor can be reset/reused
    cd = open_ok("ASCII", "UTF-8", "reset after ilseq");
    if ((cd != (iconv_t)-1)) {
        static const uint8_t bad[] = {0xC3, 0xA9};
        char in[4];
        char out[8];
        memcpy(in, bad, sizeof bad);
        char *ip = in;
        size_t il = sizeof bad;
        char *op = out;
        size_t ol = sizeof out;
        CHECK(((iconv(cd, (&ip), (&il), (&op), (&ol)) == (size_t)-1) &&
                  (errno == EILSEQ)),
              "non-ASCII to ASCII EILSEQ");
        CHECK((iconv(cd, NULL, NULL, NULL, NULL) == 0), "reset after EILSEQ");
        in[0] = 'X';
        ip = in;
        il = 1;
        op = out;
        ol = sizeof out;
        CHECK((((iconv(cd, (&ip), (&il), (&op), (&ol)) == 0) &&
                (out[0] == 'X')) && ((op - out) == 1)),
              "reuse after reset");
        CHECK((iconv_close(cd) == 0), "close reset after ilseq");
    }
}

int main(void) {
    test_open_close();
    test_utf8_utf16();
    test_japanese();
    test_state_and_e2big();
    printf("iconv api: %d OK, %d NG\n", g_ok, g_ng);
    return (((g_ng == 0) ? 0 : 1));
}
