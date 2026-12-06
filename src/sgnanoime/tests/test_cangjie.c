// Cangjie tests.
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
    cfg.language = SGIME_LANG_ZH_HK;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime)) {
        fprintf(stderr, "could not create the Cangjie IME\n");
        return 1;
    }

    expect_true("Cangjie is implemented",
                sgime_language_implemented(SGIME_LANG_ZH_HK));
    expect("language code", sgime_language_code(SGIME_LANG_ZH_HK), "zh-HK");
    expect("engine name", sgime_engine_name(SGIME_LANG_ZH_HK), "Cangjie");

    type(ime, "A");
    expect("A first candidate", sgime_candidate(ime, 0), "日");
    expect_true("A opens candidates", sgime_is_converting(ime));
    sgime_commit(ime, -1);
    expect("commit clears the code", sgime_preedit(ime), "");
    sgime_reset(ime);

    type(ime, "AB");
    expect("AB first candidate", sgime_candidate(ime, 0), "明");
    sgime_key(ime, SGIME_KEY_SPACE);
    expect("Space commits", sgime_preedit(ime), "");
    sgime_reset(ime);

    type(ime, "L");
    expect("L first candidate", sgime_candidate(ime, 0), "中");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "VND");
    expect("VND first candidate", sgime_candidate(ime, 0), "好");
    sgime_commit(ime, -1);
    sgime_reset(ime);

    type(ime, "AB");
    sgime_key(ime, SGIME_KEY_BACKSPACE);
    expect("backspace removes one code", sgime_reading(ime), "A");
    expect("backspace re-converts", sgime_candidate(ime, 0), "日");
    sgime_key(ime, SGIME_KEY_ESC);
    expect("Esc clears", sgime_preedit(ime), "");

    type(ime, "A");
    expect_true("candidate preview", (sgime_preedit(ime)[0] != '\0'));
    sgime_reset(ime);

    sgime_destroy(ime);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("all Cangjie tests passed\n");
    return 0;
}
