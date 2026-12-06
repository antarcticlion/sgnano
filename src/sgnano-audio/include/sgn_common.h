#ifndef SGN_COMMON_H
#define SGN_COMMON_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SGN_AUDIO_VERSION_MAJOR 0
#define SGN_AUDIO_VERSION_MINOR 6
#define SGN_AUDIO_VERSION_PATCH 0

/* Error codes. All API functions return 0 (SGN_OK) or a negative value. */
typedef enum sgn_result {
    SGN_OK = 0,
    SGN_EINVAL = -1, /* invalid argument */
    SGN_ENOMEM = -2, /* out of memory (caller-provided arena too small) */
    SGN_EIO = -3,    /* I/O error */
    SGN_EUNSUP = -4, /* unsupported feature or format */
    SGN_ESTATE = -5, /* invalid state / not initialized */
    SGN_EAGAIN = -6  /* try again (would block) */
} sgn_result_t;

/* Returns a static English error string. Never returns NULL. */
const char *sgn_strerror(int err);

#ifdef __cplusplus
}
#endif

#endif /* SGN_COMMON_H */
