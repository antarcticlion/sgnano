#!/usr/bin/env python3
"""sgcc 標準ヘッダ (C99) の必須マクロ・型・関数の一覧 (2026-12-17)。

チェックリスト docs/notes/sgcc_headers_checklist.md と test_sgcc_headers.py が参照する。
"""

SPEC = {
    'assert.h': {
        'macros': ['assert'],
        'notes': 'assert(式) は条件が偽のとき診断を出して異常終了する。NDEBUG 定義時は何もしない。NDEBUG を切り替えて再インクルードできること。',
    },
    'complex.h': {
        'macros': ['complex', '_Complex_I', 'I'],
        'functions': ['cacos', 'cacosf', 'cacosl', 'casin', 'casinf', 'casinl', 'catan', 'catanf', 'catanl', 'ccos', 'ccosf', 'ccosl', 'csin', 'csinf', 'csinl', 'ctan', 'ctanf', 'ctanl', 'cacosh', 'cacoshf', 'cacoshl', 'casinh', 'casinhf', 'casinhl', 'catanh', 'catanhf', 'catanhl', 'ccosh', 'ccoshf', 'ccoshl', 'csinh', 'csinhf', 'csinhl', 'ctanh', 'ctanhf', 'ctanhl', 'cexp', 'cexpf', 'cexpl', 'clog', 'clogf', 'clogl', 'cabs', 'cabsf', 'cabsl', 'cpow', 'cpowf', 'cpowl', 'csqrt', 'csqrtf', 'csqrtl', 'carg', 'cargf', 'cargl', 'cimag', 'cimagf', 'cimagl', 'conj', 'conjf', 'conjl', 'cproj', 'cprojf', 'cprojl', 'creal', 'crealf', 'creall'],
        'notes': 'C99 の複素関数は double/float/long double の 3 系統。円周率・虚数単位の扱いと分岐（cproj）も確認する。',
    },
    'ctype.h': {
        'functions': ['isalnum', 'isalpha', 'isblank', 'iscntrl', 'isdigit', 'isgraph', 'islower', 'isprint', 'ispunct', 'isspace', 'isupper', 'isxdigit', 'tolower', 'toupper'],
        'notes': 'C ロケールの ASCII 全文字（0〜127）と EOF(-1) で判定・変換を確認する。引数は unsigned char の値か EOF に限る。',
    },
    'errno.h': {
        'macros': ['EDOM', 'EILSEQ', 'ERANGE'],
        'objects': ['errno'],
        'notes': 'errno は int の変更可能な左辺値。EDOM・EILSEQ・ERANGE は正の定数式。全ターゲットで参照・代入できること。',
    },
    'fenv.h': {
        'macros': ['FE_DIVBYZERO', 'FE_INEXACT', 'FE_INVALID', 'FE_OVERFLOW', 'FE_UNDERFLOW', 'FE_ALL_EXCEPT', 'FE_DOWNWARD', 'FE_TONEAREST', 'FE_TOWARDZERO', 'FE_UPWARD', 'FE_DFL_ENV'],
        'types': ['fenv_t', 'fexcept_t'],
        'functions': ['feclearexcept', 'fegetexceptflag', 'feraiseexcept', 'fesetexceptflag', 'fetestexcept', 'fegetround', 'fesetround', 'fegetenv', 'feholdexcept', 'fesetenv', 'feupdateenv'],
        'notes': '例外フラグの設定・取得・クリア・保存・復元と丸めモードの取得・設定を確認する。非 M33 は実 FPU が無いので仕様決めが必要。',
    },
    'float.h': {
        'macros': ['FLT_RADIX', 'FLT_MANT_DIG', 'DBL_MANT_DIG', 'LDBL_MANT_DIG', 'FLT_DIG', 'DBL_DIG', 'LDBL_DIG', 'FLT_MIN_EXP', 'DBL_MIN_EXP', 'LDBL_MIN_EXP', 'FLT_MIN_10_EXP', 'DBL_MIN_10_EXP', 'LDBL_MIN_10_EXP', 'FLT_MAX_EXP', 'DBL_MAX_EXP', 'LDBL_MAX_EXP', 'FLT_MAX_10_EXP', 'DBL_MAX_10_EXP', 'LDBL_MAX_10_EXP', 'FLT_MAX', 'DBL_MAX', 'LDBL_MAX', 'FLT_EPSILON', 'DBL_EPSILON', 'LDBL_EPSILON', 'FLT_MIN', 'DBL_MIN', 'LDBL_MIN', 'FLT_ROUNDS', 'FLT_EVAL_METHOD', 'DECIMAL_DIG'],
        'notes': '各値がコンパイル時定数として使えること。long double は現状 double と同値でよい。',
    },
    'inttypes.h': {
        'macros': ['PRId8', 'PRId16', 'PRId32', 'PRId64', 'PRIdLEAST8', 'PRIdLEAST16', 'PRIdLEAST32', 'PRIdLEAST64', 'PRIdFAST8', 'PRIdFAST16', 'PRIdFAST32', 'PRIdFAST64', 'PRIdMAX', 'PRIdPTR', 'PRIi8', 'PRIi16', 'PRIi32', 'PRIi64', 'PRIiLEAST8', 'PRIiLEAST16', 'PRIiLEAST32', 'PRIiLEAST64', 'PRIiFAST8', 'PRIiFAST16', 'PRIiFAST32', 'PRIiFAST64', 'PRIiMAX', 'PRIiPTR', 'PRIo8', 'PRIo16', 'PRIo32', 'PRIo64', 'PRIoLEAST8', 'PRIoLEAST16', 'PRIoLEAST32', 'PRIoLEAST64', 'PRIoFAST8', 'PRIoFAST16', 'PRIoFAST32', 'PRIoFAST64', 'PRIoMAX', 'PRIoPTR', 'PRIu8', 'PRIu16', 'PRIu32', 'PRIu64', 'PRIuLEAST8', 'PRIuLEAST16', 'PRIuLEAST32', 'PRIuLEAST64', 'PRIuFAST8', 'PRIuFAST16', 'PRIuFAST32', 'PRIuFAST64', 'PRIuMAX', 'PRIuPTR', 'PRIx8', 'PRIx16', 'PRIx32', 'PRIx64', 'PRIxLEAST8', 'PRIxLEAST16', 'PRIxLEAST32', 'PRIxLEAST64', 'PRIxFAST8', 'PRIxFAST16', 'PRIxFAST32', 'PRIxFAST64', 'PRIxMAX', 'PRIxPTR', 'PRIX8', 'PRIX16', 'PRIX32', 'PRIX64', 'PRIXLEAST8', 'PRIXLEAST16', 'PRIXLEAST32', 'PRIXLEAST64', 'PRIXFAST8', 'PRIXFAST16', 'PRIXFAST32', 'PRIXFAST64', 'PRIXMAX', 'PRIXPTR', 'SCNd8', 'SCNd16', 'SCNd32', 'SCNd64', 'SCNdLEAST8', 'SCNdLEAST16', 'SCNdLEAST32', 'SCNdLEAST64', 'SCNdFAST8', 'SCNdFAST16', 'SCNdFAST32', 'SCNdFAST64', 'SCNdMAX', 'SCNdPTR', 'SCNi8', 'SCNi16', 'SCNi32', 'SCNi64', 'SCNiLEAST8', 'SCNiLEAST16', 'SCNiLEAST32', 'SCNiLEAST64', 'SCNiFAST8', 'SCNiFAST16', 'SCNiFAST32', 'SCNiFAST64', 'SCNiMAX', 'SCNiPTR', 'SCNo8', 'SCNo16', 'SCNo32', 'SCNo64', 'SCNoLEAST8', 'SCNoLEAST16', 'SCNoLEAST32', 'SCNoLEAST64', 'SCNoFAST8', 'SCNoFAST16', 'SCNoFAST32', 'SCNoFAST64', 'SCNoMAX', 'SCNoPTR', 'SCNu8', 'SCNu16', 'SCNu32', 'SCNu64', 'SCNuLEAST8', 'SCNuLEAST16', 'SCNuLEAST32', 'SCNuLEAST64', 'SCNuFAST8', 'SCNuFAST16', 'SCNuFAST32', 'SCNuFAST64', 'SCNuMAX', 'SCNuPTR', 'SCNx8', 'SCNx16', 'SCNx32', 'SCNx64', 'SCNxLEAST8', 'SCNxLEAST16', 'SCNxLEAST32', 'SCNxLEAST64', 'SCNxFAST8', 'SCNxFAST16', 'SCNxFAST32', 'SCNxFAST64', 'SCNxMAX', 'SCNxPTR'],
        'types': ['imaxdiv_t', 'intmax_t', 'uintmax_t'],
        'functions': ['imaxabs', 'imaxdiv', 'strtoimax', 'strtoumax', 'wcstoimax', 'wcstoumax'],
        'notes': 'PRId32 等は各ターゲットの int32_t の実型（int か long）に合う長さ修飾子を付ける。PRI* と SCN* の組み合わせを printf/scanf で確認する。',
    },
    'iso646.h': {
        'macros': ['and', 'and_eq', 'bitand', 'bitor', 'compl', 'not', 'not_eq', 'or', 'or_eq', 'xor', 'xor_eq'],
        'notes': '各マクロが対応する演算子に展開され、同じ式が等価であることを確認する。',
    },
    'limits.h': {
        'macros': ['CHAR_BIT', 'SCHAR_MIN', 'SCHAR_MAX', 'UCHAR_MAX', 'CHAR_MIN', 'CHAR_MAX', 'MB_LEN_MAX', 'SHRT_MIN', 'SHRT_MAX', 'USHRT_MAX', 'INT_MIN', 'INT_MAX', 'UINT_MAX', 'LONG_MIN', 'LONG_MAX', 'ULONG_MAX', 'LLONG_MIN', 'LLONG_MAX', 'ULLONG_MAX'],
        'notes': 'ターゲットのデータモデル（int 16/32、long 32、long long 64、char 符号なし）に合う値であること。',
    },
    'locale.h': {
        'macros': ['LC_ALL', 'LC_COLLATE', 'LC_CTYPE', 'LC_MONETARY', 'LC_NUMERIC', 'LC_TIME'],
        'types': ['struct lconv'],
        'functions': ['setlocale', 'localeconv'],
        'notes': 'C ロケールの setlocale/localeconv と struct lconv の C99 フィールド（int_* を含む）を確認する。',
    },
    'math.h': {
        'macros': ['HUGE_VAL', 'HUGE_VALF', 'HUGE_VALL', 'INFINITY', 'NAN', 'FP_INFINITE', 'FP_NAN', 'FP_NORMAL', 'FP_SUBNORMAL', 'FP_ZERO', 'FP_ILOGB0', 'FP_ILOGBNAN', 'MATH_ERRNO', 'MATH_ERREXCEPT', 'math_errhandling', 'fpclassify', 'isfinite', 'isinf', 'isnan', 'isnormal', 'signbit', 'isgreater', 'isgreaterequal', 'isless', 'islessequal', 'islessgreater', 'isunordered'],
        'types': ['float_t', 'double_t'],
        'functions': ['acos', 'acosf', 'acosl', 'asin', 'asinf', 'asinl', 'atan', 'atanf', 'atanl', 'atan2', 'atan2f', 'atan2l', 'cos', 'cosf', 'cosl', 'sin', 'sinf', 'sinl', 'tan', 'tanf', 'tanl', 'acosh', 'acoshf', 'acoshl', 'asinh', 'asinhf', 'asinhl', 'atanh', 'atanhf', 'atanhl', 'cosh', 'coshf', 'coshl', 'sinh', 'sinhf', 'sinhl', 'tanh', 'tanhf', 'tanhl', 'exp', 'expf', 'expl', 'exp2', 'exp2f', 'exp2l', 'expm1', 'expm1f', 'expm1l', 'frexp', 'frexpf', 'frexpl', 'ilogb', 'ilogbf', 'ilogbl', 'ldexp', 'ldexpf', 'ldexpl', 'log', 'logf', 'logl', 'log10', 'log10f', 'log10l', 'log1p', 'log1pf', 'log1pl', 'log2', 'log2f', 'log2l', 'logb', 'logbf', 'logbl', 'modf', 'modff', 'modfl', 'scalbn', 'scalbnf', 'scalbnl', 'scalbln', 'scalblnf', 'scalblnl', 'cbrt', 'cbrtf', 'cbrtl', 'fabs', 'fabsf', 'fabsl', 'hypot', 'hypotf', 'hypotl', 'pow', 'powf', 'powl', 'sqrt', 'sqrtf', 'sqrtl', 'erf', 'erff', 'erfl', 'erfc', 'erfcf', 'erfcl', 'lgamma', 'lgammaf', 'lgammal', 'tgamma', 'tgammaf', 'tgammal', 'ceil', 'ceilf', 'ceill', 'floor', 'floorf', 'floorl', 'nearbyint', 'nearbyintf', 'nearbyintl', 'rint', 'rintf', 'rintl', 'lrint', 'lrintf', 'lrintl', 'llrint', 'llrintf', 'llrintl', 'round', 'roundf', 'roundl', 'lround', 'lroundf', 'lroundl', 'llround', 'llroundf', 'llroundl', 'trunc', 'truncf', 'truncl', 'fmod', 'fmodf', 'fmodl', 'remainder', 'remainderf', 'remainderl', 'remquo', 'remquof', 'remquol', 'copysign', 'copysignf', 'copysignl', 'nan', 'nanf', 'nanl', 'nextafter', 'nextafterf', 'nextafterl', 'nexttoward', 'nexttowardf', 'nexttowardl', 'fdim', 'fdimf', 'fdiml', 'fmax', 'fmaxf', 'fmaxl', 'fmin', 'fminf', 'fminl', 'fma', 'fmaf', 'fmal'],
        'notes': '定数・分類・比較マクロ、各関数の代表値（0、±1、±∞、NaN、境界）を確認する。引数の評価は 1 回だけ。',
    },
    'setjmp.h': {
        'types': ['jmp_buf'],
        'functions': ['setjmp', 'longjmp'],
        'notes': 'setjmp の戻り値 0 と longjmp の非 0 戻り値、局所変数の保存、全ターゲットでのリンクを確認する。',
    },
    'signal.h': {
        'macros': ['SIG_DFL', 'SIG_ERR', 'SIG_IGN', 'SIGABRT', 'SIGFPE', 'SIGILL', 'SIGINT', 'SIGSEGV', 'SIGTERM'],
        'types': ['sig_atomic_t'],
        'functions': ['signal', 'raise'],
        'notes': 'ハンドラ設定・旧ハンドラ返却・raise の呼び出し・SIG_IGN・SIG_DFL を確認する。',
    },
    'stdarg.h': {
        'macros': ['va_start', 'va_arg', 'va_copy', 'va_end'],
        'types': ['va_list'],
        'notes': '可変長引数（int・long long・double・ポインタ・構造体）の読み出し、va_copy、va_end を確認する。',
    },
    'stdbool.h': {
        'macros': ['bool', 'true', 'false', '__bool_true_false_are_defined'],
        'notes': 'bool が _Bool、true/false が 1/0、__bool_true_false_are_defined が 1 に展開されることを確認する。',
    },
    'stddef.h': {
        'macros': ['NULL', 'offsetof'],
        'types': ['size_t', 'ptrdiff_t', 'wchar_t'],
        'notes': 'NULL・offsetof が定数式として使えること、size_t/ptrdiff_t/wchar_t の宣言を確認する。',
    },
    'stdint.h': {
        'macros': ['INT8_MIN', 'INT8_MAX', 'UINT8_MAX', 'INT16_MIN', 'INT16_MAX', 'UINT16_MAX', 'INT32_MIN', 'INT32_MAX', 'UINT32_MAX', 'INT64_MIN', 'INT64_MAX', 'UINT64_MAX', 'INT_LEAST8_MIN', 'INT_LEAST8_MAX', 'UINT_LEAST8_MAX', 'INT_LEAST16_MIN', 'INT_LEAST16_MAX', 'UINT_LEAST16_MAX', 'INT_LEAST32_MIN', 'INT_LEAST32_MAX', 'UINT_LEAST32_MAX', 'INT_LEAST64_MIN', 'INT_LEAST64_MAX', 'UINT_LEAST64_MAX', 'INT_FAST8_MIN', 'INT_FAST8_MAX', 'UINT_FAST8_MAX', 'INT_FAST16_MIN', 'INT_FAST16_MAX', 'UINT_FAST16_MAX', 'INT_FAST32_MIN', 'INT_FAST32_MAX', 'UINT_FAST32_MAX', 'INT_FAST64_MIN', 'INT_FAST64_MAX', 'UINT_FAST64_MAX', 'INTPTR_MIN', 'INTPTR_MAX', 'UINTPTR_MAX', 'INTMAX_MIN', 'INTMAX_MAX', 'UINTMAX_MAX', 'PTRDIFF_MIN', 'PTRDIFF_MAX', 'SIG_ATOMIC_MIN', 'SIG_ATOMIC_MAX', 'SIZE_MAX', 'WCHAR_MIN', 'WCHAR_MAX', 'WINT_MIN', 'WINT_MAX', 'INT8_C', 'UINT8_C', 'INT16_C', 'UINT16_C', 'INT32_C', 'UINT32_C', 'INT64_C', 'UINT64_C', 'INTMAX_C', 'UINTMAX_C'],
        'types': ['int8_t', 'int16_t', 'int32_t', 'int64_t', 'uint8_t', 'uint16_t', 'uint32_t', 'uint64_t', 'int_least8_t', 'int_least16_t', 'int_least32_t', 'int_least64_t', 'uint_least8_t', 'uint_least16_t', 'uint_least32_t', 'uint_least64_t', 'int_fast8_t', 'int_fast16_t', 'int_fast32_t', 'int_fast64_t', 'uint_fast8_t', 'uint_fast16_t', 'uint_fast32_t', 'uint_fast64_t', 'intptr_t', 'uintptr_t', 'intmax_t', 'uintmax_t'],
        'notes': '全型の幅・符号と、MIN/MAX/C マクロの値を型の範囲と突き合わせる（16bit ターゲットを含む）。',
    },
    'stdio.h': {
        'macros': ['NULL', '_IOFBF', '_IOLBF', '_IONBF', 'BUFSIZ', 'EOF', 'FOPEN_MAX', 'FILENAME_MAX', 'L_tmpnam', 'SEEK_CUR', 'SEEK_END', 'SEEK_SET', 'TMP_MAX', 'stdin', 'stdout', 'stderr'],
        'types': ['FILE', 'fpos_t', 'size_t'],
        'functions': ['remove', 'rename', 'tmpfile', 'tmpnam', 'fclose', 'fflush', 'fopen', 'freopen', 'setbuf', 'setvbuf', 'fprintf', 'fscanf', 'printf', 'scanf', 'snprintf', 'sprintf', 'sscanf', 'vfprintf', 'vfscanf', 'vprintf', 'vscanf', 'vsnprintf', 'vsprintf', 'vsscanf', 'fgetc', 'fgets', 'fputc', 'fputs', 'getc', 'getchar', 'gets', 'putc', 'putchar', 'puts', 'ungetc', 'fread', 'fwrite', 'fgetpos', 'fseek', 'fsetpos', 'ftell', 'rewind', 'clearerr', 'feof', 'ferror', 'perror'],
        'notes': 'ファイル・標準入出力・書式付き入出力・位置指定・エラー処理を確認する。非 M33 の利用可能範囲はランタイム実装に合わせる。',
    },
    'stdlib.h': {
        'macros': ['NULL', 'EXIT_FAILURE', 'EXIT_SUCCESS', 'RAND_MAX', 'MB_CUR_MAX'],
        'types': ['size_t', 'wchar_t', 'div_t', 'ldiv_t', 'lldiv_t'],
        'functions': ['atof', 'atoi', 'atol', 'atoll', 'strtod', 'strtof', 'strtold', 'strtol', 'strtoll', 'strtoul', 'strtoull', 'rand', 'srand', 'calloc', 'free', 'malloc', 'realloc', 'abort', 'atexit', 'exit', '_Exit', 'getenv', 'system', 'bsearch', 'qsort', 'abs', 'labs', 'llabs', 'div', 'ldiv', 'lldiv', 'mblen', 'mbtowc', 'wctomb', 'mbstowcs', 'wcstombs'],
        'notes': '変換・乱数・メモリ・終了・検索/整列・整数演算・マルチバイト変換を確認する。',
    },
    'string.h': {
        'macros': ['NULL'],
        'types': ['size_t'],
        'functions': ['memcpy', 'memmove', 'strcpy', 'strncpy', 'strcat', 'strncat', 'memcmp', 'strcmp', 'strcoll', 'strncmp', 'strxfrm', 'memchr', 'strchr', 'strcspn', 'strpbrk', 'strrchr', 'strspn', 'strstr', 'strtok', 'memset', 'strerror', 'strlen'],
        'notes': '通常入力・空文字列・重なり・終端・長さ 0・異常引数を確認する。',
    },
    'tgmath.h': {
        'macros': ['acos', 'acosh', 'asin', 'asinh', 'atan', 'atan2', 'atanh', 'cabs', 'cacos', 'cacosh', 'carg', 'casin', 'casinh', 'catan', 'catanh', 'cbrt', 'ccos', 'ccosh', 'ceil', 'cexp', 'cimag', 'clog', 'conj', 'copysign', 'cos', 'cosh', 'cpow', 'cproj', 'creal', 'csin', 'csinh', 'csqrt', 'ctan', 'ctanh', 'erf', 'erfc', 'exp', 'exp2', 'expm1', 'fabs', 'fdim', 'floor', 'fma', 'fmax', 'fmin', 'fmod', 'frexp', 'hypot', 'ilogb', 'ldexp', 'lgamma', 'llrint', 'llround', 'log', 'log10', 'log1p', 'log2', 'logb', 'lrint', 'lround', 'modf', 'nan', 'nearbyint', 'nextafter', 'nexttoward', 'pow', 'remainder', 'remquo', 'rint', 'round', 'scalbln', 'scalbn', 'sin', 'sinh', 'sqrt', 'tan', 'tanh', 'tgamma', 'trunc'],
        'notes': '各総称マクロが float/double/long double（および複素数）で正しい型の関数へ展開されることを確認する。',
    },
    'time.h': {
        'macros': ['NULL', 'CLOCKS_PER_SEC'],
        'types': ['size_t', 'clock_t', 'time_t', 'struct tm'],
        'functions': ['clock', 'difftime', 'mktime', 'time', 'asctime', 'ctime', 'gmtime', 'localtime', 'strftime'],
        'notes': '時計・エポック秒・tm 変換・mktime・strftime の書式・逆変換を確認する。',
    },
    'wchar.h': {
        'macros': ['NULL', 'WCHAR_MIN', 'WCHAR_MAX', 'WEOF'],
        'types': ['wchar_t', 'wint_t', 'size_t', 'mbstate_t'],
        'functions': ['fwprintf', 'fwscanf', 'swprintf', 'swscanf', 'vfwprintf', 'vfwscanf', 'vswprintf', 'vswscanf', 'vwprintf', 'vwscanf', 'wprintf', 'wscanf', 'wcstod', 'wcstof', 'wcstold', 'wcstol', 'wcstoll', 'wcstoul', 'wcstoull', 'wcscpy', 'wcsncpy', 'wcscat', 'wcsncat', 'wcscmp', 'wcsncmp', 'wcscoll', 'wcsxfrm', 'wcschr', 'wcscspn', 'wcspbrk', 'wcsrchr', 'wcsspn', 'wcsstr', 'wcstok', 'wcslen', 'wmemchr', 'wmemcmp', 'wmemcpy', 'wmemmove', 'wmemset', 'wcsftime', 'mbsinit', 'mbrlen', 'mbrtowc', 'wcrtomb', 'btowc', 'wctob', 'mbsrtowcs', 'wcsrtombs'],
        'notes': 'ワイド文字列・メモリ・UTF-8/UTF-16 の状態付き変換・ワイド書式付き入出力・ワイド数値変換を確認する。',
    },
    'wctype.h': {
        'macros': ['WEOF'],
        'types': ['wint_t', 'wctype_t', 'wctrans_t'],
        'functions': ['iswalnum', 'iswalpha', 'iswblank', 'iswcntrl', 'iswdigit', 'iswgraph', 'iswlower', 'iswprint', 'iswpunct', 'iswspace', 'iswupper', 'iswxdigit', 'wctype', 'iswctype', 'wctrans', 'towctrans', 'towlower', 'towupper'],
        'notes': '分類関数 12 本、wctype/iswctype の標準名 12 種、wctrans/towctrans の tolower/toupper を確認する。',
    },
}
