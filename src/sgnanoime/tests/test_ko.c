// Korean 2-beolsik composition tests.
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
    cfg.language = SGIME_LANG_KO;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime)) {
        fprintf(stderr, "could not create the Korean IME\n");
        return 1;
    }

    expect_true("Korean is implemented",
                sgime_language_implemented(SGIME_LANG_KO));
    expect("engine name", sgime_engine_name(SGIME_LANG_KO), "2-beolsik");

    type(ime, "gksrmf");
    expect("gksrmf", sgime_preedit(ime), "한글");
    expect_true("composition is not candidate conversion",
                (!sgime_is_converting(ime)));

    sgime_key(ime, SGIME_KEY_BACKSPACE);
    expect("backspace removes one jamo", sgime_preedit(ime), "한그");
    sgime_reset(ime);

    type(ime, "dkssud");
    expect("dkssud", sgime_preedit(ime), "안녕");
    sgime_reset(ime);

    type(ime, "rk");
    expect("rk", sgime_preedit(ime), "가");
    sgime_reset(ime);

    type(ime, "rksk");
    expect("rksk moves the final consonant", sgime_preedit(ime), "가나");
    sgime_reset(ime);

    type(ime, "Rk");
    expect("shift+R is a double consonant", sgime_preedit(ime), "까");
    sgime_reset(ime);

    type(ime, "dhk");
    expect("dhk is a compound vowel", sgime_preedit(ime), "와");
    sgime_reset(ime);

    type(ime, "qk");
    expect("qk", sgime_preedit(ime), "바");
    sgime_reset(ime);

    type(ime, "gks");
    expect_true("prediction is active", sgime_is_converting(ime));
    expect("first prediction", sgime_candidate(ime, 0), "한국");
    sgime_key(ime, SGIME_KEY_NEXT);
    expect("Tab selects a prediction", sgime_preedit(ime), "한국");
    sgime_commit(ime, -1);
    expect("prediction commits and clears", sgime_preedit(ime), "");
    expect_true("prediction is cleared", (!sgime_is_converting(ime)));
    sgime_reset(ime);

    type(ime, "gks");
    sgime_key(ime, SGIME_KEY_ESC);
    expect_true("Esc closes prediction", (!sgime_is_converting(ime)));
    expect("Esc keeps the Hangul composition", sgime_preedit(ime), "한");
    sgime_reset(ime);

    type(ime, "r");
    expect("standalone consonant", sgime_preedit(ime), "ㄱ");
    sgime_reset(ime);
    type(ime, "k");
    expect("standalone vowel", sgime_preedit(ime), "ㅏ");
    sgime_reset(ime);

    type(ime, "gksrmf");
    expect("commit preview", sgime_preedit(ime), "한글");
    sgime_commit(ime, -1);
    expect("commit clears the composition", sgime_preedit(ime), "");

    sgime_destroy(ime);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("all Korean composition tests passed\n");
    return 0;
}
