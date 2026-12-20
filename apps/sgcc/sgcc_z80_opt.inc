// sgcc_z80_opt.inc — Z80 の -O1 / -Os の生成（MIT License、2026-12-19）
// target_z80.c から取り込む。
//
//   元の生成（-O0）は、値を決まった作業場（ZP_RES）に置き、変数をソフトウェアスタックに
//   置くので、1 つの足し算に何十バイトも要る。こちらは:
//   - 値はレジスタ: 1 バイト = A、2 バイト = HL、4 バイト = DEHL（DE が上）。
//   - 局所変数は決まった番地（sgcc_plan.inc）。自分へ戻ってくる関数だけは、入るときに
//     置き場をスタックへ写し、出るときに戻す。
//   - 名前の分かっている関数へは、引数を相手の置き場へ直に入れ、1 つ目はレジスタで渡す。
//     結果もレジスタ。番地を取られた関数などには、元と同じ「積んで渡す」口も付ける。
//   - 長い並びは補助ルーチン（__z80_*。zo_rt の表）にまとめる。
//   作業用のレジスタは AF・BC・DE・HL だけで、式と式の間では何も持ち越さない。

enum { // 補助ルーチン。並びは k_zo_rt と同じ
    ZR_SEXT, ZR_LD32, ZR_ST32S, ZR_ST32, ZR_ADD32, ZR_ADDK32, ZR_SUB32, ZR_AND32, ZR_OR32,
    ZR_XOR32, ZR_NEG32, ZR_NOT32, ZR_INC32, ZR_INCM32, ZR_TST32, ZR_SCMP32, ZR_CMP32, ZR_BCSP,
    ZR_MUL32, ZR_SDIV32, ZR_UDIV32, ZR_SMOD32, ZR_UMOD32, ZR_UDM32, ZR_SPREP32,
    ZR_SHL32, ZR_SHR32, ZR_SAR32,
    ZR_MUL16, ZR_UDIV16, ZR_SDIV16, ZR_SMOD16, ZR_ABS16, ZR_NEG16,
    ZR_SHL16, ZR_SHR16, ZR_SAR16, ZR_SCMP16, ZR_AND16, ZR_OR16, ZR_XOR16,
    ZR_PUSH32, ZR_PUSH16, ZR_PUSH8, ZR_DROP, ZR_ARGS, ZR_ENTER, ZR_LEAVE, ZR_JPHL,
    ZR_SW16, ZR_SW8,
    ZR_PUTCHAR, ZR_PUTS, ZR_STRLEN, ZR_STRCMP, ZR_STRCPY, ZR_MEMCPY, ZR_MEMSET, ZR_MEMCMP,
    ZR_BDOS, ZR_COPY8,
    ZR_N
};
#define ZR_SP "0x0103"
#define ZR_OPA "0x010D"
#define ZR_OPB "0x010F"

typedef struct {
    const char *name;
    const char *text;
    uint8_t dep[3]; // 一緒に要るもの（ZR_N なら無し）
    bool fall;      // 次の項へ流れ込む（dep にも入れる。番号順に出すので続く）
} zo_rt_t;

static const zo_rt_t k_zo_rt[ZR_N] = {
    [ZR_SEXT] = {"__z80_sext", "ld a,h\nrlca\nsbc a,a\nld e,a\nld d,a\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_LD32] = {"__z80_ld32", // DEHL = (HL)
        "ld a,(hl)\ninc hl\nld c,(hl)\ninc hl\nld e,(hl)\ninc hl\nld d,(hl)\nld l,a\nld h,c\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_ST32S] = {"__z80_st32s", // (HL) = 積んである 4 バイト。DEHL にその値
        "ld b,h\nld c,l\npop af\npop hl\npop de\npush af", {ZR_ST32, ZR_N, ZR_N}, 1},
    [ZR_ST32] = {"__z80_st32", // (BC) = DEHL
        "ld a,l\nld (bc),a\ninc bc\nld a,h\nld (bc),a\ninc bc\nld a,e\nld (bc),a\ninc bc\n"
        "ld a,d\nld (bc),a\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_ADD32] = {"__z80_add32", // DEHL += (BC)
        "ld a,(bc)\nadd a,l\nld l,a\ninc bc\nld a,(bc)\nadc a,h\nld h,a\ninc bc\n"
        "ld a,(bc)\nadc a,e\nld e,a\ninc bc\nld a,(bc)\nadc a,d\nld d,a\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_ADDK32] = {"__z80_addk32", "add hl,bc\nret nc\ninc de\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SUB32] = {"__z80_sub32", // DEHL -= (BC)
        "push de\npush hl\nld h,b\nld l,c\npop bc\npop de\n"
        "ld a,c\nsub (hl)\nld c,a\ninc hl\nld a,b\nsbc a,(hl)\nld b,a\ninc hl\n"
        "ld a,e\nsbc a,(hl)\nld e,a\ninc hl\nld a,d\nsbc a,(hl)\nld d,a\nld h,b\nld l,c\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_AND32] = {"__z80_and32",
        "ld a,(bc)\nand l\nld l,a\ninc bc\nld a,(bc)\nand h\nld h,a\ninc bc\n"
        "ld a,(bc)\nand e\nld e,a\ninc bc\nld a,(bc)\nand d\nld d,a\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_OR32] = {"__z80_or32",
        "ld a,(bc)\nor l\nld l,a\ninc bc\nld a,(bc)\nor h\nld h,a\ninc bc\n"
        "ld a,(bc)\nor e\nld e,a\ninc bc\nld a,(bc)\nor d\nld d,a\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_XOR32] = {"__z80_xor32",
        "ld a,(bc)\nxor l\nld l,a\ninc bc\nld a,(bc)\nxor h\nld h,a\ninc bc\n"
        "ld a,(bc)\nxor e\nld e,a\ninc bc\nld a,(bc)\nxor d\nld d,a\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_NEG32] = {"__z80_neg32",
        "xor a\nsub l\nld l,a\nld a,0\nsbc a,h\nld h,a\nld a,0\nsbc a,e\nld e,a\n"
        "ld a,0\nsbc a,d\nld d,a\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_NOT32] = {"__z80_not32",
        "ld a,l\ncpl\nld l,a\nld a,h\ncpl\nld h,a\nld a,e\ncpl\nld e,a\nld a,d\ncpl\nld d,a\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_INC32] = {"__z80_inc32", "inc l\nret nz\ninc h\nret nz\ninc de\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_INCM32] = {"__z80_incm32", // (HL) の 4 バイトに 1 を足す
        "inc (hl)\nret nz\ninc hl\ninc (hl)\nret nz\ninc hl\ninc (hl)\nret nz\ninc hl\n"
        "inc (hl)\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_TST32] = {"__z80_tst32", // (HL) の 4 バイトが 0 なら Z
        "ld a,(hl)\ninc hl\nor (hl)\ninc hl\nor (hl)\ninc hl\nor (hl)\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SCMP32] = {"__z80_scmp32", // 符号ありで DEHL - (BC) の C・Z
        "inc bc\ninc bc\ninc bc\npush hl\nld h,b\nld l,c\nld a,(hl)\nxor 0x80\nld b,a\n"
        "ld a,d\nxor 0x80\ncp b\njp __z80_cmp32x", {ZR_CMP32, ZR_N, ZR_N}, 0},
    [ZR_CMP32] = {"__z80_cmp32", // 符号なし。__z80_cmp32x は zo_emit_rt が名付ける
        "inc bc\ninc bc\ninc bc\npush hl\nld h,b\nld l,c\nld a,d\ncp (hl)\n@\npop bc\nret nz\n"
        "dec hl\nld a,e\ncp (hl)\nret nz\ndec hl\nld a,b\ncp (hl)\nret nz\n"
        "dec hl\nld a,c\ncp (hl)\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_BCSP] = {"__z80_bcsp", // BC = 呼ぶ前に積んだものの番地
        "push hl\nld hl,4\nadd hl,sp\nld b,h\nld c,l\npop hl\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_MUL32] = {"__z80_mul32", // DEHL *= (BC)
        "push de\npush hl\nld h,b\nld l,c\nld e,(hl)\ninc hl\nld d,(hl)\ninc hl\nld c,(hl)\n"
        "inc hl\nld b,(hl)\npush bc\nld hl,0\nexx\npop de\npop bc\nexx\npop bc\nexx\n"
        "push bc\nexx\npop hl\npush bc\npush hl\npop bc\nexx\npop bc\nld hl,0\nexx\nld hl,0\n"
        "ld a,32\n"
        "_l:\nexx\nsrl b\nrr c\nexx\nrr b\nrr c\njr nc,_s\nadd hl,de\nexx\nadc hl,de\nexx\n"
        "_s:\nsla e\nrl d\nexx\nrl e\nrl d\nexx\ndec a\njr nz,_l\n"
        "exx\npush hl\nexx\npop de\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SDIV32] = {"__z80_sdiv32",
        "inc bc\ninc bc\ninc bc\nld a,(bc)\ndec bc\ndec bc\ndec bc\nxor d\npush af\n"
        "call __z80_sprep32\ncall __z80_udiv32\npop af\nrla\nret nc\njp __z80_neg32",
        {ZR_SPREP32, ZR_UDIV32, ZR_NEG32}, 0},
    [ZR_UDIV32] = {"__z80_udiv32",
        "call __z80_udm32\npush bc\nexx\npush bc\nexx\npop de\npop hl\nret",
        {ZR_UDM32, ZR_N, ZR_N}, 0},
    [ZR_SMOD32] = {"__z80_smod32",
        "push de\ncall __z80_sprep32\ncall __z80_umod32\npop af\nrla\nret nc\njp __z80_neg32",
        {ZR_SPREP32, ZR_UMOD32, ZR_NEG32}, 0},
    [ZR_UMOD32] = {"__z80_umod32",
        "call __z80_udm32\nexx\npush hl\nexx\npop de\nret", {ZR_UDM32, ZR_N, ZR_N}, 0},
    [ZR_UDM32] = {"__z80_udm32", // DEHL / (BC)。商 = BC':BC、余り = HL':HL
        "push de\npush hl\nld h,b\nld l,c\nld e,(hl)\ninc hl\nld d,(hl)\ninc hl\nld c,(hl)\n"
        "inc hl\nld b,(hl)\npush bc\nexx\npop de\nld hl,0\nexx\npop bc\nld hl,0\nexx\npop bc\n"
        "exx\nld a,32\n"
        "_l:\nsla c\nrl b\nexx\nrl c\nrl b\nexx\nadc hl,hl\nexx\nadc hl,hl\nexx\njr c,_f\n"
        "sbc hl,de\nexx\nsbc hl,de\nexx\njr nc,_k\nadd hl,de\nexx\nadc hl,de\nexx\njr _n\n"
        "_f:\nor a\nsbc hl,de\nexx\nsbc hl,de\nexx\n_k:\ninc c\n_n:\ndec a\njr nz,_l\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SPREP32] = {"__z80_sprep32", // DEHL と (BC) の大きさ。除数は作業場へ写す
        "push de\npush hl\nld h,b\nld l,c\ncall __z80_ld32\nbit 7,d\ncall nz,__z80_neg32\n"
        "ld (" ZR_OPA "),hl\nld (" ZR_OPB "),de\npop hl\npop de\nld bc," ZR_OPA "\nbit 7,d\n"
        "ret z\njp __z80_neg32", {ZR_LD32, ZR_NEG32, ZR_N}, 0},
    [ZR_SHL32] = {"__z80_shl32", "or a\nret z\nld b,a\n_l:\nadd hl,hl\nrl e\nrl d\ndjnz _l\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SHR32] = {"__z80_shr32",
        "or a\nret z\nld b,a\n_l:\nsrl d\nrr e\nrr h\nrr l\ndjnz _l\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SAR32] = {"__z80_sar32",
        "or a\nret z\nld b,a\n_l:\nsra d\nrr e\nrr h\nrr l\ndjnz _l\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_MUL16] = {"__z80_mul16", // HL *= DE
        "ld a,h\nld c,l\nld hl,0\nld b,16\n_l:\nadd hl,hl\nrl c\nrla\njr nc,_s\nadd hl,de\n_s:\n"
        "djnz _l\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_UDIV16] = {"__z80_udiv16", // HL / DE。商 = HL、余り = DE
        "ld a,h\nld c,l\nld hl,0\nld b,16\n_l:\nsla c\nrla\nadc hl,hl\njr c,_f\nsbc hl,de\n"
        "jr nc,_k\nadd hl,de\ndjnz _l\njr _e\n_f:\nor a\nsbc hl,de\n_k:\ninc c\ndjnz _l\n_e:\n"
        "ex de,hl\nld h,a\nld l,c\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SDIV16] = {"__z80_sdiv16",
        "ld a,h\nxor d\npush af\ncall __z80_abs16\ncall __z80_udiv16\npop af\nrla\nret nc\n"
        "jp __z80_neg16", {ZR_ABS16, ZR_UDIV16, ZR_NEG16}, 0},
    [ZR_SMOD16] = {"__z80_smod16",
        "push hl\ncall __z80_abs16\ncall __z80_udiv16\nex de,hl\npop af\nrla\nret nc\n"
        "jp __z80_neg16", {ZR_ABS16, ZR_UDIV16, ZR_NEG16}, 0},
    [ZR_ABS16] = {"__z80_abs16", // HL と DE の大きさ
        "bit 7,d\njr z,_n\nxor a\nsub e\nld e,a\nsbc a,a\nsub d\nld d,a\n_n:\nbit 7,h\nret z",
        {ZR_NEG16, ZR_N, ZR_N}, 1},
    [ZR_NEG16] = {"__z80_neg16", "xor a\nsub l\nld l,a\nsbc a,a\nsub h\nld h,a\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SHL16] = {"__z80_shl16", "or a\nret z\nld b,a\n_l:\nadd hl,hl\ndjnz _l\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SHR16] = {"__z80_shr16", "or a\nret z\nld b,a\n_l:\nsrl h\nrr l\ndjnz _l\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SAR16] = {"__z80_sar16", "or a\nret z\nld b,a\n_l:\nsra h\nrr l\ndjnz _l\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SCMP16] = {"__z80_scmp16", // 符号ありで HL - DE の C・Z
        "ld a,h\nxor 0x80\nld h,a\nld a,d\nxor 0x80\nld d,a\nsbc hl,de\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_AND16] = {"__z80_and16", "ld a,l\nand e\nld l,a\nld a,h\nand d\nld h,a\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_OR16] = {"__z80_or16", "ld a,l\nor e\nld l,a\nld a,h\nor d\nld h,a\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_XOR16] = {"__z80_xor16", "ld a,l\nxor e\nld l,a\nld a,h\nxor d\nld h,a\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    // 引数を積む口（ソフトウェアスタックの先頭は SP の作業場）
    [ZR_PUSH32] = {"__z80_push32", "push hl\nex de,hl\ncall __z80_push16\npop hl",
        {ZR_PUSH16, ZR_N, ZR_N}, 1},
    [ZR_PUSH16] = {"__z80_push16",
        "ex de,hl\nld hl,(" ZR_SP ")\ndec hl\nld (hl),d\ndec hl\nld (hl),e\nld (" ZR_SP "),hl\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_PUSH8] = {"__z80_push8", "ld hl,(" ZR_SP ")\ndec hl\nld (hl),a\nld (" ZR_SP "),hl\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_DROP] = {"__z80_drop", // A バイト捨てる
        "ld hl,(" ZR_SP ")\nld e,a\nld d,0\nadd hl,de\nld (" ZR_SP "),hl\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_ARGS] = {"__z80_args", // 続く 3 バイト: 置き場、バイト数。HL = 積まれた引数の次
        "pop hl\nld e,(hl)\ninc hl\nld d,(hl)\ninc hl\nld c,(hl)\ninc hl\npush hl\nld b,0\n"
        "ld hl,(" ZR_SP ")\nldir\nret", {ZR_N, ZR_N, ZR_N}, 0},
    // 自分へ戻ってくる関数の入り口。続く 7 バイト: 置き場、その大きさ、ほかに要る
    // 大きさ、引数のバイト数。置き場を積み、ほかの分を取り、引数を写し、そのあとに
    // ほかの分の番地と、可変長の引数の番地を置く
    [ZR_ENTER] = {"__z80_enter",
        "pop hl\nld e,(hl)\ninc hl\nld d,(hl)\ninc hl\nld c,(hl)\ninc hl\nld b,(hl)\ninc hl\n"
        "push hl\npush de\nld hl,(" ZR_SP ")\npush hl\nor a\nsbc hl,bc\nld (" ZR_SP "),hl\n"
        "pop af\npop de\npush de\npush af\nex de,hl\nldir\npop hl\npop de\nex (sp),hl\n"
        "ld c,(hl)\ninc hl\nld b,(hl)\ninc hl\nld a,(hl)\ninc hl\nex (sp),hl\npush bc\n"
        "ld c,a\nld b,0\nor a\njr z,_n\nldir\n_n:\npop bc\npush hl\nld hl,(" ZR_SP ")\nor a\n"
        "sbc hl,bc\nld (" ZR_SP "),hl\nex de,hl\nld (hl),e\ninc hl\nld (hl),d\ninc hl\npop de\n"
        "ld (hl),e\ninc hl\nld (hl),d\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_LEAVE] = {"__z80_leave", // HL = __z80_enter に渡した並び
        "ld e,(hl)\ninc hl\nld d,(hl)\ninc hl\nld c,(hl)\ninc hl\nld b,(hl)\ninc hl\npush bc\n"
        "ld c,(hl)\ninc hl\nld b,(hl)\nld hl,(" ZR_SP ")\nadd hl,bc\npop bc\nldir\n"
        "ld (" ZR_SP "),hl\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_JPHL] = {"__z80_jphl", "jp (hl)", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SW16] = {"__z80_sw16", // 続く並び: 数、(値, 飛び先) の組、どれでもないときの飛び先
        "ex de,hl\npop hl\nld b,(hl)\ninc hl\n_l:\nld a,(hl)\ninc hl\ncp e\nld a,(hl)\ninc hl\n"
        "jr nz,_n\ncp d\njr z,_f\n_n:\ninc hl\ninc hl\ndjnz _l\n"
        "_f:\nld e,(hl)\ninc hl\nld d,(hl)\nex de,hl\njp (hl)", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_SW8] = {"__z80_sw8",
        "pop hl\nld b,(hl)\ninc hl\n_l:\ncp (hl)\ninc hl\njr z,_f\ninc hl\ninc hl\ndjnz _l\n"
        "_f:\nld e,(hl)\ninc hl\nld d,(hl)\nex de,hl\njp (hl)", {ZR_N, ZR_N, ZR_N}, 0},
    // 組み込みの関数の、レジスタで渡す版（HL・DE・BC の順）
    [ZR_PUTCHAR] = {"__z80_putchar", "push hl\nld e,l\nld c,2\ncall 5\npop hl\nld h,0\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_PUTS] = {"__z80_puts",
        "_l:\nld a,(hl)\nor a\njr z,_e\npush hl\nld e,a\nld c,2\ncall 5\npop hl\ninc hl\njr _l\n"
        "_e:\nld e,13\nld c,2\ncall 5\nld e,10\nld c,2\ncall 5\nld hl,0\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_STRLEN] = {"__z80_strlen",
        "ld e,l\nld d,h\nxor a\nld b,a\nld c,a\ncpir\ndec hl\nsbc hl,de\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_STRCMP] = {"__z80_strcmp",
        "_l:\nld a,(de)\nld b,a\nld a,(hl)\nsub b\njr nz,_d\ninc hl\ninc de\nor b\njr nz,_l\n"
        "_d:\nld l,a\nsbc a,a\nld h,a\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_STRCPY] = {"__z80_strcpy",
        "push hl\n_l:\nld a,(de)\nld (hl),a\ninc hl\ninc de\nor a\njr nz,_l\npop hl\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_MEMCPY] = {"__z80_memcpy",
        "ld a,b\nor c\nret z\npush hl\nex de,hl\nldir\npop hl\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_MEMSET] = {"__z80_memset",
        "ld a,b\nor c\nret z\npush hl\nld (hl),e\ndec bc\nld a,b\nor c\njr z,_x\nld d,h\nld e,l\n"
        "inc de\nldir\n_x:\npop hl\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_MEMCMP] = {"__z80_memcmp",
        "_l:\nld a,b\nor c\njr z,_d\npush bc\nld a,(de)\nld b,a\nld a,(hl)\nsub b\npop bc\n"
        "jr nz,_d\ninc hl\ninc de\ndec bc\njr _l\n_d:\nld l,a\nsbc a,a\nld h,a\nret",
        {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_COPY8] = {"__z80_copy8", "ld bc,8\nldir\nret", {ZR_N, ZR_N, ZR_N}, 0},
    [ZR_BDOS] = {"__z80_bdos", "ld c,l\ncall 5\nld l,a\nld h,0\nret", {ZR_N, ZR_N, ZR_N}, 0},
};

// 条件。JP cc / JR cc の番号
enum { ZC_NZ = 0, ZC_Z = 1, ZC_NC = 2, ZC_C = 3 };

static void zo_stmt(tz80_ctx_t *c, const sgcc_node_t *n);
static void zo_val(tz80_ctx_t *c, const sgcc_node_t *n, int want);
static void zo_void(tz80_ctx_t *c, const sgcc_node_t *n);
static void zo_br(tz80_ctx_t *c, const sgcc_node_t *n, bool sense, int label);
static void zo_call(tz80_ctx_t *c, const sgcc_node_t *n, int want);

// ---- 1 命令ずつ ----
static void z1(tz80_ctx_t *c, uint32_t op) { b8(&c->img, (uint8_t)op); }
static void z2(tz80_ctx_t *c, uint32_t op, uint32_t b) { z1(c, op); z1(c, b); }
static void z3(tz80_ctx_t *c, uint32_t op, uint32_t w) { z1(c, op); z1(c, w); z1(c, (w >> 8)); }
static void zs(tz80_ctx_t *c, uint32_t op, const char *sym, int off) {
    z1(c, op);
    emit_abs16(c, sym, off);
}
static void zo_rt(tz80_ctx_t *c, int id) {
    c->zneed[id >> 5] |= (1u << (id & 31));
    zs(c, 0xCDu, k_zo_rt[id].name, 0);
    c->zcall_at = c->img.len;
}

// 変わらない番地・定数・決まった番地の値
typedef struct {
    uint8_t k; // 0 = 無し、1 = 定数、2 = 番地そのもの、3 = その番地にある値
    uint8_t size; // 3 のとき、読むバイト数（1 なら符号なし）
    int32_t v;
    const char *sym; // NULL なら v が番地・値
} zo_op_t;

// HL に何が入っているか。命令を 1 つでも出したら忘れる（置き場の番地だけを覚える）
static void zo_note(tz80_ctx_t *c, zo_op_t o) {
    if ((o.k == 3) && ((o.sym == NULL) || (o.sym[0] != '.'))) return; // 大域変数は毎回読む
    c->zhl_k = o.k;
    c->zhl_size = o.size;
    c->zhl_v = o.v;
    c->zhl_sym = o.sym;
    c->zhl_at = c->img.len;
}
static bool zo_has(const tz80_ctx_t *c, zo_op_t o) {
    return ((c->zhl_at == c->img.len) && (c->zhl_k == o.k) && (c->zhl_v == o.v) &&
            ((c->zhl_size == o.size) || ((c->zhl_size > 1) && (o.size > 1))) &&
            ((c->zhl_sym == o.sym) || ((c->zhl_sym != NULL) && (o.sym != NULL) &&
                                       (strcmp(c->zhl_sym, o.sym) == 0))));
}
static void zo_at16(tz80_ctx_t *c, zo_op_t o, int off) {
    if (o.sym != NULL) emit_abs16(c, o.sym, (o.v + off));
    else { z1(c, (uint32_t)(o.v + off)); z1(c, ((uint32_t)(o.v + off) >> 8)); }
}

// HL（r = 0）・DE（1）・BC（2）へ 2 バイト読む。ほかのレジスタは壊さない
static void zo_ld(tz80_ctx_t *c, int r, zo_op_t o) {
    static const uint8_t k_imm[3] = {0x21, 0x11, 0x01};
    static const uint8_t k_hi0[3] = {0x26, 0x16, 0x06};
    if ((r == 0) && zo_has(c, o)) return;
    const bool keep = ((r != 0) && (c->zhl_at == c->img.len)); // HL は変わらない
    if (o.k != 3) {
        z1(c, k_imm[r]);
        zo_at16(c, o, 0);
    } else {
        if (r == 0) z1(c, 0x2Au);
        else z2(c, 0xEDu, ((r == 1) ? 0x5Bu : 0x4Bu));
        zo_at16(c, o, 0);
        if (o.size == 1) z2(c, k_hi0[r], 0);
    }
    if (r == 0) zo_note(c, o);
    if (keep) c->zhl_at = c->img.len;
}
static void zo_ld32(tz80_ctx_t *c, zo_op_t o) { // 4 バイトを DEHL へ
    if ((o.k == 3) && zo_has(c, o) && (c->zhl_size == 4)) return;
    zo_op_t h = o;
    if (o.k == 1) {
        h.v = (int32_t)((uint32_t)o.v >> 16);
        o.v &= 0xFFFF;
    } else {
        o.size = 2;
        h.v += 2;
        h.size = 2;
    }
    zo_ld(c, 0, o);
    const bool n = (o.k == 3);
    zo_ld(c, 1, h);
    if (n) {
        o.size = 4;
        zo_note(c, o);
    }
}
static void zo_st(tz80_ctx_t *c, zo_op_t o, int size) { // A / HL / DEHL を o の番地へ
    if (size == 1) {
        z1(c, 0x32u);
        zo_at16(c, o, 0);
        return;
    }
    const bool k = ((c->zhl_at == c->img.len) && (c->zhl_k != 3) && (size == 2));
    z1(c, 0x22u);
    zo_at16(c, o, 0);
    if (size == 4) {
        z2(c, 0xEDu, 0x53u);
        zo_at16(c, o, 2);
    }
    if (k) { // HL の中身は変わらない
        c->zhl_at = c->img.len;
        return;
    }
    o.k = 3;
    o.size = (uint8_t)size;
    zo_note(c, o);
}

// ---- 札と飛び越し ----
static bool zo_grow(tz80_ctx_t *c, void **p, int n, int *cap, size_t size) {
    if (n < *cap) return true;
    const int nc = ((*cap != 0) ? (*cap * 2) : 64);
    void *q = realloc(*p, ((size_t)nc * size));
    if (q == NULL) {
        tz80_err(c->diag, 0, "Z80: out of memory");
        return false;
    }
    *p = q;
    *cap = nc;
    return true;
}
static int zo_label(tz80_ctx_t *c) {
    if (!zo_grow(c, (void **)&c->zol, c->n_zol, &c->cap_zol, sizeof(*c->zol))) return 0;
    c->zol[c->n_zol] = 0xFFFFFFFFu;
    return c->n_zol++;
}
static void zo_here(tz80_ctx_t *c, int label) {
    if (label < c->n_zol) c->zol[label] = c->img.len;
    c->zdead_at = 0;
    c->zcall_at = 0;
    c->zhl_at = 0;
    c->zaz_at = 0;
}
static bool zo_dead(const tz80_ctx_t *c) { return (c->zdead_at == c->img.len); }

// cc が負なら無条件。kind 2 は表の中の番地
static void zo_item(tz80_ctx_t *c, int kind, int cc, int label) {
    if ((kind == 0) && zo_dead(c)) return;
    if (!zo_grow(c, (void **)&c->zoj, c->n_zoj, &c->cap_zoj, sizeof(*c->zoj))) return;
    zo_j_t *j = &c->zoj[c->n_zoj++];
    j->at = c->img.len;
    j->label = label;
    j->kind = (uint8_t)kind;
    if (kind != 2) z1(c, ((cc < 0) ? 0xC3u : (0xC2u | ((uint32_t)cc << 3))));
    z1(c, 0);
    z1(c, 0);
}
static void zo_jp(tz80_ctx_t *c, int label) {
    zo_item(c, 0, -1, label);
    c->zdead_at = c->img.len;
}
static void zo_jc(tz80_ctx_t *c, int cc, int label) {
    if (zo_dead(c)) return;
    const bool keep = (c->zhl_at == c->img.len);
    zo_item(c, 1, cc, label);
    if (keep) c->zhl_at = c->img.len;
}
static int zo_key(tz80_ctx_t *c, const char *name, const void *node) {
    for (int i = c->n_zok - 1; i >= 0; i--) {
        if ((node != NULL) ? (c->zok[i].node == node)
                           : ((c->zok[i].name != NULL) && (strcmp(c->zok[i].name, name) == 0))) {
            return c->zok[i].label;
        }
    }
    if (!zo_grow(c, (void **)&c->zok, c->n_zok, &c->cap_zok, sizeof(*c->zok))) return 0;
    const int l = zo_label(c);
    c->zok[c->n_zok].name = name;
    c->zok[c->n_zok].node = node;
    c->zok[c->n_zok++].label = l;
    return l;
}

// ---- 場所と値の見分け ----
static bool zo_is_lv(const sgcc_node_t *n) {
    return (((n->kind == ND_VAR) && (n->var != NULL)) || (n->kind == ND_DEREF) ||
            ((n->kind == ND_MEMBER) && (n->member != NULL)) || (n->kind == ND_CPART));
}

// 変数 v の off バイト目。スタックの上（cg_skip）なら偽
static bool zo_var(tz80_ctx_t *c, const sgcc_obj_t *v, int off, zo_op_t *o) {
    if (v->is_local) {
        if (v->cg_skip) return false;
        o->sym = c->zfsym;
        o->v = (v->offset + off);
    } else {
        o->sym = v->name;
        o->v = off;
    }
    return true;
}

// 番地が決まっている場所か。o は番地（k = 2）
static bool zo_static(tz80_ctx_t *c, const sgcc_node_t *n, zo_op_t *o) {
    const sgcc_obj_t *v = NULL;
    int off = 0;
    o->k = 2;
    o->size = 2;
    if ((!zo_is_lv(n)) || (n->kind == ND_CPART)) return false;
    if (sgcc_addr_const(n, &v, &off)) return zo_var(c, v, off, o);
    if (n->kind == ND_MEMBER) {
        if (!zo_static(c, n->lhs, o)) return false;
        o->v += n->member->offset;
        return true;
    }
    if (n->kind != ND_DEREF) return false;
    const sgcc_node_t *p = sgcc_narrow(n->lhs, 2);
    if (!sgcc_is_num(p)) return false;
    o->sym = NULL;
    o->v = (int32_t)((uint32_t)p->ival & 0xFFFFu);
    return true;
}

static int32_t zo_kval(const sgcc_node_t *n) { // 定数を 32 ビットへ広げた値
    const uint32_t u = (uint32_t)n->ival;
    const bool s = (!sgcc_is_uns(n->ty));
    if (n->ty->size == 1) return (s ? (int8_t)u : (int32_t)(u & 0xFFu));
    if (n->ty->size == 2) return (s ? (int16_t)u : (int32_t)(u & 0xFFFFu));
    return (int32_t)u;
}

// 下の want バイトが、計算なしで決まった所から読めるか
static bool zo_opnd(tz80_ctx_t *c, const sgcc_node_t *n, int want, zo_op_t *o) {
    for (;;) {
        const sgcc_node_t *p = sgcc_narrow(n, want);
        // 符号なしの 1 バイトを広げる変換
        if ((p->kind == ND_CAST) && (want == 2) && sgcc_is_int(p->ty) && sgcc_is_int(p->lhs->ty) &&
            (p->lhs->ty->size == 1) && sgcc_is_uns(p->lhs->ty) && (p->ty->size >= 2)) p = p->lhs;
        if (p == n) break;
        n = p;
    }
    if (sgcc_is_num(n)) {
        o->k = 1;
        o->size = 4;
        o->sym = NULL;
        o->v = zo_kval(n);
        if (want == 1) o->v &= 0xFF;
        if (want == 2) o->v &= 0xFFFF;
        return true;
    }
    const sgcc_obj_t *v = NULL;
    int off = 0;
    if ((want == 2) && sgcc_addr_value_const(n, &v, &off)) {
        o->k = 2;
        o->size = 2;
        return zo_var(c, v, off, o);
    }
    if (want > 4) return false;
    if ((!sgcc_is_int(n->ty)) || (!zo_static(c, n, o))) {
        // 番地のある大きなもの（配列・構造体）の値は番地
        if ((want == 2) && (n->ty != NULL) && (!sgcc_is_int(n->ty)) &&
            (n->ty->kind != TY_VOID) && zo_is_lv(n)) return zo_static(c, n, o);
        // 8 の倍数だけ右へずらした、場所の値
        if ((n->kind == ND_SHR) && sgcc_is_num(n->rhs) && sgcc_is_int(n->ty) &&
            sgcc_is_int(n->lhs->ty) && ((n->rhs->ival & 7) == 0) && (n->rhs->ival > 0) &&
            (n->lhs->ty->size == n->ty->size) &&
            (((n->rhs->ival >> 3) + want) <= n->ty->size) && zo_is_lv(n->lhs) &&
            zo_static(c, n->lhs, o)) {
            o->k = 3;
            o->size = (uint8_t)want;
            o->v += (int32_t)(n->rhs->ival >> 3);
            return true;
        }
        return false;
    }
    if ((n->ty->size < want) && (!((n->ty->size == 1) && sgcc_is_uns(n->ty) && (want == 2)))) {
        return false;
    }
    o->k = 3;
    o->size = (uint8_t)((n->ty->size < want) ? 1 : want);
    return true;
}

// 番地の計算が HL だけで済むか（strict なら DE も壊さない。A は壊さない）
static bool zo_light(tz80_ctx_t *c, const sgcc_node_t *n, bool strict) {
    zo_op_t o;
    if (zo_static(c, n, &o)) return true;
    if (n->kind == ND_MEMBER) {
        return ((n->member != NULL) && zo_light(c, n->lhs, strict) &&
                ((!strict) || (n->member->offset <= 4)));
    }
    if (n->kind != ND_DEREF) return false;
    const sgcc_node_t *p = sgcc_narrow(n->lhs, 2);
    if (((p->kind == ND_ADD) || (p->kind == ND_SUB)) && sgcc_is_num(sgcc_narrow(p->rhs, 2))) {
        const int32_t k = zo_kval(sgcc_narrow(p->rhs, 2));
        if (strict && ((k > 4) || (k < -4))) return false;
        p = sgcc_narrow(p->lhs, 2);
    }
    return (zo_opnd(c, p, 2, &o) && (o.size >= 2));
}

// ---- 幅をそろえる ----
static void zo_fit(tz80_ctx_t *c, int have, int want, bool uns) {
    if (have == want) return;
    if (want == 1) {
        z1(c, 0x7Du); // LD A,L
        return;
    }
    if (have == 1) {
        z1(c, 0x6Fu); // LD L,A
        if (uns) {
            z2(c, 0x26u, 0);
        } else {
            z1(c, 0x07u); // RLCA
            z1(c, 0x9Fu); // SBC A,A
            z1(c, 0x67u); // LD H,A
        }
        have = 2;
    }
    if ((have == 2) && (want == 4)) {
        if (uns) z3(c, 0x11u, 0);
        else zo_rt(c, ZR_SEXT);
    }
}

static void zo_addhl(tz80_ctx_t *c, int32_t k) { // HL += k
    k = (int16_t)k;
    if ((k >= -4) && (k <= 4)) {
        for (int i = 0; i < ((k < 0) ? -k : k); i++) z1(c, ((k < 0) ? 0x2Bu : 0x23u));
        return;
    }
    z3(c, 0x11u, (uint32_t)k);
    z1(c, 0x19u);
}

static void zo_addr(tz80_ctx_t *c, const sgcc_node_t *n) { // 場所の番地を HL に
    if (c->diag->has_error) return;
    zo_op_t o;
    if (zo_static(c, n, &o)) {
        zo_ld(c, 0, o);
        return;
    }
    switch (n->kind) {
    case ND_VAR: // 自分へ戻ってくる関数の、スタックの上の変数
        if (n->var == NULL) break;
        o = (zo_op_t){3, 2, c->zfp_off, c->zfsym};
        zo_ld(c, 0, o);
        zo_addhl(c, n->var->offset);
        return;
    case ND_DEREF:
        zo_val(c, n->lhs, 2);
        return;
    case ND_MEMBER:
        if (n->member == NULL) break;
        zo_addr(c, n->lhs);
        zo_addhl(c, n->member->offset);
        return;
    case ND_CPART:
        zo_val(c, n->lhs, 2);
        if (n->ival != 0) {
            zo_addhl(c, (((n->lhs->ty != NULL) && (n->lhs->ty->base != NULL))
                             ? n->lhs->ty->base->size : 8));
        }
        return;
    case ND_COMMA:
        zo_void(c, n->lhs);
        zo_addr(c, n->rhs);
        return;
    case ND_CALL: case ND_COND: case ND_STMT_EXPR: case ND_ASSIGN:
        if (!sgcc_is_int(n->ty)) {
            zo_val(c, n, 2);
            return;
        }
        break;
    default:
        break;
    }
    tz80_err(c->diag, n->line, "Z80: not an lvalue");
}

static void zo_ldhl(tz80_ctx_t *c, int size, int want, bool uns) { // (HL) の値を読む
    if (want == 1) {
        z1(c, 0x7Eu);
        return;
    }
    if (size == 4) {
        if (want == 4) {
            zo_rt(c, ZR_LD32);
            return;
        }
        size = 2;
    }
    if (size == 1) {
        if (uns) {
            z1(c, 0x6Eu); // LD L,(HL)
            z2(c, 0x26u, 0);
            if (want == 4) z3(c, 0x11u, 0);
        } else {
            z1(c, 0x7Eu);
            zo_fit(c, 1, want, false);
        }
        return;
    }
    z1(c, 0x7Eu); // LD A,(HL)
    z1(c, 0x23u);
    z1(c, 0x66u); // LD H,(HL)
    z1(c, 0x6Fu); // LD L,A
    zo_fit(c, 2, want, uns);
}

// ---- 2 項の値をそろえる ----
// l を HL、r を DE に。swap を渡せば、入れ替わってもよい（入れ替わったら真を返す）
static bool zo_pair(tz80_ctx_t *c, const sgcc_node_t *l, const sgcc_node_t *r, bool swap) {
    zo_op_t o;
    if (zo_opnd(c, r, 2, &o)) {
        zo_val(c, l, 2);
        zo_ld(c, 1, o);
        return false;
    }
    if (zo_opnd(c, l, 2, &o) && ((o.k != 3) || sgcc_no_side(r))) {
        zo_val(c, r, 2);
        if (swap) {
            zo_ld(c, 1, o);
            return true;
        }
        z1(c, 0xEBu);
        zo_ld(c, 0, o);
        return false;
    }
    zo_val(c, l, 2);
    z1(c, 0xE5u); // PUSH HL
    zo_val(c, r, 2);
    z1(c, 0xD1u); // POP DE
    if (swap) return true;
    z1(c, 0xEBu);
    return false;
}

static void zo_pool(tz80_ctx_t *c, uint32_t v) { // LD BC,定数の置き場
    int i = 0;
    while ((i < c->n_zk) && (c->zk[i] != v)) i++;
    if (i == c->n_zk) {
        if (!zo_grow(c, (void **)&c->zk, c->n_zk, &c->cap_zk, sizeof(*c->zk))) return;
        c->zk[c->n_zk++] = v;
    }
    zs(c, 0x01u, ".zk", (i * 4));
}

// l を DEHL、r の番地を BC に。戻り値: 1 = 入れ替わった、2 = あとで 4 バイト下ろす
static int zo_quad(tz80_ctx_t *c, const sgcc_node_t *l, const sgcc_node_t *r, bool swap) {
    zo_op_t o;
    for (int i = 0; i < 2; i++) {
        const sgcc_node_t *a = ((i == 0) ? l : r);
        const sgcc_node_t *b = ((i == 0) ? r : l);
        if ((i == 1) && (!(swap && sgcc_no_side(a)))) break;
        if (!zo_opnd(c, b, 4, &o)) continue;
        if ((i == 1) && (o.k == 3) && (!sgcc_no_side(a))) break;
        zo_val(c, a, 4);
        if (o.k == 1) {
            zo_pool(c, (uint32_t)o.v);
        } else {
            o.k = 2;
            zo_ld(c, 2, o);
        }
        return i;
    }
    const bool free_order = (sgcc_no_side(l) && sgcc_no_side(r));
    if (free_order || swap) {
        const sgcc_node_t *first = (free_order ? r : l);
        zo_val(c, first, 4);
        z1(c, 0xD5u); // PUSH DE
        z1(c, 0xE5u); // PUSH HL
        zo_val(c, (free_order ? l : r), 4);
        zo_rt(c, ZR_BCSP);
        return (2 | (free_order ? 0 : 1));
    }
    zo_val(c, l, 4);
    z1(c, 0xD5u);
    z1(c, 0xE5u);
    zo_val(c, r, 4);
    o = (zo_op_t){2, 2, (int32_t)Z80_ZP_ADDR(ZP_TMP2), NULL};
    zo_st(c, o, 4);
    z1(c, 0xE1u);
    z1(c, 0xD1u);
    zo_ld(c, 2, o);
    return 0;
}
static void zo_unquad(tz80_ctx_t *c, int q) {
    if ((q & 2) == 0) return;
    z1(c, 0xC1u); // POP BC（フラグも値も変わらない）
    z1(c, 0xC1u);
}

// ---- 比較とフラグ ----
static int zo_tst(tz80_ctx_t *c, const sgcc_node_t *n) { // 0 なら Z
    zo_op_t o;
    if (!sgcc_is_int(n->ty)) {
        zo_val(c, n, 2);
    } else {
        while ((n->kind == ND_CAST) && sgcc_is_int(n->lhs->ty) && // 0 かどうかは広げても同じ
               ((n->ty->size >= n->lhs->ty->size) || (n->ty->kind == TY_BOOL))) n = n->lhs;
        if (sgcc_is_int(n->ty)) {
            if (sgcc_fits8(n) || (n->ty->size == 1)) {
                zo_val(c, n, 1);
                if (c->zaz_at != c->img.len) z1(c, 0xB7u); // OR A
                return ZC_NZ;
            }
            if ((n->kind == ND_BITAND) && sgcc_is_num(n->rhs)) {
                const uint32_t k = (uint32_t)zo_kval(n->rhs);
                for (int i = 0; i < n->ty->size; i++) { // 1 バイトだけ見ればよい
                    const uint32_t m = ((k >> (i * 8)) & 0xFFu);
                    if ((m == 0) || ((k & ((n->ty->size == 4) ? 0xFFFFFFFFu : 0xFFFFu)) !=
                                     (m << (i * 8)))) continue;
                    if (zo_opnd(c, n->lhs, n->ty->size, &o) && (o.k == 3) &&
                        (o.size == n->ty->size)) {
                        z1(c, 0x3Au);
                        zo_at16(c, o, i);
                    } else {
                        static const uint8_t k_get[4] = {0x7D, 0x7C, 0x7B, 0x7A};
                        zo_val(c, n->lhs, ((i == 0) ? 1 : ((i == 1) ? 2 : 4)));
                        if (i > 0) z1(c, k_get[i]);
                    }
                    if (m == 0xFFu) z1(c, 0xB7u);
                    else z2(c, 0xE6u, m);
                    return ZC_NZ;
                }
            }
            if (n->ty->size == 4) {
                if (zo_opnd(c, n, 4, &o) && (o.k == 3) && (!zo_has(c, o))) {
                    o.k = 2;
                    o.size = 2;
                    zo_ld(c, 0, o);
                    zo_rt(c, ZR_TST32);
                    return ZC_NZ;
                }
                zo_val(c, n, 4);
                z1(c, 0x7Au);
                z1(c, 0xB3u);
                z1(c, 0xB4u);
                z1(c, 0xB5u);
                return ZC_NZ;
            }
        }
        zo_val(c, n, 2);
    }
    const bool k = (c->zhl_at == c->img.len);
    z1(c, 0x7Cu); // LD A,H
    z1(c, 0xB5u); // OR L
    if (k) c->zhl_at = c->img.len;
    return ZC_NZ;
}

static bool zo_is_cmp(const sgcc_node_t *n) {
    return ((n->kind == ND_EQ) || (n->kind == ND_NE) || (n->kind == ND_LT) || (n->kind == ND_LE));
}

static void zo_cp8(tz80_ctx_t *c, const sgcc_node_t *r) { // CP r（r は zo_mem8 で読めるもの）
    zo_op_t o;
    if (zo_opnd(c, r, 1, &o)) {
        if (o.k == 1) {
            z2(c, 0xFEu, (uint32_t)o.v);
            return;
        }
        o.k = 2;
        o.size = 2;
        zo_ld(c, 0, o);
    } else {
        zo_addr(c, sgcc_narrow(r, 1));
    }
    z1(c, 0xBEu);
}
static bool zo_mem8(tz80_ctx_t *c, const sgcc_node_t *r) { // A を壊さずに指せる 1 バイトか
    zo_op_t o;
    if (zo_opnd(c, r, 1, &o)) return true;
    r = sgcc_narrow(r, 1);
    return (zo_is_lv(r) && sgcc_is_int(r->ty) && zo_light(c, r, false));
}

// n が真のときに成り立つ条件を返す
static int zo_flags(tz80_ctx_t *c, const sgcc_node_t *n) {
    const sgcc_node_t *l = n->lhs;
    const sgcc_node_t *r = n->rhs;
    const bool eq = ((n->kind == ND_EQ) || (n->kind == ND_NE));
    bool le = (n->kind == ND_LE);
    int inv = ((n->kind == ND_NE) ? 1 : 0);
    const bool ints = (sgcc_is_int(l->ty) && sgcc_is_int(r->ty));
    bool u = false;
    int w = 2;
    if (ints) w = val_size(common_op_type(l->ty, r->ty, &u));
    else u = true;
    zo_op_t o;
    if (sgcc_is_num(l) && (!sgcc_is_num(r))) { // 定数は右に
        if (eq) {
            const sgcc_node_t *t = l;
            l = r;
            r = t;
        }
    }
    const uint32_t mask = ((w == 4) ? 0xFFFFFFFFu : 0xFFFFu);
    const bool b8ok = (ints && sgcc_fits8(l) && sgcc_fits8(r));
    if (b8ok) {
        u = true;
        w = 1;
    }
    if ((!eq) && sgcc_is_num(l) && (!sgcc_is_num(r)) && ints) {
        // k < x は !(x <= k)、k <= x は !(x < k)
        const sgcc_node_t *t = l;
        l = r;
        r = t;
        le = (!le);
        inv ^= 1;
    }
    uint32_t k = 0;
    const bool isk = (ints && sgcc_is_num(r));
    if (isk) k = ((uint32_t)zo_kval(r) & ((w == 1) ? 0xFFu : mask));
    if (isk && le) { // x <= k は x < k + 1
        const uint32_t top = ((w == 1) ? 0xFFu : (u ? mask : (mask >> 1)));
        if (k == top) { // いつも真
            zo_void(c, l);
            z1(c, 0x37u); // SCF
            return (ZC_C ^ inv);
        }
        k = ((k + 1u) & mask);
        le = false;
    }
    if (isk && eq && (k == 0)) return (zo_tst(c, l) ^ 1 ^ inv);
    if (isk && (!eq) && u && (k == 1)) return (zo_tst(c, l) ^ 1 ^ inv); // x < 1
    if (isk && (!eq) && u && (k == 0)) { // いつも偽
        zo_void(c, l);
        z1(c, 0xB7u);
        return (ZC_C ^ inv);
    }
    if (w == 1) {
        if (isk) {
            zo_val(c, l, 1);
            if (eq && (k == 1)) z1(c, 0x3Du);
            else if (eq && (k == 255)) z1(c, 0x3Cu);
            else z2(c, 0xFEu, k);
            return ((eq ? ZC_Z : ZC_C) ^ inv);
        }
        const bool fr = (sgcc_no_side(l) && sgcc_no_side(r));
        if (zo_mem8(c, r) && (!le)) {
            zo_val(c, l, 1);
            zo_cp8(c, r);
            return ((eq ? ZC_Z : ZC_C) ^ inv);
        }
        if (zo_mem8(c, l) && fr && (le || eq)) { // l <= r は !(r < l)
            zo_val(c, r, 1);
            zo_cp8(c, l);
            return ((eq ? ZC_Z : ZC_NC) ^ inv);
        }
        zo_val(c, l, 1);
        z1(c, 0xF5u); // PUSH AF
        zo_val(c, r, 1);
        z1(c, 0xC1u); // POP BC
        if (eq || le) {
            z1(c, 0xB8u); // CP B: r - l
            return ((eq ? ZC_Z : ZC_NC) ^ inv);
        }
        z1(c, 0x4Fu); // LD C,A
        z1(c, 0x78u); // LD A,B
        z1(c, 0xB9u); // CP C
        return (ZC_C ^ inv);
    }
    const bool neg0 = (isk && (!eq) && (!u) && (k == 0)); // 負か
    if (w == 4) {
        if (neg0) {
            if (zo_opnd(c, l, 4, &o) && (o.k == 3)) {
                z1(c, 0x3Au);
                zo_at16(c, o, 3);
                z1(c, 0x17u); // RLA
                return (ZC_C ^ inv);
            }
            zo_val(c, l, 4);
            z2(c, 0xCBu, 0x7Au); // BIT 7,D
            return (ZC_NZ ^ inv);
        }
        int q = 0;
        if (isk) {
            zo_val(c, l, 4);
            zo_pool(c, k);
        } else {
            q = (le ? zo_quad(c, r, l, false) : zo_quad(c, l, r, eq));
        }
        zo_rt(c, ((eq || u) ? ZR_CMP32 : ZR_SCMP32));
        zo_unquad(c, q);
        return ((eq ? ZC_Z : (le ? ZC_NC : ZC_C)) ^ inv);
    }
    if (neg0) {
        if (zo_opnd(c, l, 2, &o) && (o.k == 3) && (o.size >= 2)) {
            z1(c, 0x3Au);
            zo_at16(c, o, 1);
            z1(c, 0x17u);
            return (ZC_C ^ inv);
        }
        zo_val(c, l, 2);
        z2(c, 0xCBu, 0x7Cu); // BIT 7,H
        return (ZC_NZ ^ inv);
    }
    if (isk && eq && ((k <= 3u) || (k >= 0xFFFDu))) {
        zo_val(c, l, 2);
        zo_addhl(c, -(int32_t)(int16_t)k);
        z1(c, 0x7Cu);
        z1(c, 0xB5u);
        return (ZC_Z ^ inv);
    }
    if (isk && (!eq) && u && ((k & 0xFFu) == 0)) { // 上のバイトだけで決まる
        if (zo_opnd(c, l, 2, &o) && (o.k == 3) && (o.size >= 2)) {
            z1(c, 0x3Au);
            zo_at16(c, o, 1);
        } else {
            zo_val(c, l, 2);
            z1(c, 0x7Cu);
        }
        z2(c, 0xFEu, (k >> 8));
        return (ZC_C ^ inv);
    }
    if (isk) {
        zo_val(c, l, 2);
        z3(c, 0x11u, k);
    } else if (le) {
        (void)zo_pair(c, r, l, false);
    } else {
        (void)zo_pair(c, l, r, eq);
    }
    if (eq || u) {
        z1(c, 0xB7u); // OR A
        z2(c, 0xEDu, 0x52u); // SBC HL,DE
    } else {
        zo_rt(c, ZR_SCMP16);
    }
    return ((eq ? ZC_Z : (le ? ZC_NC : ZC_C)) ^ inv);
}

static void zo_br(tz80_ctx_t *c, const sgcc_node_t *n, bool sense, int label) {
    if (c->diag->has_error || zo_dead(c)) return;
    switch (n->kind) {
    case ND_NUM:
        if (sgcc_is_int(n->ty)) {
            if ((zo_kval(n) != 0) == sense) zo_jp(c, label);
            return;
        }
        break;
    case ND_LOGNOT:
        zo_br(c, n->lhs, (!sense), label);
        return;
    case ND_LOGAND: case ND_LOGOR:
        if ((n->kind == ND_LOGAND) == sense) { // 両方見てから
            const int skip = zo_label(c);
            zo_br(c, n->lhs, (!sense), skip);
            zo_br(c, n->rhs, sense, label);
            zo_here(c, skip);
        } else {
            zo_br(c, n->lhs, sense, label);
            zo_br(c, n->rhs, sense, label);
        }
        return;
    case ND_COMMA:
        zo_void(c, n->lhs);
        zo_br(c, n->rhs, sense, label);
        return;
    case ND_CAST:
        if (sgcc_is_int(n->lhs->ty) && sgcc_is_int(n->ty) &&
            ((n->ty->kind == TY_BOOL) || (n->ty->size >= n->lhs->ty->size))) {
            zo_br(c, n->lhs, sense, label);
            return;
        }
        break;
    default:
        break;
    }
    const int cc = (zo_is_cmp(n) ? zo_flags(c, n) : zo_tst(c, n));
    zo_jc(c, (sense ? cc : (cc ^ 1)), label);
}

// 条件の値（0 / 1）を want バイトで
static void zo_truth(tz80_ctx_t *c, const sgcc_node_t *n, int want) {
    bool inv = false;
    while ((n->kind == ND_LOGNOT) && (n->lhs->kind != ND_LOGAND) && (n->lhs->kind != ND_LOGOR)) {
        inv = (!inv);
        n = n->lhs;
    }
    if ((n->kind == ND_LOGAND) || (n->kind == ND_LOGOR) || (n->kind == ND_LOGNOT)) {
        const int f = zo_label(c);
        const int end = zo_label(c);
        zo_br(c, n, inv, f);
        if (want == 1) z2(c, 0x3Eu, 1);
        else z3(c, 0x21u, 1);
        zo_jp(c, end);
        zo_here(c, f);
        if (want == 1) z1(c, 0xAFu);
        else z3(c, 0x21u, 0);
        zo_here(c, end);
    } else {
        int cc = (zo_is_cmp(n) ? zo_flags(c, n) : zo_tst(c, n));
        if (inv) cc ^= 1;
        if (want == 1) {
            if (cc == ZC_C) {
                z2(c, 0x3Eu, 0); // LD A,0（フラグは変わらない）
                z1(c, 0x17u);    // RLA
            } else {
                z2(c, 0x3Eu, 0);
                z2(c, (0x20u | ((uint32_t)(cc ^ 1) << 3)), 1);
                z1(c, 0x3Cu);
            }
        } else if (cc == ZC_C) {
            z3(c, 0x21u, 0);
            z2(c, 0xEDu, 0x6Au); // ADC HL,HL
        } else {
            z3(c, 0x21u, 0);
            z2(c, (0x20u | ((uint32_t)(cc ^ 1) << 3)), 1);
            z1(c, 0x2Cu); // INC L
        }
    }
    if (want == 4) z3(c, 0x11u, 0);
}

// ---- 計算 ----
static bool zo_comm(int k) {
    return ((k == ND_ADD) || (k == ND_MUL) || (k == ND_BITAND) || (k == ND_BITOR) ||
            (k == ND_BITXOR));
}
static int zo_log2(uint32_t k) {
    if ((k == 0) || ((k & (k - 1u)) != 0)) return -1;
    int b = 0;
    while ((k >> b) != 1u) b++;
    return b;
}

// A = A op r（r は定数か (HL)）の形の番号。0 = ADD、1 = SUB、2 = AND、3 = XOR、4 = OR
static int zo_op8(int kind) {
    switch (kind) {
    case ND_ADD: return 0;
    case ND_SUB: return 2;
    case ND_BITAND: return 4;
    case ND_BITXOR: return 5;
    case ND_BITOR: return 6;
    default: return -1;
    }
}

static void zo_op8k(tz80_ctx_t *c, int op, uint32_t k) { // A = A op k
    k &= 0xFFu;
    if (op == 2) {
        op = 0;
        k = ((0u - k) & 0xFFu);
    }
    if ((op == 4) ? (k == 0xFFu) : (k == 0)) return;
    if ((op == 0) && (k == 1)) z1(c, 0x3Cu);
    else if ((op == 0) && (k == 0xFFu)) z1(c, 0x3Du);
    else if ((op == 5) && (k == 0xFFu)) {
        z1(c, 0x2Fu); // CPL はフラグを変えない
        return;
    } else if ((op == 4) && (k == 0)) z1(c, 0xAFu);
    else z2(c, (0xC6u | ((uint32_t)op << 3)), k);
    c->zaz_at = c->img.len;
}

static void zo_bin8(tz80_ctx_t *c, const sgcc_node_t *n) { // A に
    const int op = zo_op8(n->kind);
    const sgcc_node_t *l = n->lhs;
    const sgcc_node_t *r = n->rhs;
    zo_op_t o;
    const bool comm = zo_comm(n->kind);
    if (zo_opnd(c, l, 1, &o) && (o.k == 1) && comm) {
        const sgcc_node_t *t = l;
        l = r;
        r = t;
    }
    if (zo_opnd(c, r, 1, &o) && (o.k == 1)) {
        zo_val(c, l, 1);
        zo_op8k(c, op, (uint32_t)o.v);
        return;
    }
    if ((!zo_mem8(c, r)) && comm && zo_mem8(c, l) && sgcc_no_side(r) && sgcc_no_side(l)) {
        const sgcc_node_t *t = l;
        l = r;
        r = t;
    }
    if (zo_mem8(c, r)) {
        zo_val(c, l, 1);
        if (zo_opnd(c, r, 1, &o)) {
            o.k = 2;
            o.size = 2;
            zo_ld(c, 0, o);
        } else {
            zo_addr(c, sgcc_narrow(r, 1));
        }
        z1(c, (0x86u | ((uint32_t)op << 3)));
        c->zaz_at = c->img.len;
        return;
    }
    zo_val(c, l, 1);
    z1(c, 0xF5u);
    zo_val(c, r, 1);
    z1(c, 0xC1u); // POP BC: B = l
    if (op == 2) {
        z1(c, 0x4Fu);
        z1(c, 0x78u);
        z1(c, 0x91u); // SUB C
    } else {
        z1(c, (0x80u | ((uint32_t)op << 3)));
    }
}

static void zo_mulk(tz80_ctx_t *c, uint32_t k) { // HL *= k
    k &= 0xFFFFu;
    if (k == 0) {
        z3(c, 0x21u, 0);
        return;
    }
    int top = 15;
    while ((k >> top) == 0) top--;
    int ones = 0;
    for (uint32_t t = k; t != 0; t &= (t - 1u)) ones++;
    const int cost = (top + ((ones > 1) ? (ones + 1) : 0));
    if (cost <= ((c->opt >= SGCC_OS) ? 7 : 12)) {
        if (ones > 1) {
            z1(c, 0x54u);
            z1(c, 0x5Du); // LD D,H / LD E,L
        }
        for (int i = (top - 1); i >= 0; i--) {
            z1(c, 0x29u);
            if (((k >> i) & 1u) != 0) z1(c, 0x19u);
        }
        return;
    }
    z3(c, 0x11u, k);
    zo_rt(c, ZR_MUL16);
}

static void zo_cnt(tz80_ctx_t *c, const sgcc_node_t *r, int w) { // ずらす回数を A に（値は残す）
    zo_op_t o;
    if (zo_opnd(c, r, 1, &o)) {
        if (o.k == 1) {
            z2(c, 0x3Eu, (uint32_t)o.v);
        } else {
            z1(c, 0x3Au);
            zo_at16(c, o, 0);
        }
        return;
    }
    if (w == 4) z1(c, 0xD5u);
    z1(c, 0xE5u);
    zo_val(c, r, 1);
    z1(c, 0xE1u);
    if (w == 4) z1(c, 0xD1u);
}

static void zo_shift(tz80_ctx_t *c, const sgcc_node_t *n, int want) {
    const int ts = n->ty->size;
    const bool left = (n->kind == ND_SHL);
    const bool u = sgcc_is_uns(n->ty);
    const sgcc_node_t *r = sgcc_narrow(n->rhs, 1);
    const bool isk = sgcc_is_num(r);
    int k = (isk ? (int)((uint32_t)r->ival & 0xFFu) : 0);
    int w = ((left && (want < ts)) ? want : ((ts < 2) ? 2 : ts));
    if ((!left) && sgcc_fits8(n->lhs)) { // 符号は付かないので 1 バイトで済む
        if (isk) {
            if (k >= 8) {
                zo_void(c, n->lhs);
                z1(c, 0xAFu);
            } else {
                zo_val(c, n->lhs, 1);
                if (k == 7) {
                    z1(c, 0x07u); // RLCA
                    z2(c, 0xE6u, 1);
                } else if (k == 4) {
                    for (int i = 0; i < 4; i++) z1(c, 0x0Fu);
                    z2(c, 0xE6u, 0x0Fu);
                } else {
                    for (int i = 0; i < k; i++) z2(c, 0xCBu, 0x3Fu); // SRL A
                }
            }
            zo_fit(c, 1, want, true);
            return;
        }
        w = 2;
    }
    if (w == 1) {
        if (isk && (k <= 4)) {
            zo_val(c, n->lhs, 1);
            for (int i = 0; i < k; i++) z1(c, 0x87u);
            return;
        }
        w = 2;
    }
    zo_val(c, n->lhs, w);
    if (isk && (w == 2)) {
        if (k >= 8) {
            if (left) {
                z1(c, 0x65u); // LD H,L
                z2(c, 0x2Eu, 0);
            } else if (u) {
                z1(c, 0x6Cu); // LD L,H
                z2(c, 0x26u, 0);
            } else {
                z1(c, 0x7Cu);
                zo_fit(c, 1, 2, false);
            }
            k -= 8;
            if ((k <= 2) && (!left) && u) {
                for (; k > 0; k--) z2(c, 0xCBu, 0x3Du); // SRL L
            }
        }
        if (left && (k <= 5)) {
            for (; k > 0; k--) z1(c, 0x29u);
        } else if ((!left) && (k == 1)) {
            z2(c, 0xCBu, (u ? 0x3Cu : 0x2Cu));
            z2(c, 0xCBu, 0x1Du);
            k = 0;
        }
        if (k > 0) {
            z2(c, 0x3Eu, (uint32_t)k);
            zo_rt(c, (left ? ZR_SHL16 : (u ? ZR_SHR16 : ZR_SAR16)));
        }
    } else if (isk) {
        if (k >= 16) {
            if (left) {
                z1(c, 0xEBu);
                z3(c, 0x21u, 0);
            } else {
                z1(c, 0xEBu);
                if (u) z3(c, 0x11u, 0);
                else zo_rt(c, ZR_SEXT);
            }
            k -= 16;
        }
        if ((k >= 8) && (left || u)) {
            if (left) {
                z1(c, 0x53u); z1(c, 0x5Cu); z1(c, 0x65u); // D=E E=H H=L
                z2(c, 0x2Eu, 0);
            } else {
                z1(c, 0x6Cu); z1(c, 0x63u); z1(c, 0x5Au); // L=H H=E E=D
                z2(c, 0x16u, 0);
            }
            k -= 8;
        }
        if (left && (k == 1)) {
            z1(c, 0x29u);
            z2(c, 0xCBu, 0x13u);
            z2(c, 0xCBu, 0x12u);
        } else if (k > 0) {
            z2(c, 0x3Eu, (uint32_t)k);
            zo_rt(c, (left ? ZR_SHL32 : (u ? ZR_SHR32 : ZR_SAR32)));
        }
    } else {
        zo_cnt(c, n->rhs, w);
        if (w == 2) zo_rt(c, (left ? ZR_SHL16 : (u ? ZR_SHR16 : ZR_SAR16)));
        else zo_rt(c, (left ? ZR_SHL32 : (u ? ZR_SHR32 : ZR_SAR32)));
    }
    if ((want < w) && (want == 1)) z1(c, 0x7Du);
    else if (want > w) zo_fit(c, w, want, u);
}

static void zo_div(tz80_ctx_t *c, const sgcc_node_t *n, int want) {
    const int w = ((n->ty->size < 2) ? 2 : n->ty->size);
    const bool mod = (n->kind == ND_MOD);
    // 負にならないと分かっていれば符号なしで割る
    const bool u = (sgcc_is_uns(n->ty) || (sgcc_fits8(n->lhs) && sgcc_fits8(n->rhs)));
    const sgcc_node_t *r = n->rhs;
    const int b = ((u && sgcc_is_num(r)) ? zo_log2((uint32_t)zo_kval(r)) : -1);
    if (b >= 0) { // 2 のべき乗
        sgcc_node_t k = *r;
        sgcc_node_t m = *n;
        m.rhs = &k;
        k.ival = (mod ? (r->ival - 1) : b);
        m.kind = (mod ? ND_BITAND : ND_SHR);
        zo_val(c, &m, want);
        return;
    }
    if (w == 2) {
        (void)zo_pair(c, n->lhs, r, false);
        zo_rt(c, (u ? ZR_UDIV16 : (mod ? ZR_SMOD16 : ZR_SDIV16)));
        if (u && mod) z1(c, 0xEBu);
    } else {
        const int q = zo_quad(c, n->lhs, r, false);
        zo_rt(c, (u ? (mod ? ZR_UMOD32 : ZR_UDIV32) : (mod ? ZR_SMOD32 : ZR_SDIV32)));
        zo_unquad(c, q);
    }
    zo_fit(c, ((want < w) ? ((want == 1) ? 2 : want) : w), want, sgcc_is_uns(n->ty));
}

static void zo_bit16k(tz80_ctx_t *c, int op, uint32_t k) { // HL op= k
    static const uint8_t k_get[2] = {0x7D, 0x7C};
    static const uint8_t k_put[2] = {0x6F, 0x67};
    for (int i = 0; i < 2; i++) {
        const uint32_t m = ((k >> (i * 8)) & 0xFFu);
        if (m == ((op == 4) ? 0xFFu : 0u)) continue;
        if ((op == 4) && (m == 0)) {
            z2(c, ((i == 0) ? 0x2Eu : 0x26u), 0);
        } else if ((op == 6) && (m == 0xFFu)) {
            z2(c, ((i == 0) ? 0x2Eu : 0x26u), 0xFFu);
        } else if ((op != 5) && (zo_log2((op == 4) ? (m ^ 0xFFu) : m) >= 0)) {
            z2(c, 0xCBu, (((op == 4) ? 0x80u : 0xC0u) | // RES / SET
                          ((uint32_t)zo_log2((op == 4) ? (m ^ 0xFFu) : m) << 3) |
                          ((i == 0) ? 5u : 4u)));
        } else {
            z1(c, k_get[i]);
            zo_op8k(c, op, m);
            z1(c, k_put[i]);
        }
    }
}

static void zo_bin(tz80_ctx_t *c, const sgcc_node_t *n, int want) {
    const int ts = ((n->ty->size < 2) ? 2 : n->ty->size);
    const int op = zo_op8(n->kind);
    const sgcc_node_t *l = n->lhs;
    const sgcc_node_t *r = n->rhs;
    const bool comm = zo_comm(n->kind);
    zo_op_t o;
    if ((n->kind == ND_SHL) || (n->kind == ND_SHR)) {
        zo_shift(c, n, want);
        return;
    }
    if ((n->kind == ND_DIV) || (n->kind == ND_MOD)) {
        zo_div(c, n, want);
        return;
    }
    if ((op >= 0) && ((want == 1) || ((op >= 4) && sgcc_fits8(n)))) {
        zo_bin8(c, n);
        zo_fit(c, 1, want, true);
        return;
    }
    const int w = ((want >= ts) ? ts : ((want == 1) ? 2 : want));
    if (comm && sgcc_is_num(sgcc_narrow(l, w))) {
        const sgcc_node_t *t = l;
        l = r;
        r = t;
    }
    const bool isk = (zo_opnd(c, r, w, &o) && (o.k == 1));
    if (w == 2) {
        if (isk && (op >= 4)) {
            zo_val(c, l, 2);
            zo_bit16k(c, op, (uint32_t)o.v);
        } else if (isk && (op >= 0)) {
            zo_val(c, l, 2);
            zo_addhl(c, ((op == 0) ? o.v : -o.v));
        } else if (isk) {
            zo_val(c, l, 2);
            zo_mulk(c, (uint32_t)o.v);
        } else {
            (void)zo_pair(c, l, r, comm);
            switch (n->kind) {
            case ND_ADD: z1(c, 0x19u); break;
            case ND_SUB: z1(c, 0xB7u); z2(c, 0xEDu, 0x52u); break;
            case ND_MUL: zo_rt(c, ZR_MUL16); break;
            case ND_BITAND: zo_rt(c, ZR_AND16); break;
            case ND_BITOR: zo_rt(c, ZR_OR16); break;
            default: zo_rt(c, ZR_XOR16); break;
            }
        }
    } else {
        uint32_t k = (uint32_t)o.v;
        if (isk && (n->kind == ND_SUB)) k = (0u - k);
        if (isk && (op >= 0) && (op < 4) && (k <= 0xFFFFu)) {
            zo_val(c, l, 4);
            if (k == 1) {
                zo_rt(c, ZR_INC32);
            } else if (k != 0) {
                z3(c, 0x01u, k);
                zo_rt(c, ZR_ADDK32);
            }
        } else if (isk && (op == 4) && (((k & 0xFFFFu) == 0xFFFFu) || (k <= 0xFFFFu))) {
            if (k <= 0xFFFFu) { // 上は 0 になる
                zo_val(c, l, 2);
                zo_bit16k(c, 4, k);
                z3(c, 0x11u, 0);
            } else {
                zo_val(c, l, 4);
                z1(c, 0xEBu);
                zo_bit16k(c, 4, (k >> 16));
                z1(c, 0xEBu);
            }
        } else if (isk && (op > 4) && (k <= 0xFFFFu)) {
            zo_val(c, l, 4);
            zo_bit16k(c, op, k);
        } else {
            if (isk && (op == 2)) { // 引くのは、負の定数を足す
                zo_val(c, l, 4);
                zo_pool(c, k);
                zo_rt(c, ZR_ADD32);
            } else if ((n->kind == ND_ADD) && sgcc_no_side(l) && sgcc_no_side(r) &&
                       (zo_opnd(c, sgcc_narrow(r, 4), 4, &o) == false) &&
                       (r->kind == ND_CAST) && sgcc_is_int(r->lhs->ty) &&
                       sgcc_is_uns(r->lhs->ty) && (r->lhs->ty->size <= 2) &&
                       zo_opnd(c, r->lhs, 2, &o)) { // 符号なしの短いものを足す
                zo_val(c, l, 4);
                zo_ld(c, 2, o);
                zo_rt(c, ZR_ADDK32);
            } else {
                static const uint8_t k_rt[7] = {ZR_ADD32, 0, ZR_SUB32, 0, ZR_AND32, ZR_XOR32,
                                                ZR_OR32};
                const int q = zo_quad(c, l, r, comm);
                zo_rt(c, ((op >= 0) ? k_rt[op] : ZR_MUL32));
                zo_unquad(c, q);
            }
        }
    }
    if (want < w) z1(c, 0x7Du);
    else zo_fit(c, w, want, sgcc_is_uns(n->ty));
}

// ---- 代入 ----
static void zo_truth(tz80_ctx_t *c, const sgcc_node_t *n, int want);

static void zo_to(tz80_ctx_t *c, const sgcc_node_t *n, const sgcc_type_t *t) { // 型 t の値に
    if (!sgcc_is_int(t)) {
        zo_val(c, n, 2);
    } else if ((t->kind == TY_BOOL) &&
               (!((n->ty != NULL) && (n->ty->kind == TY_BOOL)))) {
        zo_truth(c, n, 1);
    } else {
        zo_val(c, n, t->size);
    }
}

static void zo_sthl(tz80_ctx_t *c, int size) { // (HL) = A / DE
    if (size == 1) {
        z1(c, 0x77u);
        return;
    }
    z1(c, 0x73u); // LD (HL),E
    z1(c, 0x23u);
    z1(c, 0x72u); // LD (HL),D
}

// x = x op k の形のうち、短く書けるもの（値は要らないとき）
static bool zo_rmw(tz80_ctx_t *c, const sgcc_node_t *lv, const sgcc_node_t *r) {
    const int sz = lv->ty->size;
    if (lv->ty->kind == TY_BOOL) return false;
    r = sgcc_narrow(r, sz);
    const int op = zo_op8(r->kind);
    if (op < 0) return false;
    const sgcc_node_t *a = sgcc_narrow(r->lhs, sz);
    const sgcc_node_t *b = sgcc_narrow(r->rhs, sz);
    if (zo_comm(r->kind) && (!sgcc_same(a, lv))) {
        const sgcc_node_t *t = a;
        a = b;
        b = t;
    }
    if ((!sgcc_same(a, lv)) || (!sgcc_no_side(lv))) return false;
    zo_op_t o;
    zo_op_t k;
    const bool st = zo_static(c, lv, &o);
    const bool isk = (zo_opnd(c, b, sz, &k) && (k.k == 1));
    int32_t v = 0;
    if (isk) v = ((op == 2) ? -k.v : k.v);
    const bool add = (op <= 2);
    if (sz == 1) {
        v = (int8_t)v;
        if (isk && add && ((v == 1) || (v == -1))) {
            zo_addr(c, lv);
            z1(c, ((v == 1) ? 0x34u : 0x35u)); // INC / DEC (HL)
            return true;
        }
        if (st) return false;
        if (isk) {
            zo_addr(c, lv);
            z1(c, 0x7Eu);
            zo_op8k(c, op, (uint32_t)k.v);
            z1(c, 0x77u);
            return true;
        }
        if (!(zo_comm(r->kind) && zo_light(c, lv, false))) return false;
        zo_val(c, b, 1);
        zo_addr(c, lv);
        z1(c, (0x86u | ((uint32_t)op << 3)));
        z1(c, 0x77u);
        return true;
    }
    if ((sz == 4) && isk && add && (v == 1)) {
        zo_addr(c, lv);
        zo_rt(c, ZR_INCM32);
        return true;
    }
    if (st || (sz != 2) || (!add)) return false;
    if (isk) {
        v = (int16_t)v;
        zo_addr(c, lv);
        z1(c, 0x5Eu); // LD E,(HL)
        z1(c, 0x23u);
        z1(c, 0x56u); // LD D,(HL)
        if ((v >= -3) && (v <= 3)) {
            for (int i = 0; i < ((v < 0) ? -v : v); i++) z1(c, ((v < 0) ? 0x1Bu : 0x13u));
        } else {
            z1(c, 0xEBu);
            z3(c, 0x01u, (uint32_t)v);
            z1(c, 0x09u); // ADD HL,BC
            z1(c, 0xEBu);
        }
    } else {
        if (op != 0) return false;
        const bool simple = zo_opnd(c, b, 2, &k);
        if ((!simple) && (!zo_light(c, lv, true))) return false;
        if (!simple) {
            zo_val(c, b, 2);
            z1(c, 0x44u); // LD B,H
            z1(c, 0x4Du); // LD C,L
        }
        zo_addr(c, lv);
        z1(c, 0x5Eu);
        z1(c, 0x23u);
        z1(c, 0x56u);
        if (simple) zo_ld(c, 2, k);
        z1(c, 0xEBu);
        z1(c, 0x09u);
        z1(c, 0xEBu);
    }
    z1(c, 0x72u); // LD (HL),D
    z1(c, 0x2Bu);
    z1(c, 0x73u); // LD (HL),E
    return true;
}

// 整数の代入。want が 0 なら値は要らない。ほかは左辺の型の幅で残す
static void zo_assign(tz80_ctx_t *c, const sgcc_node_t *n, int want) {
    const sgcc_node_t *lv = n->lhs;
    const sgcc_node_t *r = n->rhs;
    const sgcc_type_t *t = lv->ty;
    const int sz = t->size;
    zo_op_t d;
    zo_op_t o;
    if ((want == 0) && zo_rmw(c, lv, r)) return;
    if (zo_static(c, lv, &d)) {
        zo_to(c, r, t);
        zo_st(c, d, sz);
        return;
    }
    const bool simple = ((t->kind != TY_BOOL) && zo_opnd(c, r, sz, &o));
    if (sz == 4) {
        const bool deref = ((lv->kind == ND_DEREF) && zo_opnd(c, sgcc_narrow(lv->lhs, 2), 2, &d) &&
                            (d.size >= 2));
        if (deref) {
            zo_to(c, r, t);
            zo_ld(c, 2, d);
            zo_rt(c, ZR_ST32);
        } else if (simple) {
            zo_addr(c, lv);
            z1(c, 0x44u);
            z1(c, 0x4Du);
            c->zhl_at = 0;
            zo_ld32(c, o);
            zo_rt(c, ZR_ST32);
        } else {
            zo_to(c, r, t);
            z1(c, 0xD5u);
            z1(c, 0xE5u);
            zo_addr(c, lv);
            zo_rt(c, ZR_ST32S);
        }
        return;
    }
    if (simple && ((want == 0) || (!zo_light(c, lv, true)))) {
        zo_addr(c, lv);
        if ((o.k == 1) && (want == 0)) {
            z2(c, 0x36u, (uint32_t)o.v);
            if (sz == 2) {
                z1(c, 0x23u);
                z2(c, 0x36u, ((uint32_t)o.v >> 8));
            }
            return;
        }
        if (sz == 1) {
            if (o.k == 1) {
                z2(c, 0x3Eu, (uint32_t)o.v);
            } else {
                z1(c, 0x3Au);
                zo_at16(c, o, 0);
            }
        } else {
            zo_ld(c, 1, o);
        }
    } else if (zo_light(c, lv, (sz == 2))) {
        zo_to(c, r, t);
        if (sz == 2) z1(c, 0xEBu);
        zo_addr(c, lv);
    } else {
        zo_to(c, r, t);
        z1(c, ((sz == 1) ? 0xF5u : 0xE5u));
        zo_addr(c, lv);
        z1(c, ((sz == 1) ? 0xF1u : 0xD1u));
    }
    zo_sthl(c, sz);
    if ((sz == 2) && (want != 0)) z1(c, 0xEBu);
}

static void zo_copy(tz80_ctx_t *c, const sgcc_node_t *n, int want) { // 構造体など
    const int size = n->lhs->ty->size;
    zo_op_t d;
    zo_op_t o;
    if (size <= 0) {
        zo_void(c, n->rhs);
        if (want != 0) zo_addr(c, n->lhs);
        return;
    }
    const bool st = zo_static(c, n->lhs, &d);
    if (st) {
        zo_val(c, n->rhs, 2);
        zo_ld(c, 1, d);
    } else if (zo_opnd(c, n->rhs, 2, &o)) {
        zo_addr(c, n->lhs);
        if (want != 0) z1(c, 0xE5u);
        z1(c, 0xEBu);
        c->zhl_at = 0;
        zo_ld(c, 0, o);
    } else {
        zo_val(c, n->rhs, 2);
        z1(c, 0xE5u);
        zo_addr(c, n->lhs);
        z1(c, 0xD1u);
        z1(c, 0xEBu);
        if (want != 0) z1(c, 0xD5u);
    }
    if (size == 8) {
        zo_rt(c, ZR_COPY8);
    } else {
        z3(c, 0x01u, (uint32_t)size);
        z2(c, 0xEDu, 0xB0u); // LDIR
    }
    if (want == 0) return;
    if (st) zo_ld(c, 0, d);
    else z1(c, 0xE1u);
}

// ---- 呼び出し ----
static void zo_pushr(tz80_ctx_t *c, int size) { // 値をハードウェアスタックへ
    if (size == 1) {
        z1(c, 0x4Fu); // LD C,A
        z1(c, 0xC5u);
        return;
    }
    if (size == 4) z1(c, 0xD5u);
    z1(c, 0xE5u);
}

static void zo_slot(tz80_ctx_t *c, zo_op_t *o, const sgcc_sfn_t *f, const sgcc_obj_t *p) {
    o->k = 2;
    o->size = 2;
    o->sym = c->zname[f - c->plan->f].frame;
    o->v = p->offset;
}

static void zo_stbc(tz80_ctx_t *c, zo_op_t d, int off) { // (d + off) = BC
    const bool keep = (c->zhl_at == c->img.len);
    z2(c, 0xEDu, 0x43u);
    zo_at16(c, d, off);
    if (keep) c->zhl_at = c->img.len;
}

static void zo_fast(tz80_ctx_t *c, const sgcc_node_t *n, sgcc_sfn_t *f) {
    const sgcc_obj_t *pl[16];
    const sgcc_node_t *al[16];
    sgcc_node_t rv;
    zo_op_t late[16];
    uint8_t how[16]; // 0 = もう入れた、1 = 積んである、2 = あとで読む
    int np = 0;
    int na = 0;
    for (const sgcc_obj_t *p = f->fn->params; (p != NULL) && (np < 16); p = p->next) pl[np++] = p;
    if (n->ret_var != NULL) { // 戻り値の置き場の番地
        memset(&rv, 0, sizeof(rv));
        rv.kind = ND_VAR;
        rv.var = n->ret_var;
        rv.ty = n->ret_var->ty;
        al[na++] = &rv;
    }
    for (const sgcc_node_t *a = n->args; (a != NULL) && (na < 16); a = a->next) al[na++] = a;
    if (na != np) {
        tz80_err(c->diag, n->line, "Z80: internal error (argument count)");
        return;
    }
    for (int i = (np - 1); i >= 1; i--) {
        const sgcc_obj_t *p = pl[np - 1 - i]; // params は逆順
        const int sz = param_size(c, p->ty, n->line);
        bool later = false;
        for (int j = 0; j < i; j++) later = (later || sgcc_has_call(al[j]));
        how[i] = 0;
        if (later) { // あとの引数を求めると、置き場が書き替わるかもしれない
            if ((p->ty->kind != TY_BOOL) && zo_opnd(c, al[i], sz, &late[i]) &&
                (late[i].k != 3)) {
                how[i] = 2;
                continue;
            }
            zo_to(c, al[i], p->ty);
            zo_pushr(c, sz);
            how[i] = 1;
            continue;
        }
        zo_op_t d;
        zo_to(c, al[i], p->ty);
        zo_slot(c, &d, f, p);
        zo_st(c, d, sz);
    }
    if (np > 0) zo_to(c, al[0], pl[np - 1]->ty);
    for (int i = 1; i < np; i++) { // 1 バイトのものは次の 1 バイトも書くので、若い順に
        const sgcc_obj_t *p = pl[np - 1 - i];
        const int sz = param_size(c, p->ty, n->line);
        if (how[i] == 0) continue;
        zo_op_t d;
        zo_slot(c, &d, f, p);
        for (int k = 0; k < ((sz == 4) ? 2 : 1); k++) {
            if (how[i] == 1) {
                z1(c, 0xC1u);
            } else {
                zo_op_t e = late[i];
                if (e.k == 1) e.v = (int32_t)(((uint32_t)e.v >> (k * 16)) & 0xFFFFu);
                zo_ld(c, 2, e);
            }
            zo_stbc(c, d, (k * 2));
        }
    }
    zs(c, 0xCDu, c->zname[f - c->plan->f].fast, 0);
    c->zcall_at = c->img.len;
}

static bool zo_builtin(tz80_ctx_t *c, const sgcc_node_t *n) { // レジスタで渡す組み込み
    static const struct { const char *name; uint8_t argc; uint8_t rt; } k_b[] = {
        {"putchar", 1, ZR_PUTCHAR}, {"puts", 1, ZR_PUTS}, {"strlen", 1, ZR_STRLEN},
        {"strcmp", 2, ZR_STRCMP}, {"strcpy", 2, ZR_STRCPY}, {"memcpy", 3, ZR_MEMCPY},
        {"memset", 3, ZR_MEMSET}, {"memcmp", 3, ZR_MEMCMP}, {"__sgcc_bdos", 2, ZR_BDOS},
    };
    if (c->object_mode || c->link_mode || user_defines_func(c, n->func_name)) return false;
    const sgcc_node_t *al[3] = {NULL, NULL, NULL};
    int na = 0;
    for (const sgcc_node_t *a = n->args; a != NULL; a = a->next) {
        if (na < 3) al[na] = a;
        na++;
    }
    for (size_t i = 0; i < (sizeof(k_b) / sizeof(k_b[0])); i++) {
        if ((strcmp(k_b[i].name, n->func_name) != 0) || (na != k_b[i].argc)) continue;
        zo_op_t o;
        const bool late = ((na == 3) && zo_opnd(c, al[2], 2, &o));
        if ((na == 3) && (!late)) {
            zo_val(c, al[2], 2);
            z1(c, 0xE5u);
        }
        if (na == 1) zo_val(c, al[0], 2);
        else (void)zo_pair(c, al[0], al[1], false);
        if (late) zo_ld(c, 2, o);
        else if (na == 3) z1(c, 0xC1u);
        zo_rt(c, k_b[i].rt);
        return true;
    }
    return false;
}

static void zo_push(tz80_ctx_t *c, int size) { // ソフトウェアスタックへ
    zo_rt(c, ((size == 4) ? ZR_PUSH32 : ((size == 2) ? ZR_PUSH16 : ZR_PUSH8)));
}

static void zo_stacked(tz80_ctx_t *c, const sgcc_node_t *n, int want) { // 積んで渡す
    const sgcc_type_t *fty = call_func_type(n);
    const sgcc_node_t *al[16];
    const sgcc_type_t *at[16];
    int na = 0;
    int total = 0;
    zo_op_t o;
    for (const sgcc_node_t *a = n->args; a != NULL; a = a->next) {
        if (na >= 16) {
            tz80_err(c->diag, n->line, "Z80: too many arguments");
            return;
        }
        const sgcc_type_t *t = a->ty;
        if ((fty != NULL) && fty->has_proto && (na < fty->n_params) && (fty->param_tys != NULL) &&
            (fty->param_tys[na] != NULL)) {
            t = fty->param_tys[na];
        } else if ((t == NULL) || ((t->size < 2) && sgcc_is_int(t))) {
            t = &k_ty_int16;
        }
        al[na] = a;
        at[na++] = t;
    }
    const bool ind = (n->func_name == NULL);
    bool held = false;
    if (ind && (!(zo_opnd(c, n->lhs, 2, &o) && (o.size >= 2)))) {
        zo_val(c, n->lhs, 2);
        z1(c, 0xE5u);
        held = true;
    }
    for (int i = (na - 1); i >= 0; i--) {
        const int sz = (sgcc_is_int(at[i]) ? at[i]->size : 2);
        zo_to(c, al[i], at[i]);
        zo_push(c, sz);
        total += sz;
    }
    if (n->ret_var != NULL) {
        sgcc_node_t rv;
        memset(&rv, 0, sizeof(rv));
        rv.kind = ND_VAR;
        rv.var = n->ret_var;
        rv.ty = n->ret_var->ty;
        zo_addr(c, &rv);
        zo_push(c, 2);
        total += 2;
    }
    if (ind) {
        if (held) z1(c, 0xE1u);
        else zo_ld(c, 0, o);
        zo_rt(c, ZR_JPHL);
    } else {
        if ((!user_defines_func(c, n->func_name)) && is_builtin_name(n->func_name)) {
            mark_builtin(c, n->func_name);
        }
        zs(c, 0xCDu, n->func_name, 0);
        c->zcall_at = c->img.len;
    }
    if (total != 0) {
        z2(c, 0x3Eu, (uint32_t)total);
        zo_rt(c, ZR_DROP);
    }
    if ((want == 0) || (!sgcc_is_int(n->ty))) return;
    o = (zo_op_t){3, (uint8_t)n->ty->size, (int32_t)Z80_ZP_ADDR(ZP_RES), NULL};
    if (n->ty->size == 1) {
        z1(c, 0x3Au);
        zo_at16(c, o, 0);
    } else if (n->ty->size == 2) {
        zo_ld(c, 0, o);
    } else {
        zo_ld32(c, o);
    }
}

static void zo_call(tz80_ctx_t *c, const sgcc_node_t *n, int want) { // 値は戻り値の型の幅で残す
    if ((n->func_name != NULL) && (strcmp(n->func_name, "__sgcc_va_start") == 0)) {
        const zo_op_t o = {3, 2, c->zva_off, c->zfsym};
        zo_ld(c, 0, o);
        return;
    }
    const bool mem = ((n->ty != NULL) && (n->ty->kind != TY_VOID) && (!sgcc_is_int(n->ty)));
    if (mem && (n->ret_var == NULL)) {
        tz80_err(c->diag, n->line, "Z80: missing hidden return storage");
        return;
    }
    sgcc_sfn_t *f = ((n->func_name != NULL) ? sgcc_plan_find(c->plan, n->func_name) : NULL);
    if ((f != NULL) && sgcc_plan_fast(f, n)) {
        zo_fast(c, n, f);
    } else if (!((f == NULL) && (n->func_name != NULL) && zo_builtin(c, n))) {
        zo_stacked(c, n, want);
    } else if ((want != 0) && sgcc_is_int(n->ty)) { // 組み込みは HL で返す
        if (n->ty->size == 1) z1(c, 0x7Du);
        else zo_fit(c, 2, n->ty->size, sgcc_is_uns(n->ty));
    }
    if (mem && (want != 0)) {
        sgcc_node_t rv;
        memset(&rv, 0, sizeof(rv));
        rv.kind = ND_VAR;
        rv.var = n->ret_var;
        rv.ty = n->ret_var->ty;
        zo_addr(c, &rv);
    }
}

// ---- 式 ----
static void zo_cond(tz80_ctx_t *c, const sgcc_node_t *n, int want) {
    const int other = zo_label(c);
    const int end = zo_label(c);
    zo_br(c, n->cond, false, other);
    for (int i = 0; i < 2; i++) {
        const sgcc_node_t *b = ((i == 0) ? n->then_br : n->else_br);
        if (i == 1) {
            zo_jp(c, end);
            zo_here(c, other);
        }
        if (want == 0) zo_void(c, b);
        else zo_val(c, b, want);
    }
    zo_here(c, end);
}

static void zo_void(tz80_ctx_t *c, const sgcc_node_t *n) {
    if ((n == NULL) || c->diag->has_error) return;
    switch (n->kind) {
    case ND_NUM: case ND_VAR:
        return;
    case ND_ADDR:
        if (!sgcc_no_side(n)) zo_addr(c, n->lhs);
        return;
    case ND_ASSIGN:
        if (sgcc_is_int(n->lhs->ty)) zo_assign(c, n, 0);
        else zo_copy(c, n, 0);
        return;
    case ND_CALL:
        zo_call(c, n, 0);
        return;
    case ND_COMMA:
        zo_void(c, n->lhs);
        zo_void(c, n->rhs);
        return;
    case ND_COND:
        zo_cond(c, n, 0);
        return;
    case ND_CAST: case ND_NEG: case ND_BITNOT: case ND_LOGNOT:
        zo_void(c, n->lhs);
        return;
    case ND_LOGAND: case ND_LOGOR: {
        const int end = zo_label(c);
        zo_br(c, n->lhs, (n->kind == ND_LOGOR), end);
        zo_void(c, n->rhs);
        zo_here(c, end);
        return;
    }
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_BITAND: case ND_BITOR: case ND_BITXOR:
    case ND_SHL: case ND_SHR: case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        zo_void(c, n->lhs);
        zo_void(c, n->rhs);
        return;
    case ND_STMT_EXPR:
        for (const sgcc_node_t *b = n->body; b != NULL; b = b->next) zo_stmt(c, b);
        return;
    default:
        break;
    }
    if ((n->ty == NULL) || (n->ty->kind == TY_VOID)) return;
    zo_val(c, n, (sgcc_is_int(n->ty) ? n->ty->size : 2));
}

static void zo_val(tz80_ctx_t *c, const sgcc_node_t *n, int want) {
    if ((n == NULL) || c->diag->has_error) return;
    zo_op_t o;
    if (zo_opnd(c, n, want, &o)) {
        if (want == 4) {
            zo_ld32(c, o);
        } else if (want == 2) {
            zo_ld(c, 0, o);
        } else if (o.k == 1) {
            if (o.v == 0) z1(c, 0xAFu);
            else z2(c, 0x3Eu, (uint32_t)o.v);
        } else {
            z1(c, 0x3Au);
            zo_at16(c, o, 0);
        }
        return;
    }
    if (n->kind == ND_STMT_EXPR) { // 最後の式の値が全体の値
        for (const sgcc_node_t *b = n->body; b != NULL; b = b->next) {
            if ((b->next == NULL) && (b->kind == ND_EXPR_STMT)) zo_val(c, b->lhs, want);
            else zo_stmt(c, b);
        }
        return;
    }
    if (n->kind == ND_COMMA) {
        zo_void(c, n->lhs);
        zo_val(c, n->rhs, want);
        return;
    }
    const bool isint = sgcc_is_int(n->ty);
    const int ts = (isint ? n->ty->size : 2);
    const bool u = ((!isint) || sgcc_is_uns(n->ty));
    const int w = ((want < ts) ? want : ts);
    if (n->kind == ND_CALL) {
        zo_call(c, n, want);
        zo_fit(c, ts, want, u);
        return;
    }
    if (n->kind == ND_COND) {
        if ((want > 1) && sgcc_fits8(n)) {
            zo_cond(c, n, 1);
            zo_fit(c, 1, want, true);
        } else {
            zo_cond(c, n, w);
            zo_fit(c, w, want, u);
        }
        return;
    }
    if (n->kind == ND_ASSIGN) {
        if (sgcc_is_int(n->lhs->ty)) zo_assign(c, n, ts);
        else zo_copy(c, n, 2);
        zo_fit(c, ts, want, u);
        return;
    }
    if (n->kind == ND_ADDR) {
        zo_addr(c, n->lhs);
        zo_fit(c, 2, want, true);
        return;
    }
    if (!isint) {
        if ((n->ty != NULL) && (n->ty->kind == TY_VOID)) zo_void(c, n);
        else if (zo_is_lv(n)) zo_addr(c, n);
        else if (n->kind == ND_CAST) zo_val(c, n->lhs, 2);
        else unsupported_type(c, n->ty, n->line);
        zo_fit(c, 2, want, true);
        return;
    }
    switch (n->kind) {
    case ND_VAR: case ND_DEREF: case ND_MEMBER: case ND_CPART:
        if ((want > ts) && zo_opnd(c, n, ts, &o)) {
            zo_val(c, n, ts);
            zo_fit(c, ts, want, u);
            return;
        }
        zo_addr(c, n);
        zo_ldhl(c, ts, want, u);
        return;
    case ND_CAST:
        if ((n->ty->kind == TY_BOOL) &&
            (!((n->lhs->ty != NULL) && (n->lhs->ty->kind == TY_BOOL)))) {
            zo_truth(c, n->lhs, want);
            return;
        }
        zo_val(c, n->lhs, w);
        zo_fit(c, w, want, u);
        return;
    case ND_NEG: case ND_BITNOT: {
        const int k = (((ts < 2) && (want > 1)) ? 1 : w);
        zo_val(c, n->lhs, k);
        if (k == 1) {
            if (n->kind == ND_NEG) z2(c, 0xEDu, 0x44u);
            else z1(c, 0x2Fu);
        } else if (k == 2) {
            if (n->kind == ND_NEG) zo_rt(c, ZR_NEG16);
            else zo_bit16k(c, 5, 0xFFFFu);
        } else {
            zo_rt(c, ((n->kind == ND_NEG) ? ZR_NEG32 : ZR_NOT32));
        }
        zo_fit(c, k, want, u);
        return;
    }
    case ND_LOGNOT: case ND_LOGAND: case ND_LOGOR:
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        zo_truth(c, n, want);
        return;
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD:
    case ND_BITAND: case ND_BITOR: case ND_BITXOR: case ND_SHL: case ND_SHR:
        if ((ts == 1) && (want > 1)) {
            zo_bin(c, n, 1);
            zo_fit(c, 1, want, u);
        } else {
            zo_bin(c, n, want);
        }
        return;
    default:
        tz80_err(c->diag, n->line, "Z80: unsupported expression node %d", (int)n->kind);
        return;
    }
}

// ---- 文 ----
static bool zo_enter(tz80_ctx_t *c, bool sw, int brk, int cont) {
    if (c->loop_depth >= 64) {
        tz80_err(c->diag, 0, "Z80: too deeply nested loops");
        return false;
    }
    const int d = c->loop_depth++;
    c->frame_switch[d] = sw;
    c->zbrk[d] = brk;
    c->zcont[d] = cont;
    return true;
}

static void zo_switch(tz80_ctx_t *c, const sgcc_node_t *n) {
    const int end = zo_label(c);
    const bool isint = sgcc_is_int(n->cond->ty);
    const bool by = (isint && sgcc_fits8(n->cond));
    const int w = (by ? 1 : ((isint && (n->cond->ty->size == 4)) ? 4 : 2));
    int nc = 0;
    for (const sgcc_node_t *k = n->case_next; k != NULL; k = k->case_next) {
        if ((w != 1) || (((uint32_t)k->ival & 0xFFFFu) <= 255u)) nc++;
    }
    zo_val(c, n->cond, w);
    const int def = ((n->default_case != NULL) ? zo_key(c, NULL, n->default_case) : end);
    if ((w < 4) && (nc >= ((w == 1) ? 6 : 4)) && (nc <= 255)) { // 表を引く
        zo_rt(c, ((w == 1) ? ZR_SW8 : ZR_SW16));
        z1(c, (uint32_t)nc);
        for (const sgcc_node_t *k = n->case_next; k != NULL; k = k->case_next) {
            const uint32_t v = (uint32_t)k->ival;
            if ((w == 1) && ((v & 0xFFFFu) > 255u)) continue;
            z1(c, v);
            if (w == 2) z1(c, (v >> 8));
            zo_item(c, 2, -1, zo_key(c, NULL, k));
        }
        zo_item(c, 2, -1, def);
        c->zdead_at = c->img.len;
    } else {
        uint32_t now = 0;
        for (const sgcc_node_t *k = n->case_next; k != NULL; k = k->case_next) {
            const uint32_t v = (uint32_t)k->ival;
            const int l = zo_key(c, NULL, k);
            if (w == 1) {
                if ((v & 0xFFFFu) > 255u) continue;
                if (v == 0) z1(c, 0xB7u);
                else z2(c, 0xFEu, v);
                zo_jc(c, ZC_Z, l);
            } else if (w == 2) { // 引きながら 0 と比べる
                zo_addhl(c, (int32_t)(now - v));
                now = v;
                z1(c, 0x7Cu);
                z1(c, 0xB5u);
                zo_jc(c, ZC_Z, l);
            } else {
                static const uint8_t k_get[4] = {0x7D, 0x7C, 0x7B, 0x7A};
                const int next = zo_label(c);
                for (int i = 0; i < 4; i++) {
                    z1(c, k_get[i]);
                    z2(c, 0xFEu, (v >> (i * 8)));
                    zo_jc(c, ((i < 3) ? ZC_NZ : ZC_Z), ((i < 3) ? next : l));
                }
                zo_here(c, next);
            }
        }
        zo_jp(c, def);
    }
    if (!zo_enter(c, true, end, 0)) return;
    zo_stmt(c, n->then_br);
    c->loop_depth--;
    zo_here(c, end);
}

static void zo_loop(tz80_ctx_t *c, const sgcc_node_t *n) {
    const int top = zo_label(c);
    const int next = zo_label(c);
    const int test = zo_label(c);
    const int end = zo_label(c);
    if (n->init != NULL) zo_stmt(c, n->init);
    if ((n->kind != ND_DO) && (n->cond != NULL)) zo_jp(c, test);
    zo_here(c, top);
    if (!zo_enter(c, false, end, ((n->kind == ND_FOR) ? next : test))) return;
    zo_stmt(c, n->then_br);
    c->loop_depth--;
    zo_here(c, next);
    if (n->inc != NULL) zo_void(c, n->inc);
    zo_here(c, test);
    if (n->cond != NULL) zo_br(c, n->cond, true, top);
    else zo_jp(c, top);
    zo_here(c, end);
}

static void zo_ret(tz80_ctx_t *c) { // RET。直前が CALL なら JP にする
    if (zo_dead(c)) return;
    if ((c->zcall_at != 0) && (c->zcall_at == c->img.len)) c->img.data[c->img.len - 3u] = 0xC3u;
    else z1(c, 0xC9u);
    c->zdead_at = c->img.len;
}

static void zo_stmt(tz80_ctx_t *c, const sgcc_node_t *n) {
    if ((n == NULL) || c->diag->has_error) return;
    switch (n->kind) {
    case ND_BLOCK:
        for (const sgcc_node_t *s = n->body; s != NULL; s = s->next) zo_stmt(c, s);
        return;
    case ND_EXPR_STMT:
        zo_void(c, n->lhs);
        return;
    case ND_RETURN:
        if (n->lhs != NULL) {
            if (sgcc_is_int(c->cur_ret_ty)) zo_to(c, n->lhs, c->cur_ret_ty);
            else zo_void(c, n->lhs);
        }
        if (c->zbare) zo_ret(c);
        else zo_jp(c, 0);
        return;
    case ND_BREAK:
        if (c->loop_depth <= 0) {
            tz80_err(c->diag, n->line, "Z80: break outside loop");
            return;
        }
        zo_jp(c, c->zbrk[c->loop_depth - 1]);
        return;
    case ND_CONTINUE: {
        int d = (c->loop_depth - 1);
        while ((d >= 0) && c->frame_switch[d]) d--;
        if (d < 0) {
            tz80_err(c->diag, n->line, "Z80: continue outside loop");
            return;
        }
        zo_jp(c, c->zcont[d]);
        return;
    }
    case ND_LABEL:
        if (n->label_name != NULL) zo_here(c, zo_key(c, n->label_name, NULL));
        zo_stmt(c, n->lhs);
        return;
    case ND_GOTO:
        if (n->label_name != NULL) zo_jp(c, zo_key(c, n->label_name, NULL));
        return;
    case ND_IF: {
        const int other = zo_label(c);
        zo_br(c, n->cond, false, other);
        zo_stmt(c, n->then_br);
        if (n->else_br != NULL) {
            const int end = zo_label(c);
            zo_jp(c, end);
            zo_here(c, other);
            zo_stmt(c, n->else_br);
            zo_here(c, end);
        } else {
            zo_here(c, other);
        }
        return;
    }
    case ND_WHILE: case ND_DO: case ND_FOR:
        zo_loop(c, n);
        return;
    case ND_SWITCH:
        zo_switch(c, n);
        return;
    case ND_CASE: case ND_DEFAULT:
        zo_here(c, zo_key(c, NULL, n));
        zo_stmt(c, n->lhs);
        return;
    default:
        tz80_err(c->diag, n->line, "Z80: unsupported statement node %d", (int)n->kind);
        return;
    }
}

// ---- 飛び先を埋め、届くものを JR に ----
static int zo_before(const tz80_ctx_t *c, uint32_t at) { // at より前にある飛び越しの数
    int lo = 0;
    int hi = c->n_zoj;
    while (lo < hi) {
        const int m = ((lo + hi) / 2);
        if (c->zoj[m].at < at) lo = (m + 1);
        else hi = m;
    }
    return lo;
}

static void zo_relax(tz80_ctx_t *c, uint32_t start, int fx0, const char *fname) {
    const int n = c->n_zoj;
    if (n == 0) return;
    uint32_t *cut = (uint32_t *)calloc(((size_t)n + 1u), sizeof(uint32_t));
    const uint32_t len = (c->img.len - start);
    uint8_t *old = (uint8_t *)malloc((len != 0) ? len : 1u);
    if ((cut == NULL) || (old == NULL)) {
        free(cut);
        free(old);
        tz80_err(c->diag, 0, "Z80: out of memory");
        return;
    }
    memcpy(old, &c->img.data[start], len);
    for (int i = 0; i < n; i++) {
        zo_j_t *j = &c->zoj[i];
        j->to = c->zol[j->label];
        if (j->to == 0xFFFFFFFFu) {
            tz80_err(c->diag, 0, "Z80: undefined label in '%s'", fname);
            j->to = start;
        }
        j->now = ((j->kind == 2) ? 2 : 3);
        j->cc = (uint8_t)((j->kind == 1) ? ((old[j->at - start] >> 3) & 3u) : 0u);
    }
    for (int i = 0; (i + 1) < n; i++) { // JP cc,次の次 / JP x は、逆の条件の JP x に
        zo_j_t *j = &c->zoj[i];
        zo_j_t *k = &c->zoj[i + 1];
        if ((j->kind != 1) || (k->kind != 0) || (k->at != (j->at + 3u)) ||
            (j->to != (k->at + 3u))) continue;
        bool hit = false;
        for (int l = 0; (l < c->n_zol) && (!hit); l++) hit = (c->zol[l] == k->at);
        if (hit) continue;
        j->cc ^= 1u;
        j->to = k->to;
        k->now = 0;
        k->kind = 3; // 消した
    }
    for (int i = 0; i < n; i++) { // 飛び先がまた無条件の飛び越しなら、その先へ
        for (int k = 0; k < 8; k++) {
            const int m = zo_before(c, c->zoj[i].to);
            if ((m >= n) || (c->zoj[m].at != c->zoj[i].to) || (c->zoj[m].kind != 0) ||
                (m == i)) break;
            c->zoj[i].to = c->zoj[m].to;
        }
        zo_j_t *j = &c->zoj[i];
        const uint32_t t = (j->to - start);
        if ((j->kind < 2) && (t < len) && (old[t] == 0xC9u)) { // 飛び先が RET
            const int m = zo_before(c, j->to);
            if ((m >= n) || (c->zoj[m].at != j->to)) {
                j->now = 1;
                j->ret = true;
            }
        }
    }
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < n; i++) {
            cut[i + 1] = (cut[i] + ((c->zoj[i].kind == 2) ? 2u : 3u) - c->zoj[i].now);
        }
        for (int i = 0; i < n; i++) {
            zo_j_t *j = &c->zoj[i];
            if (j->kind >= 2) continue;
            const uint32_t at = (j->at - cut[i]);
            const uint32_t to = (j->to - cut[zo_before(c, j->to)]);
            const int32_t d = ((int32_t)to - (int32_t)(at + 2u));
            int want = j->now;
            if ((to == (at + j->now)) && (j->now != 0)) want = 0;
            else if ((want == 3) && (d >= -126) && (d <= 126)) want = 2;
            if (want < j->now) { // 間は縮むだけ
                j->now = (uint8_t)want;
                again = true;
            }
        }
    }
    c->img.len = start;
    uint32_t from = start;
    for (int i = 0; i <= n; i++) {
        const uint32_t stop = ((i < n) ? c->zoj[i].at : (start + len));
        for (uint32_t k = from; k < stop; k++) b8(&c->img, old[k - start]);
        if (i == n) break;
        const zo_j_t *j = &c->zoj[i];
        from = (stop + ((j->kind == 2) ? 2u : 3u));
        const uint32_t to = (j->to - cut[zo_before(c, j->to)]);
        if (j->now == 0) continue;
        if (j->now == 1) {
            z1(c, ((j->kind == 1) ? (0xC0u | ((uint32_t)j->cc << 3)) : 0xC9u));
        } else if ((j->now == 2) && (j->kind < 2)) {
            z1(c, ((j->kind == 1) ? (0x20u | ((uint32_t)j->cc << 3)) : 0x18u));
            z1(c, (uint32_t)((int32_t)to - (int32_t)(c->img.len + 1u)));
        } else {
            if (j->kind < 2) {
                z1(c, ((j->kind == 1) ? (0xC2u | ((uint32_t)j->cc << 3)) : 0xC3u));
            }
            const uint32_t off = c->img.len;
            z1(c, 0);
            z1(c, 0);
            fix_add(c, FIX_ABS16, off, fname, (int32_t)(to - start));
            fix_at(c, c->n_fixes - 1)->line = -1; // 下で動かさない印
        }
    }
    for (int i = fx0; i < c->n_fixes; i++) {
        fix_t *f = fix_at(c, i);
        if (f->line < 0) {
            f->line = 0;
            continue;
        }
        const uint32_t d = cut[zo_before(c, f->off)];
        f->off -= d;
        f->chunk_off -= d;
    }
    free(cut);
    free(old);
}

// ---- 関数 ----
// 局所変数の置き場所を決める（全部の関数で先に済ませる。呼ぶ側が相手の置き場を知るため）
static bool zo_frame(tz80_ctx_t *c, int idx) {
    sgcc_sfn_t *f = &c->plan->f[idx];
    sgcc_obj_t *pl[16];
    zo_name_t *z = &c->zname[idx];
    int np = 0;
    int off = 0;
    snprintf(z->frame, sizeof(z->frame), ".F%d", idx);
    snprintf(z->label, sizeof(z->label), ".zf%d", idx);
    z->fast = ((f->abi && f->fast) ? z->label : f->fn->name);
    if (f->old) return true;
    for (sgcc_obj_t *p = f->fn->params; p != NULL; p = p->next) {
        if (np >= 16) {
            tz80_err(c->diag, 0, "Z80: function '%s' has too many parameters (max 16)",
                     f->fn->name);
            return false;
        }
        pl[np++] = p;
    }
    for (int i = (np - 1); i >= 0; i--) {
        const int sz = param_size(c, pl[i]->ty, 0);
        if (sz <= 0) return false;
        pl[i]->offset = off;
        off += sz;
    }
    z->args = off;
    if (f->rec) {
        z->fp = off;
        off += 2;
    }
    if (f->rec || ((f->fn->ty != NULL) && f->fn->ty->is_variadic)) {
        z->va = off;
        off += 2;
    }
    for (sgcc_obj_t *v = f->fn->locals; v != NULL; v = v->next) {
        bool par = false;
        for (int i = 0; i < np; i++) par = (par || (pl[i] == v));
        if (par || ((v->cg_uses == 0) && (!v->cg_taken))) continue;
        const int sz = alloc_type_size(c, v->ty, 0);
        if (sz <= 0) return false;
        // 自分へ戻ってくる関数で、番地を使われるものはスタックの上に置く
        if (f->rec && (v->cg_taken || (!sgcc_is_int(v->ty)))) {
            v->cg_skip = true;
            v->offset = z->extra;
            z->extra += sz;
        } else {
            v->offset = off;
            off += sz;
        }
        if ((off > 60000) || (z->extra > 60000)) {
            tz80_err(c->diag, 0, "Z80: function '%s' frame is too large", f->fn->name);
            return false;
        }
    }
    f->size = off;
    for (int i = 0; f->rec && (i < np); i++) { // 番地を使われる引数は、積まれた場所をそのまま
        if (!pl[i]->cg_taken) continue;
        pl[i]->cg_skip = true;
        pl[i]->offset += (z->extra + off);
    }
    return true;
}

static void zo_res(tz80_ctx_t *c, int size) { // 結果を作業場へ
    const zo_op_t o = {2, 2, (int32_t)Z80_ZP_ADDR(ZP_RES), NULL};
    if ((size != 0) && (!zo_dead(c))) zo_st(c, o, size);
}

static void zo_function(tz80_ctx_t *c, int idx) {
    sgcc_sfn_t *f = &c->plan->f[idx];
    sgcc_obj_t *fn = f->fn;
    const zo_name_t *z = &c->zname[idx];
    const int rs = ((sgcc_is_int((fn->ty != NULL) ? fn->ty->ret_ty : NULL))
                        ? fn->ty->ret_ty->size : 0);
    const bool both = (f->abi && f->fast);
    const bool thunk = (both && ((z->args != 0) || (rs != 0)));
    const zo_op_t slot = {2, 2, 0, z->frame};
    const sgcc_obj_t *a0 = fn->params; // params は逆順なので、最後が 1 つ目
    while ((a0 != NULL) && (a0->next != NULL)) a0 = a0->next;
    c->n_zol = 0;
    c->n_zoj = 0;
    c->n_zok = 0;
    c->loop_depth = 0;
    c->zhl_at = 0;
    c->zaz_at = 0;
    c->zdead_at = 0;
    c->zcall_at = 0;
    c->cur_fn = fn;
    c->cur_ret_ty = ((fn->ty != NULL) ? fn->ty->ret_ty : NULL);
    c->zfsym = z->frame;
    c->zfp_off = z->fp;
    c->zva_off = z->va;
    fn->sym_addr = c->img.len;
    sym_define(c, fn->name, c->img.len);
    const int a0s = ((a0 != NULL) ? param_size(c, a0->ty, 0) : 0);
    const int ent = ((a0s == 0) ? 0 : ((a0s == 4) ? 7 : 3)); // 1 つ目をしまう命令の長さ
    if (thunk) {
        if (z->args != 0) {
            zo_rt(c, ZR_ARGS);
            zo_at16(c, slot, 0);
            z1(c, (uint32_t)z->args);
        }
        zs(c, ((rs != 0) ? 0xCDu : 0xC3u), z->fast, ent);
        if (rs != 0) {
            zo_res(c, rs);
            z1(c, 0xC9u);
        }
    }
    if (both) sym_define(c, z->label, c->img.len);
    const uint32_t start = c->img.len;
    const int fx0 = c->n_fixes;
    (void)zo_label(c); // 0 番は出口
    c->zbare = (thunk || (rs == 0) || (!f->abi));
    if (f->rec) {
        c->zbare = false;
        zo_rt(c, ZR_ENTER);
        zo_at16(c, slot, 0);
        z1(c, (uint32_t)f->size); z1(c, ((uint32_t)f->size >> 8));
        z1(c, (uint32_t)z->extra); z1(c, ((uint32_t)z->extra >> 8));
        z1(c, (uint32_t)z->args);
    } else if (f->abi && (!thunk)) {
        if (z->args != 0) {
            zo_rt(c, ZR_ARGS);
            zo_at16(c, slot, 0);
            z1(c, (uint32_t)z->args);
        }
        if ((fn->ty != NULL) && fn->ty->is_variadic) {
            zo_op_t va = slot;
            va.v = z->va;
            zo_st(c, va, 2);
        }
    } else if (a0s != 0) {
        zo_st(c, slot, a0s);
        if (a0s == 4) c->zhl_at = 0;
    }
    if (thunk) c->zhl_at = 0; // 途中から入ってくる
    c->zcall_at = 0;
    zo_stmt(c, fn->body);
    if (c->zbare) {
        zo_ret(c);
    } else {
        zo_here(c, 0);
        zo_res(c, rs);
        if (f->rec) {
            zs(c, 0x21u, fn->name, 3);
            zo_rt(c, ZR_LEAVE);
        }
        c->zdead_at = 0;
        zo_ret(c);
    }
    if (!c->diag->has_error) zo_relax(c, start, fx0, (both ? z->label : fn->name));
}

// ---- 補助ルーチンと置き場 ----
static void zo_emit_rt(tz80_ctx_t *c) {
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < ZR_N; i++) {
            if (((c->zneed[i >> 5] >> (i & 31)) & 1u) == 0) continue;
            for (int k = 0; k < 3; k++) {
                const int d = k_zo_rt[i].dep[k];
                if ((d == ZR_N) || (((c->zneed[d >> 5] >> (d & 31)) & 1u) != 0)) continue;
                c->zneed[d >> 5] |= (1u << (d & 31));
                again = true;
            }
        }
    }
    for (int i = 0; (i < ZR_N) && (!c->diag->has_error); i++) {
        if (((c->zneed[i >> 5] >> (i & 31)) & 1u) == 0) continue;
        const char *t = k_zo_rt[i].text;
        const char *at = strchr(t, '@');
        sym_define(c, k_zo_rt[i].name, c->img.len);
        if (at != NULL) { // __z80_scmp32 が途中から入る
            char head[128];
            snprintf(head, sizeof(head), "%.*s", (int)(at - t), t);
            emit_inline_asm_z80(c, head, 0);
            sym_define(c, "__z80_cmp32x", c->img.len);
            t = (at + 2);
        }
        emit_inline_asm_z80(c, t, 0);
    }
    if (c->n_zk > 0) {
        sym_define(c, ".zk", c->img.len);
        for (int i = 0; i < c->n_zk; i++) {
            for (int k = 0; k < 4; k++) z1(c, (c->zk[i] >> (k * 8)));
        }
    }
}

static void zo_emit_bss(tz80_ctx_t *c) {
    const int ch = chunk_begin(c, ".bss", "__z80_frames", 1, c->img.len);
    const uint32_t base = c->img.len;
    const int total = sgcc_plan_layout(c->plan);
    for (int i = 0; i < c->plan->n; i++) {
        if (!c->plan->f[i].old) {
            sym_define(c, c->zname[i].frame, (base + (uint32_t)c->plan->f[i].base));
        }
    }
    // 1 バイトの引数を 2 バイトで書くことがあるので、1 バイト余分に取る
    for (int i = 0; i <= total; i++) b8(&c->img, 0);
    chunk_end(c, ch);
}

static bool zo_begin(tz80_ctx_t *c, const char *const *names, int n, const char *entry) {
    c->plan = sgcc_plan_new(c->unit, names, n, c->object_mode, entry);
    c->zname = (zo_name_t *)calloc(((size_t)n + 1u), sizeof(*c->zname));
    if ((c->plan == NULL) || (c->zname == NULL)) {
        tz80_err(c->diag, 0, "Z80: out of memory");
        return false;
    }
    for (int i = 0; i < c->plan->n; i++) {
        if (!zo_frame(c, i)) return false;
    }
    return true;
}

static void zo_free(tz80_ctx_t *c) {
    sgcc_plan_free(c->plan);
    free(c->zname);
    free(c->zol);
    free(c->zoj);
    free(c->zok);
    free(c->zk);
}
