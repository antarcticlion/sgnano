// SGX の strtod / strtof（ABI 5.48 の口）: 確保をしない、正しく丸める版（2026-12-18、sgx_strtod.c）
#ifndef SGNANO_SGX_STRTOD_H
#define SGNANO_SGX_STRTOD_H

double sgx_strtod(const char *s, char **end);
float sgx_strtof(const char *s, char **end);

#endif
