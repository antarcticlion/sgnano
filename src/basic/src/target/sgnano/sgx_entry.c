/*
 * sgx_entry.c - sgnano SGX entry point for sgbasic.sgx
 */
#include "sgx_api.h"

int sgbasic_main(int argc, char **argv);

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return sgbasic_main(argc, argv);
}
