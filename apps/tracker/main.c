// SGNO TRACKER - SGX entry point (ABI 3.0).
//
// The mruby implementation in src/*.rb remains the reference.  This C port
// preserves its screen layout, key bindings, song format, and playback rules.
#include <stdint.h>
#include <string.h>

#include "tracker.h"

// A writable, initialised global.  Besides being used as a sanity check it
// keeps .data non-empty, which sgx_link.py expects when it compares the
// image size in the header with the generated file.
static volatile uint32_t image_magic = 0x54524B31u; // "TRK1"

static void log_line(const char *text) {
    if ((sgx && sgx->log))
        sgx->log(text, (unsigned)strlen(text));
}

static void shutdown_screen(void) {
    audio_all_off();
    if ((sgx && sgx->text_clear)) {
        sgx->text_clear(T_ATTR(TEXT_WHITE, TEXT_BLACK, 0));
    }
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;

    if ((image_magic != 0x54524B31u))
        return 1;
    if ((!api))
        return 1;
    if ((api->abi_major != SGX_ABI_MAJOR)) {
        log_line("SGNO TRACKER: incompatible SGX ABI\n");
        return 1;
    }
    if (api->set_mode) {
        const char *why = api->set_mode(SGX_MODE_TEXT);
        if (why) {
            log_line(why);
            return 1;
        }
    }
    if (api->text_clear) {
        api->text_clear(T_ATTR(TEXT_WHITE, TEXT_BLACK, 0));
    }

    // Large structures live in .bss: the default SGX stack is only 16 KB.
    static App app;
    const char *work_dir = ((api->program_dir ? api->program_dir() : "A:/"));
    app_init((&app), NULL, work_dir);
    if ((((argc > 1) && argv[1]) && argv[1][0]))
        (void)app_load_song((&app),
                            argv[1]); // built-in: .SGT/.SMF from the filer
    audio_init();
    app.needs_draw = true;

    while (app.running) {
        app_tick((&app), (api->ms ? api->ms() : 0));

        int k;
        while (((k = api->key(false)) >= 0)) {
            // UART keys carry SGX_KEY_UART; strip it before dispatching.
            k &= 0xFFFF;
            if ((k == 0))
                continue;
            app_handle_key((&app), k);
            if ((!app.running))
                break;
        }
        if ((!app.running))
            break;
        if ((api->stop_requested && api->stop_requested()))
            break;
        if (api->wait_frames)
            api->wait_frames(1);
    }

    shutdown_screen();
    return 0;
}
