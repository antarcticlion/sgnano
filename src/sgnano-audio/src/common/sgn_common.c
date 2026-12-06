// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors

#include "sgn_common.h"

const char *sgn_strerror(int err) {
    switch (err) {
    case SGN_OK:
        return "ok";
    case SGN_EINVAL:
        return "invalid argument";
    case SGN_ENOMEM:
        return "out of memory";
    case SGN_EIO:
        return "I/O error";
    case SGN_EUNSUP:
        return "unsupported";
    case SGN_ESTATE:
        return "invalid state";
    case SGN_EAGAIN:
        return "try again";
    default:
        return "unknown error";
    }
}
