// ファームの C の関数の並び（2026-12-19、ABI 5.49）。sgx_dfuncs.inc の続きとして、同じ表（API の double_funcs）で渡す。
// 各 SGX が同じ関数の写しを持たないため（strcmp は 76 本、64 ビットの割り算は 27 本に入っていた）。
// 読み手と決まりは sgx_dfuncs.inc と同じ: ファーム（src/sgx/sgx.c の表）・SDK（sgx_dmath.S）・CMake（--wrap）。
// 並びを変えない。足すときは末尾に。使うプログラムの見出しの版は sgx_link.py が 5.49 に上げる。
//   SGX_DF(名前)  ファームの同じ名前の関数
//   SGX_DFR(名前) ファームでは pico_float の版に向け直されている関数の、newlib の元の版（答えを前と同じにするため）
// errno を書く関数（strtol など）は入れない（ファームの errno に書いてしまう）
SGX_DF(memcpy)
SGX_DF(memmove)
SGX_DF(memset)
SGX_DF(memchr)
SGX_DF(strlen)
SGX_DF(strcmp)
SGX_DF(strncmp)
SGX_DF(strchr)
SGX_DF(strrchr)
SGX_DF(strstr)
SGX_DF(qsort)
SGX_DF(__aeabi_ldivmod)
SGX_DF(__aeabi_uldivmod)
SGX_DFR(sinf)
SGX_DFR(cosf)
SGX_DFR(tanf)
SGX_DF(sgx_hf_malloc)
SGX_DF(sgx_hf_free)
SGX_DF(sgx_hf_realloc)
SGX_DF(sgx_hf_reserve)
SGX_DF(sgx_hf_add_region)
