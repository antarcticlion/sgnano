// Mainland Simplified Chinese Pinyin tests.
#include "sgnanoime.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

static void expect(const char *what, const char *got, const char *want) {
    if ((strcmp((got ? got : ""), want) != 0)) {
        fprintf(stderr, "FAIL %s: got \"%s\", want \"%s\"\n", what,
                (got ? got : "(null)"), want);
        failures++;
    } else {
        printf("ok   %s: \"%s\"\n", what, got);
    }
}

static void expect_true(const char *what, int ok) {
    if ((!ok)) {
        fprintf(stderr, "FAIL %s\n", what);
        failures++;
    } else {
        printf("ok   %s\n", what);
    }
}

static void type(sgime_t *ime, const char *s) {
    for (const char *p = s; (*p); (p++))
        sgime_key(ime, (unsigned char)(*p));
}

int main(void) {
    sgime_config_t cfg = {0};
    cfg.language = SGIME_LANG_ZH_CN;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime)) {
        fprintf(stderr, "could not create the Pinyin IME\n");
        return 1;
    }

    expect_true("Pinyin is implemented",
                sgime_language_implemented(SGIME_LANG_ZH_CN));
    expect("engine name", sgime_engine_name(SGIME_LANG_ZH_CN), "Pinyin");
    expect("language code", sgime_language_code(SGIME_LANG_ZH_CN), "zh-CN");
    expect_true("zh-CN is the language code",
                (sgime_language_from_code("zh-CN") == SGIME_LANG_ZH_CN));
    expect_true("zh-Hans is an alias for zh-CN",
                (sgime_language_from_code("zh-Hans") == SGIME_LANG_ZH_CN));

    type(ime, "nihao");
    expect("Pinyin preedit", sgime_preedit(ime), "你好");
    expect("Pinyin first candidate", sgime_candidate(ime, 0), "你好");
    expect_true("Pinyin conversion is active", sgime_is_converting(ime));
    expect("Space commits the candidate",
           ((sgime_key(ime, SGIME_KEY_SPACE) == SGIME_EVENT_COMMITTED)
                ? "true"
                : "false"),
           "true");
    expect("commit clears the input", sgime_preedit(ime), "");
    sgime_reset(ime);

    type(ime, "zhongguo");
    expect("zhongguo", sgime_candidate(ime, 0), "中国");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "zhong1guo2");
    expect("tone input", sgime_candidate(ime, 0), "中国");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "shi2");
    expect("tone 2 ranks 十", sgime_candidate(ime, 0), "十");
    sgime_reset(ime);
    type(ime, "shi4");
    expect("tone 4 ranks 是", sgime_candidate(ime, 0), "是");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "ni3hao3");
    expect("tone input phrase", sgime_candidate(ime, 0), "你好");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "xie4xie5");
    expect("neutral tone pattern", sgime_candidate(ime, 0), "谢谢");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "ni3hao");
    expect("partial tone input still works", sgime_candidate(ime, 0), "你好");
    sgime_key(ime, SGIME_KEY_BACKSPACE);
    expect("backspace removes a tone digit", sgime_preedit(ime), "ni3ha");
    sgime_reset(ime);

    type(ime, "beijing");
    expect("beijing", sgime_candidate(ime, 0), "北京");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "zongguo");
    expect("fuzzy z/zh", sgime_candidate(ime, 0), "中国");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "sanghai");
    expect("fuzzy sh/s + ang/an", sgime_candidate(ime, 0), "上海");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "cancen");
    expect("fuzzy ch/c + eng/en", sgime_candidate(ime, 0), "长城");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "saanxi");
    expect("fuzzy shaanxi", sgime_candidate(ime, 0), "陕西");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "len");
    expect("n/l initial len", sgime_candidate(ime, 0), "人");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "liunai");
    expect("n/l initials in a word", sgime_candidate(ime, 0), "牛奶");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "woshishui");
    expect("context chooses 我是谁", sgime_candidate(ime, 0), "我是谁");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "tashishui");
    expect("context chooses 他是谁", sgime_candidate(ime, 0), "他是谁");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "womenyiqiquxuexiao");
    expect("context chooses a longer sentence", sgime_candidate(ime, 0),
           "我们一起去学校");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "kanzhaopian");
    expect("expanded context vocabulary", sgime_candidate(ime, 0), "看照片");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "shenti");
    expect("expanded vocabulary 身体", sgime_candidate(ime, 0), "身体");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "lelao");
    expect("r/n initials in a word", sgime_candidate(ime, 0), "热闹");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "lar");
    expect("erhua n/l", sgime_candidate(ime, 0), "那儿");
    sgime_key(ime, SGIME_KEY_NEXT);
    expect("erhua alternate", sgime_preedit(ime), "哪儿");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "li3");
    expect("tone + n/l picks 你", sgime_candidate(ime, 0), "你");
    sgime_reset(ime);
    type(ime, "li4");
    expect("tone + n/l picks 日", sgime_candidate(ime, 0), "日");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "xiexie");
    expect("xiexie", sgime_candidate(ime, 0), "谢谢");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "shurufa");
    expect("shurufa", sgime_candidate(ime, 0), "输入法");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "woaibeijing");
    expect("segmented phrase", sgime_candidate(ime, 0), "我爱北京");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "chongqing");
    expect("chongqing", sgime_candidate(ime, 0), "重庆");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "shaanxi");
    expect("shaanxi", sgime_candidate(ime, 0), "陕西");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "shanxi");
    expect("shanxi", sgime_candidate(ime, 0), "山西");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "zher");
    expect("zher", sgime_candidate(ime, 0), "这儿");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "nar");
    expect("nar first candidate", sgime_candidate(ime, 0), "那儿");
    sgime_key(ime, SGIME_KEY_NEXT);
    expect("nar second candidate", sgime_preedit(ime), "哪儿");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "nage");
    expect("nage first candidate", sgime_candidate(ime, 0), "那个");
    sgime_key(ime, SGIME_KEY_NEXT);
    expect("Tab selects the other nage", sgime_preedit(ime), "哪个");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "NiHao");
    expect("upper-case pinyin", sgime_candidate(ime, 0), "你好");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "niha");
    expect("incomplete input is kept", sgime_preedit(ime), "niha");
    expect_true("incomplete input has no candidates",
                (!sgime_is_converting(ime)));
    sgime_key(ime, SGIME_KEY_BACKSPACE);
    expect("backspace removes one letter", sgime_preedit(ime), "nih");
    sgime_reset(ime);

    type(ime, "zzz");
    expect_true("unknown input has no candidates", (!sgime_is_converting(ime)));
    sgime_key(ime, SGIME_KEY_ESC);
    expect("Esc clears the input", sgime_preedit(ime), "");

    sgime_destroy(ime);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("all Pinyin tests passed\n");
    return 0;
}
