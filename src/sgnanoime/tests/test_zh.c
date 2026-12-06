// Taiwan Traditional Chinese Zhuyin tests.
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
    cfg.language = SGIME_LANG_ZH;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime)) {
        fprintf(stderr, "could not create the Chinese IME\n");
        return 1;
    }

    expect_true("Chinese is implemented",
                sgime_language_implemented(SGIME_LANG_ZH));
    expect("engine name", sgime_engine_name(SGIME_LANG_ZH), "Zhuyin");
    expect("language code", sgime_language_code(SGIME_LANG_ZH), "zh-TW");
    expect_true("zh-TW is the language code",
                (sgime_language_from_code("zh-TW") == SGIME_LANG_ZH));
    expect_true("zh is an alias for zh-TW",
                (sgime_language_from_code("zh") == SGIME_LANG_ZH));

    type(ime, "w96j0 ");
    expect("Taiwan reading", sgime_reading(ime), "ㄊㄞˊㄨㄢ");
    expect_true("Taiwan has candidates", sgime_is_converting(ime));
    expect("Taiwan first candidate", sgime_candidate(ime, 0), "台灣");
    expect("Taiwan selected preview", sgime_preedit(ime), "台灣");
    sgime_key(ime, SGIME_KEY_NEXT);
    expect("Tab selects the traditional form", sgime_preedit(ime), "臺灣");
    expect("Space commits the selected candidate",
           ((sgime_key(ime, SGIME_KEY_SPACE) == SGIME_EVENT_COMMITTED)
                ? "true"
                : "false"),
           "true");
    expect("commit clears the composition", sgime_preedit(ime), "");
    expect_true("conversion is cleared", (!sgime_is_converting(ime)));
    sgime_reset(ime);

    type(ime, "su3cl3");
    expect("hello first candidate", sgime_candidate(ime, 0), "你好");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "vu,4vu,4");
    expect("thanks first candidate", sgime_candidate(ime, 0), "謝謝");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "ji394w96j0 ");
    expect("segmented phrase", sgime_candidate(ime, 0), "我愛台灣");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "ji34g4w96j0 bp6");
    expect("segmented sentence", sgime_candidate(ime, 0), "我是台灣人");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "ji3vu3cj0 w96j0 ");
    expect("segmented with a two-syllable word", sgime_candidate(ime, 0),
           "我喜歡台灣");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "ji3g4go6");
    expect("context chooses 我是誰", sgime_candidate(ime, 0), "我是誰");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "ji3g4gjo3");
    expect("context chooses 我是水", sgime_candidate(ime, 0), "我是水");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "w8 g4go6");
    expect("context chooses 他是誰", sgime_candidate(ime, 0), "他是誰");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "d045l4qu04");
    expect("expanded context vocabulary", sgime_candidate(ime, 0), "看照片");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "gp wu3");
    expect("expanded vocabulary 身體", sgime_candidate(ime, 0), "身體");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "rup wu0 wu0 fu4cp3cl3");
    expect("segmented time phrase", sgime_candidate(ime, 0), "今天天氣很好");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "up6c;6");
    expect("expanded vocabulary", sgime_candidate(ime, 0), "銀行");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "w961o3tk 504");
    expect("expanded place name", sgime_candidate(ime, 0), "台北車站");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "w96");
    expect("tone mark in the preedit", sgime_preedit(ime), "ㄊㄞˊ");
    sgime_key(ime, SGIME_KEY_BACKSPACE);
    expect("backspace removes the tone", sgime_preedit(ime), "ㄊㄞ");
    expect_true("an open syllable has no candidates",
                (!sgime_is_converting(ime)));
    sgime_reset(ime);

    type(ime, "w96j0 ");
    expect_true("Esc closes the candidates", sgime_is_converting(ime));
    sgime_key(ime, SGIME_KEY_ESC);
    expect_true("Esc clears the conversion", (!sgime_is_converting(ime)));
    expect("Esc clears the reading", sgime_preedit(ime), "");
    sgime_reset(ime);

    type(ime, "su3cl3");
    expect("commit preview", sgime_preedit(ime), "你好");
    sgime_commit(ime, -1);
    expect("commit clears the pending reading", sgime_preedit(ime), "");
    expect("reading is cleared", sgime_reading(ime), "");

    sgime_destroy(ime);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("all Chinese Zhuyin tests passed\n");
    return 0;
}
