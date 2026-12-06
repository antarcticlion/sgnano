// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors

#include "sgn_audio.h"

#include <cassert>
#include <cstring>

int main() {
    sgn_fm_config_t config;
    sgn_fm_config_default(&config);
    assert(config.clock_hz == 3579545u);

    sgn_fm_t fm;
    std::memset(&fm, 0, sizeof(fm));
    assert(sgn_fm_init(&fm, &config) == SGN_OK);
    assert(sgn_fm_get_gain(&fm) == 32768);
    return 0;
}
