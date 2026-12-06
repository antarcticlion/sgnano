// English predictive completion tests.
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
        printf("ok   %s\n", what);
    }
}

static void expect_true(const char *what, int value) {
    if ((!value)) {
        fprintf(stderr, "FAIL %s\n", what);
        failures++;
    } else {
        printf("ok   %s\n", what);
    }
}

int main(void) {
    sgime_config_t cfg = {0};
    cfg.language = SGIME_LANG_EN;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime)) {
        fprintf(stderr, "could not create the English IME\n");
        return 1;
    }

    expect_true("English is implemented",
                sgime_language_implemented(SGIME_LANG_EN));
    expect("engine name", sgime_engine_name(SGIME_LANG_EN), "Prediction");

    sgime_feed_utf8(ime, "th");
    expect("preedit keeps the typed prefix", sgime_preedit(ime), "th");
    expect_true("prefix shows candidates", sgime_is_converting(ime));
    expect_true("several candidates", (sgime_candidate_count(ime) > 1));
    expect("first completion", sgime_candidate(ime, 0), "the");
    expect("first completion is not selected",
           ((sgime_selected_candidate(ime) < 0) ? "" : "selected"), "");

    sgime_key(ime, SGIME_KEY_NEXT);
    expect("Tab selects the first completion", sgime_preedit(ime), "the");
    sgime_key(ime, SGIME_KEY_NEXT);
    expect("second Tab selects the next completion", sgime_preedit(ime),
           "that");
    sgime_key(ime, SGIME_KEY_PREV);
    expect("Shift+Tab goes back", sgime_preedit(ime), "the");

    sgime_commit(ime, -1);
    expect("commit clears the composition", sgime_preedit(ime), "");
    expect_true("commit clears candidates", (!sgime_is_converting(ime)));

    sgime_feed_utf8(ime, "Th");
    expect("capitalized prefix", sgime_candidate(ime, 0), "The");
    sgime_reset(ime);

    sgime_feed_utf8(ime, "TH");
    expect("uppercase prefix", sgime_candidate(ime, 0), "THE");
    sgime_reset(ime);

    sgime_feed_utf8(ime, "rec");
    expect_true("rec has completions", (sgime_candidate_count(ime) > 0));
    expect("receive is a completion", sgime_candidate(ime, 0), "receive");
    sgime_reset(ime);

    sgime_feed_utf8(ime, "th");
    sgime_key(ime, SGIME_KEY_BACKSPACE);
    expect("backspace removes one character", sgime_preedit(ime), "t");
    expect_true("one-character prefix has no candidates",
                (!sgime_is_converting(ime)));
    sgime_key(ime, SGIME_KEY_BACKSPACE);
    expect("backspace empties the composition", sgime_preedit(ime), "");

    sgime_feed_utf8(ime, "zz");
    expect_true("unknown prefix has no candidates",
                (!sgime_is_converting(ime)));
    expect("unknown prefix stays as typed", sgime_preedit(ime), "zz");
    sgime_reset(ime);

    expect_true("language switches to English",
                (sgime_set_language(ime, SGIME_LANG_EN) == SGIME_OK));
    sgime_destroy(ime);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("all English completion tests passed\n");
    return 0;
}
