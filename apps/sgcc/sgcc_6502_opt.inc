// sgcc_6502_opt.inc — 6502 / 65C02 の -O1 / -Os の生成（MIT License、2026-12-19）
// target_6502.c から取り込む。
//
//   Z80 の版（sgcc_z80_opt.inc）と同じ考え方。違うのは値の置き場:
//   - 1 バイト = A、2 バイト = A（下）と X（上）、4 バイト = ゼロページの RES。
//   - 局所変数は決まった番地（sgcc_plan.inc）なので、読み書きは絶対番地の命令で済む。
//   - 名前の分かっている関数へは、引数を相手の置き場へ直に入れ、1 つ目はレジスタで渡す。
//   - 小さい配列の添字は Y に入れて 1 命令で読む。
//   - 長い並びは補助ルーチン（__t6502_*。k_so_rt の表）にまとめる。
//   ゼロページ: PTR 4・RES 6〜9・OP 10〜13・TMP 14〜21 は補助ルーチンの作業場、
//   VAL 22〜23 は書き込む値、28〜39 は式の途中の値（呼び出しをまたがない）。

enum { // 補助ルーチン。並びは k_so_rt と同じ
    SR_SEXT, SR_EXT0, SR_EXTS, SR_LD32, SR_LD32Y, SR_ST32, SR_ST32Y, SR_LD16, SR_LD16Y,
    SR_LD8, SR_LD8Y, SR_ST16, SR_ST16Y, SR_ST16P,
    SR_ADD32, SR_SUB32, SR_AND32, SR_OR32, SR_XOR32, SR_NEG32, SR_NOT32, SR_INC32,
    SR_INCM32, SR_INCM16, SR_TST32, SR_TSTR, SR_CMP32, SR_UCMP32, SR_SCMP32,
    SR_PUSH32, SR_POP32, SR_POPR32, SR_XCH32, SR_LDOP, SR_MUL32,
    SR_UDIV32, SR_UMOD32, SR_SDIV32, SR_SMOD32, SR_UDM32, SR_SPREP32, SR_MOVT,
    SR_SHL32, SR_SHR32, SR_SAR32, SR_MULK, SR_MUL16, SR_UDIV16, SR_UMOD16, SR_SDIV16,
    SR_SMOD16, SR_UDM16, SR_SPREP16, SR_NEG16, SR_NOT16, SR_SHL1, SR_SHL16, SR_SHR16, SR_SAR16,
    SR_POPOP, SR_POPVAL, SR_PUSHA, SR_PUSHAX, SR_PUSHR, SR_DROP, SR_ARGS, SR_ENTER, SR_LEAVE,
    SR_MOVE, SR_JPAX, SR_SW8, SR_SW16, SR_TEQ, SR_TNE, SR_TMI, SR_TPL,
    SR_PUTCHAR, SR_PUTS, SR_STRLEN, SR_STRCMP, SR_STRCPY, SR_COPYN, SR_MEMCPY, SR_MEMSET,
    SR_MEMCMP, SR_BDOS, SR_COPY8, SR_COPYY,
    SR_N
};

typedef struct {
    const char *name;
    const char *text;
    uint8_t dep[4]; // 一緒に要るもの（SR_N なら無し）。次の項へ流れ込むものもここに書く
} so_rt_t;
#define SO_NONE {SR_N, SR_N, SR_N, SR_N}
#define SO_ONE(a) {(a), SR_N, SR_N, SR_N}

static const so_rt_t k_so_rt[SR_N] = {
    [SR_SEXT] = {"__t6502_sext", "ldx #0\ncmp #128\nbcc _n\ndex\n_n:\nrts", SO_NONE},
    [SR_EXT0] = {"__t6502_ext0", "sta 6\nstx 7\nldy #0\nsty 8\nsty 9\nrts", SO_NONE},
    [SR_EXTS] = {"__t6502_exts",
        "sta 6\nstx 7\nldy #0\ncpx #128\nbcc _n\ndey\n_n:\nsty 8\nsty 9\nrts", SO_NONE},
    // 番地は AX。Y の付く版は、番地に Y を足した所から
    [SR_LD32] = {"__t6502_ld32", "ldy #0", SO_ONE(SR_LD32Y)},
    [SR_LD32Y] = {"__t6502_ld32y",
        "sta 4\nstx 5\nlda (4),y\nsta 6\niny\nlda (4),y\nsta 7\niny\nlda (4),y\nsta 8\niny\n"
        "lda (4),y\nsta 9\nrts", SO_NONE},
    [SR_ST32] = {"__t6502_st32", "ldy #0", SO_ONE(SR_ST32Y)},
    [SR_ST32Y] = {"__t6502_st32y",
        "sta 4\nstx 5\nlda 6\nsta (4),y\niny\nlda 7\nsta (4),y\niny\nlda 8\nsta (4),y\niny\n"
        "lda 9\nsta (4),y\nrts", SO_NONE},
    [SR_LD16] = {"__t6502_ld16", "ldy #0", SO_ONE(SR_LD16Y)},
    [SR_LD16Y] = {"__t6502_ld16y",
        "sta 4\nstx 5\niny\nlda (4),y\ntax\ndey\nlda (4),y\nrts", SO_NONE},
    [SR_LD8] = {"__t6502_ld8", "ldy #0", SO_ONE(SR_LD8Y)},
    [SR_LD8Y] = {"__t6502_ld8y", "sta 4\nstx 5\nlda (4),y\nrts", SO_NONE},
    // 値は VAL。__t6502_st16p は値が AX、番地が PTR
    [SR_ST16] = {"__t6502_st16", "ldy #0", SO_ONE(SR_ST16Y)},
    [SR_ST16Y] = {"__t6502_st16y", "sta 4\nstx 5\nlda 22\nldx 23", SO_ONE(SR_ST16P)},
    [SR_ST16P] = {"__t6502_st16p", "sta (4),y\npha\niny\ntxa\nsta (4),y\npla\nrts", SO_NONE},
    // RES = RES op (AX)
    [SR_ADD32] = {"__t6502_add32",
        "sta 4\nstx 5\nldy #0\nclc\nlda 6\nadc (4),y\nsta 6\niny\nlda 7\nadc (4),y\nsta 7\niny\n"
        "lda 8\nadc (4),y\nsta 8\niny\nlda 9\nadc (4),y\nsta 9\nrts", SO_NONE},
    [SR_SUB32] = {"__t6502_sub32",
        "sta 4\nstx 5\nldy #0\nsec\nlda 6\nsbc (4),y\nsta 6\niny\nlda 7\nsbc (4),y\nsta 7\niny\n"
        "lda 8\nsbc (4),y\nsta 8\niny\nlda 9\nsbc (4),y\nsta 9\nrts", SO_NONE},
    [SR_AND32] = {"__t6502_and32",
        "sta 4\nstx 5\nldy #0\nlda 6\nand (4),y\nsta 6\niny\nlda 7\nand (4),y\nsta 7\niny\n"
        "lda 8\nand (4),y\nsta 8\niny\nlda 9\nand (4),y\nsta 9\nrts", SO_NONE},
    [SR_OR32] = {"__t6502_or32",
        "sta 4\nstx 5\nldy #0\nlda 6\nora (4),y\nsta 6\niny\nlda 7\nora (4),y\nsta 7\niny\n"
        "lda 8\nora (4),y\nsta 8\niny\nlda 9\nora (4),y\nsta 9\nrts", SO_NONE},
    [SR_XOR32] = {"__t6502_xor32",
        "sta 4\nstx 5\nldy #0\nlda 6\neor (4),y\nsta 6\niny\nlda 7\neor (4),y\nsta 7\niny\n"
        "lda 8\neor (4),y\nsta 8\niny\nlda 9\neor (4),y\nsta 9\nrts", SO_NONE},
    [SR_NEG32] = {"__t6502_neg32",
        "sec\nlda #0\nsbc 6\nsta 6\nlda #0\nsbc 7\nsta 7\nlda #0\nsbc 8\nsta 8\nlda #0\nsbc 9\n"
        "sta 9\nrts", SO_NONE},
    [SR_NOT32] = {"__t6502_not32",
        "ldx #3\n_l:\nlda 6,x\neor #255\nsta 6,x\ndex\nbpl _l\nrts", SO_NONE},
    [SR_INC32] = {"__t6502_inc32",
        "inc 6\nbne _e\ninc 7\nbne _e\ninc 8\nbne _e\ninc 9\n_e:\nrts", SO_NONE},
    [SR_INCM32] = {"__t6502_incm32", // (AX) の 4 バイトに 1 を足す
        "sta 4\nstx 5\nldy #0\n_l:\nsec\nlda (4),y\nadc #0\nsta (4),y\nbcc _e\niny\ncpy #4\n"
        "bne _l\n_e:\nrts", SO_NONE},
    [SR_INCM16] = {"__t6502_incm16", // (AX + Y) の 2 バイトに 1 を足す
        "sta 4\nstx 5\nsec\nlda (4),y\nadc #0\nsta (4),y\nbcc _e\niny\nlda (4),y\nadc #0\n"
        "sta (4),y\n_e:\nrts", SO_NONE},
    [SR_TST32] = {"__t6502_tst32", // (AX) の 4 バイトが 0 なら Z
        "sta 4\nstx 5\nldy #3\nlda (4),y\ndey\nora (4),y\ndey\nora (4),y\ndey\nora (4),y\nrts",
        SO_NONE},
    [SR_TSTR] = {"__t6502_tstr", "lda 6\nora 7\nora 8\nora 9\nrts", SO_NONE},
    [SR_CMP32] = {"__t6502_cmp32", // RES と (AX) が同じなら Z（RES は残る）
        "sta 4\nstx 5\nldy #3\n_l:\nldx 6,y\ntxa\ncmp (4),y\nbne _e\ndey\nbpl _l\nlda #0\n_e:\n"
        "rts", SO_NONE},
    [SR_UCMP32] = {"__t6502_ucmp32", // RES < (AX) なら C = 0
        "sta 4\nstx 5\nldy #0\nlda 6\ncmp (4),y\niny\nlda 7\nsbc (4),y\niny\nlda 8\nsbc (4),y\n"
        "iny\nlda 9\nsbc (4),y\nrts", SO_NONE},
    [SR_SCMP32] = {"__t6502_scmp32", // 符号ありで RES < (AX) なら N
        "jsr __t6502_ucmp32\nbvc _n\neor #128\n_n:\nrts", SO_ONE(SR_UCMP32)},
    [SR_PUSH32] = {"__t6502_push32r", // RES をハードウェアスタックへ
        "pla\nsta 14\npla\nsta 15\nlda 9\npha\nlda 8\npha\nlda 7\npha\nlda 6\npha\nlda 15\npha\n"
        "lda 14\npha\nrts", SO_NONE},
    [SR_POP32] = {"__t6502_pop32", // 積んだ 4 バイトを OP へ
        "pla\nsta 14\npla\nsta 15\npla\nsta 10\npla\nsta 11\npla\nsta 12\npla\nsta 13\nlda 15\n"
        "pha\nlda 14\npha\nrts", SO_NONE},
    [SR_POPR32] = {"__t6502_popr32", // 積んだ 4 バイトを RES へ。AX と Y は残す
        "sta 16\npla\nsta 14\npla\nsta 15\npla\nsta 6\npla\nsta 7\npla\nsta 8\npla\nsta 9\n"
        "lda 15\npha\nlda 14\npha\nlda 16\nrts", SO_NONE},
    [SR_XCH32] = {"__t6502_xch32",
        "ldx #3\n_l:\nlda 6,x\nldy 10,x\nsty 6,x\nsta 10,x\ndex\nbpl _l\nrts", SO_NONE},
    [SR_LDOP] = {"__t6502_ldop", // OP = (AX)
        "sta 4\nstx 5\nldy #3\n_l:\nlda (4),y\ntax\nstx 10,y\ndey\nbpl _l\nrts", SO_NONE},
    [SR_MUL32] = {"__t6502_mul32x", // RES *= (AX)
        "jsr __t6502_ldop\nlda #0\nsta 14\nsta 15\nsta 16\nsta 17\n"
        "_l:\nlsr 13\nror 12\nror 11\nror 10\nbcc _s\nclc\nlda 14\nadc 6\nsta 14\nlda 15\nadc 7\n"
        "sta 15\nlda 16\nadc 8\nsta 16\nlda 17\nadc 9\nsta 17\n"
        "_s:\nasl 6\nrol 7\nrol 8\nrol 9\nlda 10\nora 11\nora 12\nora 13\nbne _l\n"
        "jmp __t6502_movt", {SR_LDOP, SR_MOVT, SR_N, SR_N}},
    [SR_UDIV32] = {"__t6502_udiv32x", "jsr __t6502_ldop\njmp __t6502_udm32",
        {SR_LDOP, SR_UDM32, SR_N, SR_N}},
    [SR_UMOD32] = {"__t6502_umod32x", "jsr __t6502_ldop\njsr __t6502_udm32\njmp __t6502_movt",
        {SR_LDOP, SR_UDM32, SR_MOVT, SR_N}},
    [SR_SDIV32] = {"__t6502_sdiv32x",
        "jsr __t6502_ldop\nlda 9\neor 13\npha\njsr __t6502_sprep32\njsr __t6502_udm32\npla\n"
        "bpl _e\njmp __t6502_neg32\n_e:\nrts", {SR_LDOP, SR_UDM32, SR_SPREP32, SR_N}},
    [SR_SMOD32] = {"__t6502_smod32x",
        "jsr __t6502_ldop\nlda 9\npha\njsr __t6502_sprep32\njsr __t6502_udm32\njsr __t6502_movt\npla\nbpl _e\n"
        "jmp __t6502_neg32\n_e:\nrts", {SR_LDOP, SR_UDM32, SR_SPREP32, SR_MOVT}},
    [SR_UDM32] = {"__t6502_udm32", // RES / OP。商 = RES、余り = TMP
        "lda #0\nsta 14\nsta 15\nsta 16\nsta 17\nldy #32\n"
        "_l:\nasl 6\nrol 7\nrol 8\nrol 9\nrol 14\nrol 15\nrol 16\nrol 17\nlda #0\nrol a\nsta 21\n"
        "sec\nlda 14\nsbc 10\nsta 18\nlda 15\nsbc 11\nsta 19\nlda 16\nsbc 12\nsta 20\nlda 17\n"
        "sbc 13\ntax\nlda 21\nsbc #0\nbcc _n\nstx 17\nlda 20\nsta 16\nlda 19\nsta 15\nlda 18\n"
        "sta 14\ninc 6\n_n:\ndey\nbne _l\nrts", SO_NONE},
    [SR_SPREP32] = {"__t6502_sprep32", // RES と OP の大きさ
        "lda 9\nbpl _a\njsr __t6502_neg32\n_a:\nlda 13\nbpl _e\nsec\nlda #0\nsbc 10\nsta 10\n"
        "lda #0\nsbc 11\nsta 11\nlda #0\nsbc 12\nsta 12\nlda #0\nsbc 13\nsta 13\n_e:\nrts",
        SO_ONE(SR_NEG32)},
    [SR_MOVT] = {"__t6502_movt", "ldx #3\n_l:\nlda 14,x\nsta 6,x\ndex\nbpl _l\nrts", SO_NONE},
    // 回数は Y
    [SR_SHL32] = {"__t6502_shl32x",
        "_b:\ncpy #8\nbcc _r\nlda 8\nsta 9\nlda 7\nsta 8\nlda 6\nsta 7\nlda #0\nsta 6\ntya\n"
        "sbc #8\ntay\nbcs _b\n_r:\ntya\nbeq _e\n_l:\nasl 6\nrol 7\nrol 8\nrol 9\ndey\nbne _l\n"
        "_e:\nrts", SO_NONE},
    [SR_SHR32] = {"__t6502_shr32x",
        "_b:\ncpy #8\nbcc _r\nlda 7\nsta 6\nlda 8\nsta 7\nlda 9\nsta 8\nlda #0\nsta 9\ntya\n"
        "sbc #8\ntay\nbcs _b\n_r:\ntya\nbeq _e\n_l:\nlsr 9\nror 8\nror 7\nror 6\ndey\nbne _l\n"
        "_e:\nrts", SO_NONE},
    [SR_SAR32] = {"__t6502_sar32x",
        "tya\nbeq _e\nldx 9\n_l:\ncpx #128\nror 9\nror 8\nror 7\nror 6\ndey\nbne _l\n_e:\nrts",
        SO_NONE},
    [SR_MULK] = {"__t6502_mulk", "sta 10\nstx 11\ntya\nldx #0", SO_ONE(SR_MUL16)}, // AX * Y
    [SR_MUL16] = {"__t6502_mul16x", // OP * AX
        "sta 12\nstx 13\nldy #0\nsty 14\nsty 15\n_l:\nlsr 13\nror 12\nbcc _s\nclc\nlda 14\n"
        "adc 10\nsta 14\nlda 15\nadc 11\nsta 15\n_s:\nasl 10\nrol 11\nlda 12\nora 13\nbne _l\n"
        "lda 14\nldx 15\nrts", SO_NONE},
    [SR_UDIV16] = {"__t6502_udiv16x", "jsr __t6502_udm16\nlda 10\nldx 11\nrts", SO_ONE(SR_UDM16)},
    [SR_UMOD16] = {"__t6502_umod16x", "jsr __t6502_udm16\nlda 14\nldx 15\nrts", SO_ONE(SR_UDM16)},
    [SR_SDIV16] = {"__t6502_sdiv16x",
        "sta 12\nstx 13\ntxa\neor 11\npha\njsr __t6502_sprep16\njsr __t6502_udm16\npla\nbpl _p\n"
        "lda 10\nldx 11\njmp __t6502_neg16\n_p:\nlda 10\nldx 11\nrts",
        {SR_SPREP16, SR_UDM16, SR_NEG16, SR_N}},
    [SR_SMOD16] = {"__t6502_smod16x",
        "sta 12\nstx 13\nlda 11\npha\njsr __t6502_sprep16\njsr __t6502_udm16\npla\nbpl _p\n"
        "lda 14\nldx 15\njmp __t6502_neg16\n_p:\nlda 14\nldx 15\nrts",
        {SR_SPREP16, SR_UDM16, SR_NEG16, SR_N}},
    [SR_UDM16] = {"__t6502_udm16", // OP / AX。商 = OP、余り = TMP
        "sta 12\nstx 13\nlda #0\nsta 14\nsta 15\nldy #16\n_l:\nasl 10\nrol 11\nrol 14\nrol 15\n"
        "bcs _f\nlda 14\ncmp 12\nlda 15\nsbc 13\nbcc _n\n_f:\nlda 14\nsbc 12\nsta 14\nlda 15\n"
        "sbc 13\nsta 15\ninc 10\n_n:\ndey\nbne _l\nrts", SO_NONE},
    [SR_SPREP16] = {"__t6502_sprep16", // OP の大きさと、AX = 12・13 の大きさ
        "lda 11\nbpl _a\nsec\nlda #0\nsbc 10\nsta 10\nlda #0\nsbc 11\nsta 11\n_a:\nlda 12\n"
        "ldx 13\nbpl _e\njmp __t6502_neg16\n_e:\nrts", SO_ONE(SR_NEG16)},
    [SR_NEG16] = {"__t6502_neg16",
        "eor #255\nclc\nadc #1\ntay\ntxa\neor #255\nadc #0\ntax\ntya\nrts", SO_NONE},
    [SR_NOT16] = {"__t6502_not16", "eor #255\ntay\ntxa\neor #255\ntax\ntya\nrts", SO_NONE},
    [SR_SHL1] = {"__t6502_shl1", "stx 14\nasl a\nrol 14\nldx 14\nrts", SO_NONE},
    [SR_SHL16] = {"__t6502_shl16x",
        "stx 14\ncpy #0\nbeq _e\n_l:\nasl a\nrol 14\ndey\nbne _l\n_e:\nldx 14\nrts", SO_NONE},
    [SR_SHR16] = {"__t6502_shr16x",
        "stx 14\ncpy #0\nbeq _e\n_l:\nlsr 14\nror a\ndey\nbne _l\n_e:\nldx 14\nrts", SO_NONE},
    [SR_SAR16] = {"__t6502_sar16x",
        "stx 14\ncpy #0\nbeq _e\n_l:\ncpx #128\nror 14\nror a\ndey\nbne _l\n_e:\nldx 14\nrts",
        SO_NONE},
    [SR_POPOP] = {"__t6502_popop", // 積んだ 2 バイトを OP へ。AX は残す
        "sta 14\npla\nsta 16\npla\nsta 17\npla\nsta 11\npla\nsta 10\nlda 17\npha\nlda 16\npha\n"
        "lda 14\nrts", SO_NONE},
    [SR_POPVAL] = {"__t6502_popval",
        "sta 14\npla\nsta 16\npla\nsta 17\npla\nsta 23\npla\nsta 22\nlda 17\npha\nlda 16\npha\n"
        "lda 14\nrts", SO_NONE},
    // 引数をソフトウェアスタックに積む
    [SR_PUSHA] = {"__t6502_pusha",
        "ldy 0\nbne _n\ndec 1\n_n:\ndec 0\nldy #0\nsta (0),y\nrts", SO_NONE},
    [SR_PUSHAX] = {"__t6502_pushax",
        "pha\nsec\nlda 0\nsbc #2\nsta 0\nbcs _n\ndec 1\n_n:\nldy #1\ntxa\nsta (0),y\npla\ndey\n"
        "sta (0),y\nrts", SO_NONE},
    [SR_PUSHR] = {"__t6502_pushr",
        "sec\nlda 0\nsbc #4\nsta 0\nbcs _n\ndec 1\n_n:\nldy #3\n_l:\nldx 6,y\ntxa\nsta (0),y\n"
        "dey\nbpl _l\nrts", SO_NONE},
    [SR_DROP] = {"__t6502_drop", "clc\nadc 0\nsta 0\nbcc _n\ninc 1\n_n:\nrts", SO_NONE},
    [SR_ARGS] = {"__t6502_args", // 続く 3 バイト: 置き場、バイト数
        "pla\nsta 4\npla\nsta 5\nldy #1\nlda (4),y\nsta 14\niny\nlda (4),y\nsta 15\niny\n"
        "lda (4),y\ntay\n_l:\ndey\nlda (0),y\nsta (14),y\ntya\nbne _l\nclc\nlda 4\nadc #3\ntax\n"
        "lda 5\nadc #0\npha\ntxa\npha\nrts", SO_NONE},
    // 自分へ戻ってくる関数の入り口。続く 7 バイト: 置き場、その大きさ、ほかに要る
    // 大きさ、引数のバイト数（Z80 の __z80_enter と同じ）
    [SR_ENTER] = {"__t6502_enter",
        "pla\nsta 4\npla\nsta 5\nldy #7\n_r:\nlda (4),y\ntax\nstx 13,y\ndey\nbne _r\n"
        "lda 0\nsta 22\nsec\nsbc 16\nsta 0\nsta 12\nlda 1\nsta 23\nsbc 17\nsta 1\nsta 13\n"
        "lda 14\nsta 10\nlda 15\nsta 11\nlda 16\nldx 17\njsr __t6502_move\n"
        "sec\nlda 0\nsbc 18\nsta 0\nlda 1\nsbc 19\nsta 1\n"
        "lda 22\nsta 10\nlda 23\nsta 11\nlda 14\nsta 12\nlda 15\nsta 13\nlda 20\nldx #0\n"
        "jsr __t6502_move\n"
        "ldy 20\nlda 0\nsta (14),y\niny\nlda 1\nsta (14),y\niny\nclc\nlda 22\nadc 20\n"
        "sta (14),y\niny\nlda 23\nadc #0\nsta (14),y\n"
        "clc\nlda 4\nadc #7\ntax\nlda 5\nadc #0\npha\ntxa\npha\nrts", SO_ONE(SR_MOVE)},
    [SR_LEAVE] = {"__t6502_leave", // AX = __t6502_enter に渡した並び。RES は残す
        "sta 4\nstx 5\nldy #5\n_r:\nlda (4),y\ntax\nstx 14,y\ndey\nbpl _r\n"
        "clc\nlda 0\nadc 18\nsta 0\nsta 10\nlda 1\nadc 19\nsta 1\nsta 11\n"
        "lda 14\nsta 12\nlda 15\nsta 13\nlda 16\nldx 17\njsr __t6502_move\n"
        "clc\nlda 0\nadc 16\nsta 0\nlda 1\nadc 17\nsta 1\nrts", SO_ONE(SR_MOVE)},
    [SR_MOVE] = {"__t6502_move", // (OP+2) = (OP)、AX バイト
        "sta 24\nldy #0\ncpx #0\nbeq _r\n_p:\nlda (10),y\nsta (12),y\niny\nbne _p\ninc 11\n"
        "inc 13\ndex\nbne _p\n_r:\ncpy 24\nbeq _e\nlda (10),y\nsta (12),y\niny\nbne _r\n_e:\nrts",
        SO_NONE},
    [SR_JPAX] = {"__t6502_jpax", "sta 4\nstx 5\njmp (4)", SO_NONE},
    [SR_SW8] = {"__t6502_sw8", // 続く並び: 数、(値, 飛び先) の組、どれでもないときの飛び先
        "sta 14\npla\nsta 4\npla\nsta 5\nldy #1\nlda (4),y\ntax\n_l:\niny\nlda (4),y\niny\n"
        "cmp 14\nbeq _f\niny\ndex\nbne _l\niny\n_f:\nlda (4),y\nsta 14\niny\nlda (4),y\nsta 15\n"
        "jmp (14)", SO_NONE},
    [SR_SW16] = {"__t6502_sw16",
        "sta 14\nstx 15\npla\nsta 4\npla\nsta 5\nldy #1\nlda (4),y\ntax\n_l:\niny\nlda (4),y\niny\n"
        "cmp 14\nbne _n\nlda (4),y\ncmp 15\nbeq _f\n_n:\niny\niny\ndex\nbne _l\n_f:\niny\n"
        "lda (4),y\nsta 14\niny\nlda (4),y\nsta 15\njmp (14)", SO_NONE},
    // フラグから 0 / 1
    [SR_TEQ] = {"__t6502_teq", "beq _o\nlda #0\ntax\nrts\n_o:\nlda #1\nldx #0\nrts", SO_NONE},
    [SR_TNE] = {"__t6502_tne", "bne _o\nlda #0\ntax\nrts\n_o:\nlda #1\nldx #0\nrts", SO_NONE},
    [SR_TMI] = {"__t6502_tmi", "bmi _o\nlda #0\ntax\nrts\n_o:\nlda #1\nldx #0\nrts", SO_NONE},
    [SR_TPL] = {"__t6502_tpl", "bpl _o\nlda #0\ntax\nrts\n_o:\nlda #1\nldx #0\nrts", SO_NONE},
    // 組み込みの関数の、レジスタで渡す版（AX・OP・OP+2 の順）
    [SR_PUTCHAR] = {"__t6502_putchar",
        "pha\nldx #0\nldy #2\njsr __bdos\npla\nldx #0\nrts", SO_NONE},
    [SR_PUTS] = {"__t6502_puts",
        "sta 22\nstx 23\n_l:\nldy #0\nlda (22),y\nbeq _e\njsr __t6502_putchar\ninc 22\nbne _l\n"
        "inc 23\nbne _l\n_e:\nlda #13\njsr __t6502_putchar\nlda #10\njsr __t6502_putchar\nlda #0\n"
        "tax\nrts", SO_ONE(SR_PUTCHAR)},
    [SR_STRLEN] = {"__t6502_strlen",
        "sta 4\nstx 5\nldx #0\nldy #0\n_l:\nlda (4),y\nbeq _e\niny\nbne _l\ninc 5\ninx\nbne _l\n"
        "_e:\ntya\nrts", SO_NONE},
    [SR_STRCMP] = {"__t6502_strcmp",
        "sta 4\nstx 5\nldy #0\n_l:\nlda (4),y\ncmp (10),y\nbne _d\ntax\nbeq _e\niny\nbne _l\n"
        "inc 5\ninc 11\nbne _l\n_d:\nsec\nsbc (10),y\nldx #0\nbcs _e\ndex\n_e:\nrts", SO_NONE},
    [SR_STRCPY] = {"__t6502_strcpy",
        "sta 4\nstx 5\nsta 22\nstx 23\nldy #0\n_l:\nlda (10),y\nsta (4),y\nbeq _e\niny\nbne _l\n"
        "inc 5\ninc 11\nbne _l\n_e:\nlda 22\nldx 23\nrts", SO_NONE},
    [SR_COPYN] = {"__t6502_copyn", "ldy 22\nsty 10\nldy 23\nsty 11", SO_ONE(SR_MEMCPY)},
    [SR_MEMCPY] = {"__t6502_memcpyx",
        "sta 22\nstx 23\nlda 12\nldx 13\nldy 22\nsty 12\nldy 23\nsty 13\njsr __t6502_move\nlda 22\n"
        "ldx 23\nrts", SO_ONE(SR_MOVE)},
    [SR_MEMSET] = {"__t6502_memset",
        "sta 4\nstx 5\nsta 22\nstx 23\nldy #0\nlda 10\nldx 13\nbeq _r\n_p:\nsta (4),y\niny\n"
        "bne _p\ninc 5\ndex\nbne _p\n_r:\ncpy 12\nbeq _e\nsta (4),y\niny\nbne _r\n_e:\nlda 22\n"
        "ldx 23\nrts", SO_NONE},
    [SR_MEMCMP] = {"__t6502_memcmp",
        "sta 4\nstx 5\nldy #0\n_l:\nlda 12\nora 13\ntax\nbeq _e\nlda (4),y\nsec\nsbc (10),y\n"
        "bne _d\nlda 12\nbne _a\ndec 13\n_a:\ndec 12\niny\nbne _l\ninc 5\ninc 11\nbne _l\n"
        "_d:\nldx #0\nbcs _e\ndex\n_e:\nrts", SO_NONE},
    [SR_BDOS] = {"__t6502_bdosx", "tay\nlda 10\nldx 11\njsr __bdos\nldx #0\nrts", SO_NONE},
    // (AX) = (VAL)、Y + 1 バイト。番地を返す
    [SR_COPY8] = {"__t6502_copy8", "ldy #7", SO_ONE(SR_COPYY)},
    [SR_COPYY] = {"__t6502_copyy",
        "sta 4\nstx 5\n_l:\nlda (22),y\nsta (4),y\ndey\ncpy #255\nbne _l\nlda 4\nldx 5\nrts",
        SO_NONE},
};

// 演算の命令の番号（番地の付け方を足して使う）
enum { SO_ORA = 0x01, SO_AND = 0x21, SO_EOR = 0x41, SO_ADC = 0x61, SO_STA = 0x81, SO_LDA = 0xA1,
       SO_CMP = 0xC1, SO_SBC = 0xE1 };
#define SO_VAL 22
#define SO_POOL 28
#define SO_POOL_END 40

static void so_stmt(t6502_ctx_t *c, const sgcc_node_t *n);
static void so_val(t6502_ctx_t *c, const sgcc_node_t *n, int want);
static void so_void(t6502_ctx_t *c, const sgcc_node_t *n);
static void so_br(t6502_ctx_t *c, const sgcc_node_t *n, bool sense, int label);
static void so_call(t6502_ctx_t *c, const sgcc_node_t *n, int want);
static void so_truth(t6502_ctx_t *c, const sgcc_node_t *n, int want);

// ---- 1 命令ずつ ----
static void s1(t6502_ctx_t *c, uint32_t op) { b8(&c->img, (uint8_t)op); }
static void s2(t6502_ctx_t *c, uint32_t op, uint32_t b) { s1(c, op); s1(c, b); }
static void sz(t6502_ctx_t *c, uint32_t op, int zp) { // ゼロページ
    s1(c, op);
    emit_zp_operand(c, (uint8_t)zp);
}
static void so_jsr(t6502_ctx_t *c, uint32_t op, const char *sym, int off) {
    s1(c, op);
    emit_abs16(c, sym, off);
    c->zcall_at = c->img.len;
}
static void so_rt(t6502_ctx_t *c, int id) {
    c->zneed[id >> 5] |= (1u << (id & 31));
    so_jsr(c, 0x20u, k_so_rt[id].name, 0);
}
static void so_ldy(t6502_ctx_t *c, int v) { s2(c, 0xA0u, (uint32_t)v); }

// 変わらない番地・定数・決まった番地の値
typedef struct {
    uint8_t k; // 1 = 定数、2 = 番地そのもの、3 = その番地の値、4 = ゼロページ、5 = 番地 + Y
    uint8_t size; // 読めるバイト数（1 で、その先を読むと 0）
    int32_t v;
    const char *sym; // NULL なら v が番地・値
} so_op_t;

static void so_abs(t6502_ctx_t *c, const so_op_t *o, int i) {
    if (o->sym != NULL) {
        emit_abs16(c, o->sym, (o->v + i));
    } else {
        s1(c, (uint32_t)(o->v + i));
        s1(c, ((uint32_t)(o->v + i) >> 8));
    }
}

// o の i バイト目を相手にする命令。番号は 即値・ゼロページ・絶対・絶対 + Y の順に渡す
static void so_any(t6502_ctx_t *c, const uint8_t op[4], const so_op_t *o, int i) {
    if ((o->k >= 3) && (i >= o->size)) {
        s2(c, op[0], 0);
        return;
    }
    switch (o->k) {
    case 1:
        s2(c, op[0], ((uint32_t)o->v >> (i * 8)));
        return;
    case 2:
        s1(c, op[0]);
        if (i > 1) s1(c, 0);
        else if (o->sym == NULL) s1(c, ((uint32_t)o->v >> (i * 8)));
        else if (i == 0) emit_imm_lo(c, o->sym, o->v);
        else emit_imm_hi(c, o->sym, o->v);
        return;
    case 4:
        sz(c, op[1], (o->v + i));
        return;
    default:
        s1(c, ((o->k == 5) ? op[3] : op[2]));
        so_abs(c, o, i);
        return;
    }
}
static void so_by(t6502_ctx_t *c, int op, const so_op_t *o, int i) {
    const uint8_t t[4] = {(uint8_t)(op + 0x08), (uint8_t)(op + 0x04), (uint8_t)(op + 0x0C),
                          (uint8_t)(op + 0x18)};
    so_any(c, t, o, i);
}
static const uint8_t k_so_ldx[4] = {0xA2, 0xA6, 0xAE, 0xBE};
static const uint8_t k_so_ldy[4] = {0xA0, 0xA4, 0xAC, 0xAC};
static const uint8_t k_so_cpx[4] = {0xE0, 0xE4, 0xEC, 0xEC};

// A・AX・RES に何が入っているか（置き場の値だけ）。命令を 1 つでも出したら忘れる
static void so_note(t6502_ctx_t *c, const so_op_t *o, int size) {
    if ((o->k != 3) || (o->sym == NULL) || (o->sym[0] != '.')) return;
    c->zhl_size = (uint8_t)size;
    c->zhl_v = o->v;
    c->zhl_sym = o->sym;
    c->zhl_at = c->img.len;
}
static bool so_has(const t6502_ctx_t *c, const so_op_t *o, int size) {
    return ((c->zhl_at == c->img.len) && (o->k == 3) && (o->sym != NULL) &&
            (c->zhl_v == o->v) &&
            ((c->zhl_size == size) || ((size == 1) && (c->zhl_size == 2))) &&
            (strcmp(c->zhl_sym, o->sym) == 0));
}

static void so_lda(t6502_ctx_t *c, const so_op_t *o) { // A = 下の 1 バイト
    if (so_has(c, o, 1)) return;
    so_by(c, SO_LDA, o, 0);
    c->zaz_at = c->img.len;
    so_note(c, o, 1);
}
static void so_ld(t6502_ctx_t *c, const so_op_t *o) { // AX = 2 バイト
    if ((o->size > 1) && so_has(c, o, 2)) return;
    if ((o->k == 1) && ((o->v & 0xFF) == ((o->v >> 8) & 0xFF))) {
        s2(c, 0xA9u, (uint32_t)o->v);
        s1(c, 0xAAu); // TAX
        return;
    }
    so_lda(c, o);
    so_any(c, k_so_ldx, o, 1);
    if (o->size > 1) so_note(c, o, 2);
}
static void so_lea(t6502_ctx_t *c, so_op_t o) { // AX = 値の置いてある番地
    if (o.k == 1) {
        int i = 0;
        while ((i < c->n_zk) && (c->zk[i] != (uint32_t)o.v)) i++;
        if (i == c->n_zk) {
            if (c->n_zk >= c->cap_zk) {
                const int nc = ((c->cap_zk != 0) ? (c->cap_zk * 2) : 32);
                uint32_t *q = (uint32_t *)realloc(c->zk, ((size_t)nc * sizeof(*q)));
                if (q == NULL) {
                    t6502_err(c->diag, 0, "6502: out of memory");
                    return;
                }
                c->zk = q;
                c->cap_zk = nc;
            }
            c->zk[c->n_zk++] = (uint32_t)o.v;
        }
        o = (so_op_t){2, 2, (i * 4), ".zk"};
    }
    if (o.k == 4) {
        sz(c, 0xA9u, o.v);
        s2(c, 0xA2u, 0);
        return;
    }
    o.k = 2;
    o.size = 2;
    so_ld(c, &o);
}
static void so_ld4(t6502_ctx_t *c, const so_op_t *o) { // RES = 4 バイト
    if (so_has(c, o, 4)) return;
    if ((o->k == 1) && ((o->v >> 16) == 0)) {
        so_ld(c, o);
        so_rt(c, SR_EXT0);
        return;
    }
    if ((o->k == 1) && (o->v >= -32768) && (o->v < 0)) {
        so_ld(c, o);
        so_rt(c, SR_EXTS);
        return;
    }
    so_lea(c, *o);
    so_rt(c, SR_LD32);
    so_note(c, o, 4);
}
static void so_st(t6502_ctx_t *c, so_op_t o, int size) { // A / AX / RES を決まった番地へ
    o.k = 3;
    o.size = (uint8_t)size;
    if (size == 4) {
        so_lea(c, o);
        so_rt(c, SR_ST32);
    } else {
        so_by(c, SO_STA, &o, 0);
        if (size == 2) {
            s1(c, 0x8Eu); // STX
            so_abs(c, &o, 1);
        }
    }
    so_note(c, &o, size);
}
static void so_stz(t6502_ctx_t *c, int zp, int size) { // A / AX をゼロページへ
    sz(c, 0x85u, zp);
    if (size == 2) sz(c, 0x86u, (zp + 1));
}

// ---- 札と飛び越し ----
static bool so_grow(t6502_ctx_t *c, void **p, int n, int *cap, size_t size) {
    if (n < *cap) return true;
    const int nc = ((*cap != 0) ? (*cap * 2) : 64);
    void *q = realloc(*p, ((size_t)nc * size));
    if (q == NULL) {
        t6502_err(c->diag, 0, "6502: out of memory");
        return false;
    }
    *p = q;
    *cap = nc;
    return true;
}
static int so_label(t6502_ctx_t *c) {
    if (!so_grow(c, (void **)&c->zol, c->n_zol, &c->cap_zol, sizeof(*c->zol))) return 0;
    c->zol[c->n_zol] = 0xFFFFFFFFu;
    return c->n_zol++;
}
static void so_forget(t6502_ctx_t *c) {
    c->zdead_at = 0;
    c->zcall_at = 0;
    c->zhl_at = 0;
    c->zaz_at = 0;
}
static void so_here(t6502_ctx_t *c, int label) {
    if (label < c->n_zol) c->zol[label] = c->img.len;
    so_forget(c);
}
static bool so_dead(const t6502_ctx_t *c) { return (c->zdead_at == c->img.len); }

// kind 0 = 無条件（3 バイト）、1 = 条件つき（5 バイト）、2 = 表の中の番地
static void so_item(t6502_ctx_t *c, int kind, int cc, int label) {
    if ((kind != 2) && so_dead(c)) return;
    if (!so_grow(c, (void **)&c->zoj, c->n_zoj, &c->cap_zoj, sizeof(*c->zoj))) return;
    so_j_t *j = &c->zoj[c->n_zoj++];
    memset(j, 0, sizeof(*j));
    j->at = c->img.len;
    j->label = label;
    j->kind = (uint8_t)kind;
    j->cc = (uint8_t)cc;
    for (int i = ((kind == 2) ? 2 : ((kind == 1) ? 5 : 3)); i > 0; i--) s1(c, 0);
}
static void so_jp(t6502_ctx_t *c, int label) {
    so_item(c, 0, 0, label);
    c->zdead_at = c->img.len;
}
static void so_jc(t6502_ctx_t *c, int cc, int label) { // cc は分岐命令そのもの
    if (so_dead(c)) return;
    const bool keep = (c->zhl_at == c->img.len);
    so_item(c, 1, cc, label);
    if (keep) c->zhl_at = c->img.len;
}
static int so_key(t6502_ctx_t *c, const char *name, const void *node) {
    for (int i = (c->n_zok - 1); i >= 0; i--) {
        if ((node != NULL) ? (c->zok[i].node == node)
                           : ((c->zok[i].name != NULL) && (strcmp(c->zok[i].name, name) == 0))) {
            return c->zok[i].label;
        }
    }
    if (!so_grow(c, (void **)&c->zok, c->n_zok, &c->cap_zok, sizeof(*c->zok))) return 0;
    const int l = so_label(c);
    c->zok[c->n_zok].name = name;
    c->zok[c->n_zok].node = node;
    c->zok[c->n_zok++].label = l;
    return l;
}

// ---- 場所と値の見分け ----
static bool so_is_lv(const sgcc_node_t *n) {
    return (((n->kind == ND_VAR) && (n->var != NULL)) || (n->kind == ND_DEREF) ||
            ((n->kind == ND_MEMBER) && (n->member != NULL)) || (n->kind == ND_CPART));
}

// 変数 v の off バイト目。スタックの上（cg_skip）なら偽
static bool so_var(t6502_ctx_t *c, const sgcc_obj_t *v, int off, so_op_t *o) {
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
static bool so_static(t6502_ctx_t *c, const sgcc_node_t *n, so_op_t *o) {
    const sgcc_obj_t *v = NULL;
    int off = 0;
    o->k = 2;
    o->size = 2;
    if ((!so_is_lv(n)) || (n->kind == ND_CPART)) return false;
    if (sgcc_addr_const(n, &v, &off)) return so_var(c, v, off, o);
    if (n->kind == ND_MEMBER) {
        if (!so_static(c, n->lhs, o)) return false;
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

static int32_t so_kval(const sgcc_node_t *n) { // 定数を 32 ビットへ広げた値
    const uint32_t u = (uint32_t)n->ival;
    const bool s = (!sgcc_is_uns(n->ty));
    if (n->ty->size == 1) return (s ? (int8_t)u : (int32_t)(u & 0xFFu));
    if (n->ty->size == 2) return (s ? (int16_t)u : (int32_t)(u & 0xFFFFu));
    return (int32_t)u;
}

// 下の want バイトが、計算なしで決まった所から読めるか
static bool so_opnd(t6502_ctx_t *c, const sgcc_node_t *n, int want, so_op_t *o) {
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
        o->v = so_kval(n);
        if (want == 1) o->v &= 0xFF;
        if (want == 2) o->v &= 0xFFFF;
        return true;
    }
    const sgcc_obj_t *v = NULL;
    int off = 0;
    if ((want <= 2) && sgcc_addr_value_const(n, &v, &off)) {
        o->k = 2;
        o->size = 2;
        return so_var(c, v, off, o);
    }
    if (want > 4) return false;
    if ((!sgcc_is_int(n->ty)) || (!so_static(c, n, o))) {
        // 番地のある大きなもの（配列・構造体）の値は番地
        if ((want == 2) && (n->ty != NULL) && (!sgcc_is_int(n->ty)) &&
            (n->ty->kind != TY_VOID) && so_is_lv(n)) return so_static(c, n, o);
        // 8 の倍数だけ右へずらした、場所の値
        if ((n->kind == ND_SHR) && sgcc_is_num(n->rhs) && sgcc_is_int(n->ty) &&
            sgcc_is_int(n->lhs->ty) && ((n->rhs->ival & 7) == 0) && (n->rhs->ival > 0) &&
            (n->lhs->ty->size == n->ty->size) &&
            (((n->rhs->ival >> 3) + want) <= n->ty->size) && so_is_lv(n->lhs) &&
            so_static(c, n->lhs, o)) {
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

// 決まった配列の中の場所で、番地が「記号 + 1 バイトの値」になるか。
//   値がいつも 0..255 なら足すだけ。配列の全体が 256 バイトまでなら、はみ出さない添字は
//   番地の下の 1 バイトだけ計算すればよい（add は先に足しておく定数）
static bool so_idx(t6502_ctx_t *c, const sgcc_node_t *n, so_op_t *base, const sgcc_node_t **e,
                   int *add) {
    int off = 0;
    while ((n->kind == ND_MEMBER) && (n->member != NULL)) {
        off += n->member->offset;
        n = n->lhs;
    }
    if (n->kind != ND_DEREF) return false;
    const sgcc_node_t *p = sgcc_narrow(n->lhs, 2);
    while ((p->kind == ND_ADD) && sgcc_is_num(sgcc_narrow(p->rhs, 2))) {
        off += (int16_t)so_kval(sgcc_narrow(p->rhs, 2));
        p = sgcc_narrow(p->lhs, 2);
    }
    if (p->kind != ND_ADD) return false;
    const sgcc_obj_t *v = NULL;
    int voff = 0;
    const sgcc_node_t *l = sgcc_narrow(p->lhs, 2);
    const sgcc_node_t *r = sgcc_narrow(p->rhs, 2);
    if (sgcc_addr_value_const(l, &v, &voff)) *e = r;
    else if (sgcc_addr_value_const(r, &v, &voff)) *e = l;
    else return false;
    if ((v == NULL) || v->is_func || (!sgcc_is_int((*e)->ty)) || (!so_var(c, v, 0, base))) {
        return false;
    }
    off += voff;
    *add = 0;
    base->k = 5;
    base->size = 4;
    if (sgcc_fits8(*e)) {
        base->v += off;
        return true;
    }
    if ((v->ty == NULL) || (v->ty->size <= 0) || (v->ty->size > 256)) return false;
    *add = (off & 0xFF);
    return true;
}
static bool so_idx_light(t6502_ctx_t *c, const sgcc_node_t *e, int add, so_op_t *o) {
    return ((add == 0) && so_opnd(c, e, 1, o)); // A と X を壊さずに Y へ入れられる
}
static void so_idx_y(t6502_ctx_t *c, const sgcc_node_t *e, int add) { // Y = 添字
    so_op_t o;
    if (so_idx_light(c, e, add, &o)) {
        so_any(c, k_so_ldy, &o, 0);
        return;
    }
    so_val(c, e, 1);
    if (add != 0) {
        s1(c, 0x18u);
        s2(c, 0x69u, (uint32_t)add);
    }
    s1(c, 0xA8u); // TAY
}

// 値・番地を求めるあいだ RES を壊さないか
static bool so_keeps(const sgcc_node_t *n) {
    if (n == NULL) return true;
    switch (n->kind) {
    case ND_NUM: case ND_VAR:
        return true;
    case ND_MEMBER: case ND_ADDR:
        return so_keeps(n->lhs);
    case ND_DEREF:
        return so_keeps(n->lhs);
    case ND_CAST:
        return ((n->lhs->ty != NULL) && (n->lhs->kind != ND_DEREF) && (n->ty != NULL) &&
                (n->ty->kind != TY_BOOL) && so_keeps(n->lhs) &&
                ((n->lhs->kind == ND_VAR) || (n->lhs->kind == ND_NUM) || (n->lhs->ty->size <= 2)));
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_BITAND: case ND_SHL:
        return ((n->ty != NULL) && (n->ty->size <= 2) && so_keeps(n->lhs) && so_keeps(n->rhs));
    default:
        return false;
    }
}

// ---- 幅をそろえる ----
static void so_fit(t6502_ctx_t *c, int have, int want, bool uns) {
    if (have == want) return;
    if (have == 4) {
        sz(c, 0xA5u, ZP_RES);
        c->zaz_at = c->img.len;
        if (want == 2) sz(c, 0xA6u, (ZP_RES + 1));
        return;
    }
    if (want == 1) return; // A が下の 1 バイト
    if (have == 1) {
        if (uns) s2(c, 0xA2u, 0);
        else so_rt(c, SR_SEXT);
    }
    if (want == 4) so_rt(c, (uns ? SR_EXT0 : SR_EXTS));
}

static void so_addk(t6502_ctx_t *c, int32_t k) { // AX += k
    k = (int16_t)k;
    if (k == 0) return;
    if ((k > 0) && (k < 256)) {
        s1(c, 0x18u);
        s2(c, 0x69u, (uint32_t)k);
        s2(c, 0x90u, 1); // BCC
        s1(c, 0xE8u); // INX
    } else if ((k < 0) && (k > -256)) {
        s1(c, 0x38u);
        s2(c, 0xE9u, (uint32_t)(-k));
        s2(c, 0xB0u, 1); // BCS
        s1(c, 0xCAu); // DEX
    } else {
        s1(c, 0x18u);
        s2(c, 0x69u, (uint32_t)k);
        s1(c, 0xA8u);
        s1(c, 0x8Au);
        s2(c, 0x69u, ((uint32_t)k >> 8));
        s1(c, 0xAAu);
        s1(c, 0x98u);
    }
}

static void so_addr(t6502_ctx_t *c, const sgcc_node_t *n);

// 場所の番地を、AX と、そこからの 0..255 の差 y に分けて求める
static void so_ea(t6502_ctx_t *c, const sgcc_node_t *n, int size, int *y) {
    int off = 0;
    *y = 0;
    while ((n->kind == ND_MEMBER) && (n->member != NULL)) {
        off += n->member->offset;
        n = n->lhs;
    }
    if ((n->kind == ND_VAR) && (n->var != NULL) && n->var->is_local && n->var->cg_skip) {
        // 自分へ戻ってくる関数の、スタックの上の変数
        const so_op_t o = {3, 2, c->zfp_off, c->zfsym};
        off += n->var->offset;
        so_ld(c, &o);
    } else if (n->kind == ND_DEREF) {
        const sgcc_node_t *p = sgcc_narrow(n->lhs, 2);
        while (((p->kind == ND_ADD) || (p->kind == ND_SUB)) &&
               sgcc_is_num(sgcc_narrow(p->rhs, 2))) {
            const int32_t k = (int16_t)so_kval(sgcc_narrow(p->rhs, 2));
            off += ((p->kind == ND_ADD) ? k : -k);
            p = sgcc_narrow(p->lhs, 2);
        }
        so_val(c, p, 2);
    } else {
        so_addr(c, n);
    }
    if ((off >= 0) && ((off + size) <= 256)) *y = off;
    else so_addk(c, off);
}

static void so_addr(t6502_ctx_t *c, const sgcc_node_t *n) { // 場所の番地を AX に
    if (c->diag->has_error) return;
    so_op_t o;
    const sgcc_node_t *e = NULL;
    int add = 0;
    int y = 0;
    if (so_static(c, n, &o)) {
        so_ld(c, &o);
        return;
    }
    // 記号 + 1 バイト。&a[大きさ] もありうるので、値が 0..255 と分かるときだけ
    if (so_idx(c, n, &o, &e, &add) && sgcc_fits8(e)) {
        so_val(c, e, 1);
        s1(c, 0x18u);
        o.k = 2;
        o.size = 2;
        so_by(c, SO_ADC, &o, 0);
        so_any(c, k_so_ldx, &o, 1);
        s2(c, 0x90u, 1);
        s1(c, 0xE8u);
        return;
    }
    switch (n->kind) {
    case ND_VAR: case ND_MEMBER:
        if ((n->kind == ND_VAR) ? (n->var == NULL) : (n->member == NULL)) break;
        so_ea(c, n, 256, &y);
        return;
    case ND_DEREF:
        so_val(c, n->lhs, 2);
        return;
    case ND_CPART:
        so_val(c, n->lhs, 2);
        if (n->ival != 0) {
            so_addk(c, (((n->lhs->ty != NULL) && (n->lhs->ty->base != NULL))
                            ? n->lhs->ty->base->size : 8));
        }
        return;
    case ND_COMMA:
        so_void(c, n->lhs);
        so_addr(c, n->rhs);
        return;
    case ND_CALL: case ND_COND: case ND_STMT_EXPR: case ND_ASSIGN:
        if (!sgcc_is_int(n->ty)) {
            so_val(c, n, 2);
            return;
        }
        break;
    default:
        break;
    }
    t6502_err(c->diag, n->line, "6502: not an lvalue");
}

static void so_rty(t6502_ctx_t *c, int id, int y) { // Y の付く版と付かない版は隣どうし
    if (y != 0) {
        so_ldy(c, y);
        id++;
    }
    so_rt(c, id);
}

static void so_load(t6502_ctx_t *c, const sgcc_node_t *n, int ts, int want, bool uns) {
    so_op_t o;
    const sgcc_node_t *e = NULL;
    int add = 0;
    int y = 0;
    const int k = ((want < ts) ? want : ts); // 読むバイト数
    if ((k <= 2) && so_idx(c, n, &o, &e, &add)) {
        so_idx_y(c, e, add);
        so_by(c, SO_LDA, &o, 0);
        c->zaz_at = c->img.len;
        if (k == 2) so_any(c, k_so_ldx, &o, 1);
    } else {
        so_ea(c, n, k, &y);
        so_rty(c, ((k == 4) ? SR_LD32 : ((k == 2) ? SR_LD16 : SR_LD8)), y);
        if (k == 1) c->zaz_at = c->img.len;
    }
    so_fit(c, k, want, uns);
}

// ---- 2 項の値をそろえる ----
static bool so_tmp(t6502_ctx_t *c, int size, so_op_t *o) { // 式の途中の置き場（ゼロページ）
    if ((c->szt + size) > SO_POOL_END) return false;
    *o = (so_op_t){4, (uint8_t)size, c->szt, NULL};
    c->szt += size;
    return true;
}

// l を A / AX、r を o に。swap なら入れ替わってもよい（入れ替わったら真を返す）。
// o がゼロページの置き場のことがあるので、呼ぶ側は使い終わったら c->szt を戻す
static bool so_pair(t6502_ctx_t *c, const sgcc_node_t *l, const sgcc_node_t *r, int w, bool swap,
                    so_op_t *o) {
    so_op_t a;
    const sgcc_node_t *e = NULL;
    int add = 0;
    if (so_opnd(c, r, w, o)) {
        so_val(c, l, w);
        return false;
    }
    if (w == 1) { // 添字がそのまま Y に入る配列
        const sgcc_node_t *q = sgcc_narrow(r, 1);
        if (so_is_lv(q) && sgcc_is_int(q->ty) && so_idx(c, q, o, &e, &add) &&
            so_idx_light(c, e, add, &a)) {
            so_val(c, l, 1);
            so_any(c, k_so_ldy, &a, 0);
            return false;
        }
    }
    if (so_opnd(c, l, w, &a) && ((a.k != 3) || sgcc_no_side(r))) {
        so_val(c, r, w);
        if (swap) {
            *o = a;
            return true;
        }
        if (!so_tmp(c, w, o)) *o = (so_op_t){4, (uint8_t)w, ZP_OP, NULL};
        so_stz(c, o->v, w);
        if (w == 1) so_lda(c, &a);
        else so_ld(c, &a);
        return false;
    }
    const bool fr = ((!swap) && sgcc_no_side(l) && sgcc_no_side(r));
    const sgcc_node_t *first = (fr ? r : l);
    const sgcc_node_t *second = (fr ? l : r);
    so_val(c, first, w);
    if ((!sgcc_has_call(second)) && so_tmp(c, w, o)) {
        so_stz(c, o->v, w);
        so_val(c, second, w);
    } else {
        s1(c, 0x48u); // PHA
        if (w == 2) {
            s1(c, 0x8Au);
            s1(c, 0x48u);
        }
        so_val(c, second, w);
        if (w == 2) {
            so_rt(c, SR_POPOP);
        } else {
            s1(c, 0xA8u);
            s1(c, 0x68u);
            sz(c, 0x85u, ZP_OP);
            s1(c, 0x98u);
        }
        *o = (so_op_t){4, (uint8_t)w, ZP_OP, NULL};
    }
    if (fr) return false;
    if (swap) return true;
    so_stz(c, ZP_TMP2, w); // r を置き直して l を読む
    a = *o;
    *o = (so_op_t){4, (uint8_t)w, ZP_TMP2, NULL};
    if (w == 1) so_lda(c, &a);
    else so_ld(c, &a);
    return false;
}

// l を OP、r を AX に（かけ算と割り算）
static void so_two(t6502_ctx_t *c, const sgcc_node_t *l, const sgcc_node_t *r) {
    so_op_t o;
    if (so_opnd(c, r, 2, &o)) {
        so_val(c, l, 2);
        so_stz(c, ZP_OP, 2);
        so_ld(c, &o);
    } else if (so_opnd(c, l, 2, &o) && ((o.k != 3) || sgcc_no_side(r))) {
        so_val(c, r, 2);
        for (int i = 0; i < 2; i++) {
            so_any(c, k_so_ldy, &o, i);
            sz(c, 0x84u, (ZP_OP + i)); // STY
        }
    } else {
        so_val(c, l, 2);
        s1(c, 0x48u);
        s1(c, 0x8Au);
        s1(c, 0x48u);
        so_val(c, r, 2);
        so_rt(c, SR_POPOP);
    }
}

// l を RES、r の番地を AX に。入れ替わったら真
static bool so_quad(t6502_ctx_t *c, const sgcc_node_t *l, const sgcc_node_t *r, bool swap) {
    so_op_t o;
    if (so_opnd(c, r, 4, &o)) {
        so_val(c, l, 4);
        so_lea(c, o);
        return false;
    }
    const sgcc_node_t *q = sgcc_narrow(r, 4);
    if (so_is_lv(q) && sgcc_is_int(q->ty) && (q->ty->size == 4) && so_keeps(q)) {
        so_val(c, l, 4);
        so_addr(c, q);
        return false;
    }
    if (swap && so_opnd(c, l, 4, &o) && ((o.k != 3) || sgcc_no_side(r))) {
        so_val(c, r, 4);
        so_lea(c, o);
        return true;
    }
    const bool fr = (sgcc_no_side(l) && sgcc_no_side(r));
    so_val(c, (fr ? r : l), 4);
    so_rt(c, SR_PUSH32);
    so_val(c, (fr ? l : r), 4);
    so_rt(c, SR_POP32);
    if ((!fr) && (!swap)) so_rt(c, SR_XCH32);
    so_lea(c, (so_op_t){4, 4, ZP_OP, NULL});
    return ((!fr) && swap);
}

// ---- 比較とフラグ ----
static int so_tst(t6502_ctx_t *c, const sgcc_node_t *n) { // 0 でなければ成り立つ条件を返す
    so_op_t o;
    if (sgcc_is_int(n->ty)) {
        while ((n->kind == ND_CAST) && sgcc_is_int(n->lhs->ty) && // 0 かどうかは広げても同じ
               ((n->ty->size >= n->lhs->ty->size) || (n->ty->kind == TY_BOOL))) n = n->lhs;
    }
    if (sgcc_is_int(n->ty)) {
        if (sgcc_fits8(n) || (n->ty->size == 1)) {
            so_val(c, n, 1);
            if (c->zaz_at != c->img.len) s1(c, 0xAAu); // TAX
            return OP_BNE;
        }
        if ((n->kind == ND_BITAND) && sgcc_is_num(n->rhs)) {
            const uint32_t k = ((uint32_t)so_kval(n->rhs) &
                                ((n->ty->size == 4) ? 0xFFFFFFFFu : 0xFFFFu));
            for (int i = 0; i < n->ty->size; i++) { // 1 バイトだけ見ればよい
                const uint32_t m = ((k >> (i * 8)) & 0xFFu);
                if ((m == 0) || (k != (m << (i * 8)))) continue;
                if (so_opnd(c, n->lhs, n->ty->size, &o) && (o.k == 3) &&
                    (o.size == n->ty->size)) {
                    so_by(c, SO_LDA, &o, i);
                } else {
                    so_val(c, n->lhs, ((i == 0) ? 1 : ((i == 1) ? 2 : 4)));
                    if (i == 1) s1(c, 0x8Au); // TXA
                    if (i > 1) sz(c, 0xA5u, (ZP_RES + i));
                    if ((i == 0) && (c->zaz_at != c->img.len) && (m >= 0x80u)) s1(c, 0xAAu);
                }
                if (m == 0x80u) return OP_BMI;
                if (m != 0xFFu) s2(c, 0x29u, m);
                return OP_BNE;
            }
        }
        if (n->ty->size == 4) {
            if (so_opnd(c, n, 4, &o) && (o.k == 3) && (!so_has(c, &o, 4))) {
                so_lea(c, o);
                so_rt(c, SR_TST32);
            } else {
                so_val(c, n, 4);
                so_rt(c, SR_TSTR);
            }
            return OP_BNE;
        }
    }
    if (so_opnd(c, n, 2, &o) && (o.k == 3) && (o.size >= 2) && (!so_has(c, &o, 2))) {
        so_by(c, SO_LDA, &o, 0);
        so_by(c, SO_ORA, &o, 1);
        return OP_BNE;
    }
    so_val(c, n, 2);
    sz(c, 0x86u, ZP_TMP); // STX
    sz(c, 0x05u, ZP_TMP); // ORA
    return OP_BNE;
}

static bool so_is_cmp(const sgcc_node_t *n) {
    return ((n->kind == ND_EQ) || (n->kind == ND_NE) || (n->kind == ND_LT) || (n->kind == ND_LE));
}

// n が真のときに飛ぶ分岐命令を返す（0x20 を反転すると逆の条件）
static int so_flags(t6502_ctx_t *c, const sgcc_node_t *n) {
    const sgcc_node_t *l = n->lhs;
    const sgcc_node_t *r = n->rhs;
    const bool eq = ((n->kind == ND_EQ) || (n->kind == ND_NE));
    bool le = (n->kind == ND_LE);
    int inv = ((n->kind == ND_NE) ? 0x20 : 0);
    const bool ints = (sgcc_is_int(l->ty) && sgcc_is_int(r->ty));
    bool u = false;
    int w = 2;
    if (ints) {
        w = val_size(common_op_type(l->ty, r->ty, &u));
    } else {
        u = true;
    }
    if (w < 2) w = 2;
    so_op_t o;
    so_op_t a;
    const uint32_t mask = ((w == 4) ? 0xFFFFFFFFu : 0xFFFFu);
    if (ints && sgcc_fits8(l) && sgcc_fits8(r)) {
        u = true;
        w = 1;
    }
    if (ints && sgcc_is_num(l) && (!sgcc_is_num(r))) { // 定数は右に
        const sgcc_node_t *t = l;
        l = r;
        r = t;
        if (!eq) { // k < x は !(x <= k)、k <= x は !(x < k)
            le = (!le);
            inv ^= 0x20;
        }
    }
    uint32_t k = 0;
    const bool isk = (ints && sgcc_is_num(r));
    if (isk) k = ((uint32_t)so_kval(r) & ((w == 1) ? 0xFFu : mask));
    if (isk && le) { // x <= k は x < k + 1
        const uint32_t top = ((w == 1) ? 0xFFu : (u ? mask : (mask >> 1)));
        if (k == top) { // いつも真
            so_void(c, l);
            s1(c, 0x38u); // SEC
            return (OP_BCS ^ inv);
        }
        k = ((k + 1u) & mask);
        le = false;
    }
    if (isk && (k == 0) && eq) return (so_tst(c, l) ^ 0x20 ^ inv);
    if (isk && (!eq) && u && (k == 1)) return (so_tst(c, l) ^ 0x20 ^ inv); // x < 1
    if (isk && (!eq) && u && (k == 0)) { // いつも偽
        so_void(c, l);
        s1(c, 0x38u);
        return (OP_BCC ^ inv);
    }
    const int zt = c->szt;
    const int yes = (eq ? OP_BEQ : (u ? OP_BCC : OP_BMI)); // l - r のあと
    if (w == 1) {
        if (isk) {
            so_val(c, l, 1);
            o = (so_op_t){1, 4, (int32_t)k, NULL};
        } else if (le) { // l <= r は !(r < l)
            (void)so_pair(c, r, l, 1, false, &o);
            inv ^= 0x20;
        } else {
            (void)so_pair(c, l, r, 1, eq, &o);
        }
        const bool keep = (c->zhl_at == c->img.len);
        so_by(c, SO_CMP, &o, 0);
        if (keep) c->zhl_at = c->img.len; // 比べても A は変わらない
        c->szt = zt;
        return (yes ^ inv);
    }
    if (isk && (!eq) && (!u) && (k == 0)) { // 負か
        if (so_opnd(c, l, w, &o) && (o.k == 3) && (o.size >= w)) {
            so_by(c, SO_LDA, &o, (w - 1));
        } else {
            so_val(c, l, w);
            if (w == 2) s1(c, 0x8Au);
            else sz(c, 0xA5u, (ZP_RES + 3));
        }
        return (OP_BMI ^ inv);
    }
    if (w == 4) {
        if (isk) {
            so_val(c, l, 4);
            so_lea(c, (so_op_t){1, 4, (int32_t)k, NULL});
        } else if (le) {
            (void)so_quad(c, r, l, false);
            inv ^= 0x20;
        } else {
            (void)so_quad(c, l, r, eq);
        }
        so_rt(c, (eq ? SR_CMP32 : (u ? SR_UCMP32 : SR_SCMP32)));
        return (yes ^ inv);
    }
    if (isk && (!eq) && u && ((k & 0xFFu) == 0)) { // 上のバイトだけで決まる
        if (so_opnd(c, l, 2, &o) && (o.k == 3) && (o.size >= 2)) {
            so_by(c, SO_LDA, &o, 1);
            s2(c, 0xC9u, (k >> 8));
        } else {
            so_val(c, l, 2);
            s2(c, 0xE0u, (k >> 8)); // CPX
        }
        return (OP_BCC ^ inv);
    }
    if (le) {
        const sgcc_node_t *t = l;
        l = r;
        r = t;
        inv ^= 0x20;
    }
    bool rk = isk;
    if (isk) o = (so_op_t){1, 4, (int32_t)k, NULL};
    else rk = so_opnd(c, r, 2, &o);
    if ((!eq) && rk && so_opnd(c, l, 2, &a) && (!so_has(c, &a, 2))) { // どちらも決まった所
        so_by(c, SO_LDA, &a, 0);
        so_by(c, SO_CMP, &o, 0);
        so_by(c, SO_LDA, &a, 1);
        so_by(c, SO_SBC, &o, 1);
    } else {
        if (isk) so_val(c, l, 2);
        else (void)so_pair(c, l, r, 2, eq, &o);
        so_by(c, SO_CMP, &o, 0);
        if (eq) {
            const int at = (int)c->img.len;
            s2(c, OP_BNE, 0);
            so_any(c, k_so_cpx, &o, 1);
            c->img.data[at + 1] = (uint8_t)(c->img.len - (uint32_t)at - 2u);
        } else {
            s1(c, 0x8Au); // TXA
            so_by(c, SO_SBC, &o, 1);
        }
    }
    if ((!eq) && (!u)) {
        s2(c, OP_BVC, 2);
        s2(c, 0x49u, 0x80u);
    }
    c->szt = zt;
    return (yes ^ inv);
}

static void so_br(t6502_ctx_t *c, const sgcc_node_t *n, bool sense, int label) {
    if (c->diag->has_error || so_dead(c)) return;
    switch (n->kind) {
    case ND_NUM:
        if (sgcc_is_int(n->ty)) {
            if ((so_kval(n) != 0) == sense) so_jp(c, label);
            return;
        }
        break;
    case ND_LOGNOT:
        so_br(c, n->lhs, (!sense), label);
        return;
    case ND_LOGAND: case ND_LOGOR:
        if ((n->kind == ND_LOGAND) == sense) { // 両方見てから
            const int skip = so_label(c);
            so_br(c, n->lhs, (!sense), skip);
            so_br(c, n->rhs, sense, label);
            so_here(c, skip);
        } else {
            so_br(c, n->lhs, sense, label);
            so_br(c, n->rhs, sense, label);
        }
        return;
    case ND_COMMA:
        so_void(c, n->lhs);
        so_br(c, n->rhs, sense, label);
        return;
    case ND_CAST:
        if (sgcc_is_int(n->lhs->ty) && sgcc_is_int(n->ty) &&
            ((n->ty->kind == TY_BOOL) || (n->ty->size >= n->lhs->ty->size))) {
            so_br(c, n->lhs, sense, label);
            return;
        }
        break;
    default:
        break;
    }
    const int cc = (so_is_cmp(n) ? so_flags(c, n) : so_tst(c, n));
    so_jc(c, (sense ? cc : (cc ^ 0x20)), label);
}

// 条件の値（0 / 1）を want バイトで
static void so_truth(t6502_ctx_t *c, const sgcc_node_t *n, int want) {
    bool inv = false;
    bool wide = false; // X も 0 になっている
    while ((n->kind == ND_LOGNOT) && (n->lhs->kind != ND_LOGAND) && (n->lhs->kind != ND_LOGOR)) {
        inv = (!inv);
        n = n->lhs;
    }
    if ((n->kind == ND_LOGAND) || (n->kind == ND_LOGOR) || (n->kind == ND_LOGNOT)) {
        const int f = so_label(c);
        const int end = so_label(c);
        so_br(c, n, inv, f);
        s2(c, 0xA9u, 1);
        so_jp(c, end);
        so_here(c, f);
        s2(c, 0xA9u, 0);
        so_here(c, end);
    } else {
        int cc = (so_is_cmp(n) ? so_flags(c, n) : so_tst(c, n));
        if (inv) cc ^= 0x20;
        if ((cc == OP_BCS) || (cc == OP_BCC)) {
            s2(c, 0xA9u, 0);
            s1(c, 0x2Au); // ROL A
            if (cc == OP_BCC) s2(c, 0x49u, 1);
            c->zaz_at = c->img.len;
        } else {
            so_rt(c, ((cc == OP_BEQ) ? SR_TEQ : ((cc == OP_BNE) ? SR_TNE
                                                : ((cc == OP_BMI) ? SR_TMI : SR_TPL))));
            wide = true;
        }
    }
    if ((want > 1) && (!wide)) s2(c, 0xA2u, 0);
    if (want == 4) so_rt(c, SR_EXT0);
}

// ---- 計算 ----
static bool so_comm(int k) {
    return ((k == ND_ADD) || (k == ND_MUL) || (k == ND_BITAND) || (k == ND_BITOR) ||
            (k == ND_BITXOR));
}
static int so_log2(uint32_t k) {
    if ((k == 0) || ((k & (k - 1u)) != 0)) return -1;
    int b = 0;
    while ((k >> b) != 1u) b++;
    return b;
}
static int so_op(int kind) { // 命令の番号。無ければ 0
    switch (kind) {
    case ND_ADD: return SO_ADC;
    case ND_SUB: return SO_SBC;
    case ND_BITAND: return SO_AND;
    case ND_BITXOR: return SO_EOR;
    case ND_BITOR: return SO_ORA;
    default: return 0;
    }
}
static void so_carry(t6502_ctx_t *c, int op) {
    if (op == SO_ADC) s1(c, 0x18u);
    if (op == SO_SBC) s1(c, 0x38u);
}

static void so_op8k(t6502_ctx_t *c, int op, uint32_t k) { // A = A op k
    k &= 0xFFu;
    if ((op == SO_AND) ? (k == 0xFFu) : (k == 0)) return;
    if (op == SO_SBC) {
        op = SO_ADC;
        k = ((0u - k) & 0xFFu);
    }
    if ((op == SO_ADC) && (c->cpu == CPU_65C02) && ((k == 1) || (k == 0xFFu))) {
        s1(c, ((k == 1) ? 0x1Au : 0x3Au)); // INC A / DEC A
    } else if ((op == SO_AND) && (k == 0)) {
        s2(c, 0xA9u, 0);
    } else {
        so_carry(c, op);
        s2(c, (uint32_t)(op + 0x08), k);
    }
    c->zaz_at = c->img.len;
}

static void so_bin8(t6502_ctx_t *c, const sgcc_node_t *n) { // A に
    const int op = so_op(n->kind);
    const sgcc_node_t *l = n->lhs;
    const sgcc_node_t *r = n->rhs;
    so_op_t o;
    const bool comm = so_comm(n->kind);
    if (comm && so_opnd(c, l, 1, &o) && (o.k == 1)) {
        const sgcc_node_t *t = l;
        l = r;
        r = t;
    }
    if (so_opnd(c, r, 1, &o) && (o.k == 1)) {
        so_val(c, l, 1);
        so_op8k(c, op, (uint32_t)o.v);
        return;
    }
    const int zt = c->szt;
    (void)so_pair(c, l, r, 1, comm, &o);
    so_carry(c, op);
    so_by(c, op, &o, 0);
    c->zaz_at = c->img.len;
    c->szt = zt;
}

static void so_cnt(t6502_ctx_t *c, const sgcc_node_t *r, int w) { // ずらす回数を Y に
    so_op_t o;
    if (so_opnd(c, r, 1, &o)) {
        so_any(c, k_so_ldy, &o, 0);
        return;
    }
    if (w == 4) {
        so_rt(c, SR_PUSH32);
    } else {
        s1(c, 0x48u);
        s1(c, 0x8Au);
        s1(c, 0x48u);
    }
    so_val(c, r, 1);
    s1(c, 0xA8u); // TAY
    if (w == 4) {
        so_rt(c, SR_POPR32);
    } else {
        s1(c, 0x68u);
        s1(c, 0xAAu);
        s1(c, 0x68u);
    }
}

static void so_shift(t6502_ctx_t *c, const sgcc_node_t *n, int want) {
    const int ts = n->ty->size;
    const bool left = (n->kind == ND_SHL);
    const bool u = sgcc_is_uns(n->ty);
    const sgcc_node_t *r = sgcc_narrow(n->rhs, 1);
    const bool isk = sgcc_is_num(r);
    int k = (isk ? (int)((uint32_t)r->ival & 0xFFu) : 0);
    int w = ((left && (want < ts)) ? want : ((ts < 2) ? 2 : ts));
    if (isk && (left ? (w == 1) : sgcc_fits8(n->lhs))) { // 1 バイトで済む
        if (k >= 8) {
            so_void(c, n->lhs);
            s2(c, 0xA9u, 0);
        } else {
            so_val(c, n->lhs, 1);
            if ((!left) && (k == 7)) {
                s1(c, 0x0Au); // ASL A / LDA #0 / ROL A
                s2(c, 0xA9u, 0);
                s1(c, 0x2Au);
            } else {
                for (int i = 0; i < k; i++) s1(c, (left ? 0x0Au : 0x4Au));
            }
            if (k > 0) c->zaz_at = c->img.len;
        }
        so_fit(c, 1, want, true);
        return;
    }
    if ((!left) && sgcc_fits8(n->lhs)) w = 2;
    if (w == 1) w = 2;
    so_val(c, n->lhs, w);
    if (isk && (w == 4) && (!left) && ((k & 7) == 0) && (((k >> 3) + want) <= 4) && (want < 4)) {
        sz(c, 0xA5u, (ZP_RES + (k >> 3)));
        if (want == 2) sz(c, 0xA6u, (ZP_RES + (k >> 3) + 1));
        return;
    }
    if (isk && (w == 2)) {
        if (k >= 16) k = ((left || u) ? 16 : 15);
        if ((k >= 8) && left) {
            for (k -= 8; k > 0; k--) s1(c, 0x0Au);
            s1(c, 0xAAu);
            s2(c, 0xA9u, 0);
        } else if ((k >= 8) && u) {
            s1(c, 0x8Au);
            for (k -= 8; k > 0; k--) s1(c, 0x4Au);
            s2(c, 0xA2u, 0);
        } else if (k >= 8) {
            s1(c, 0x8Au);
            so_rt(c, SR_SEXT);
            k -= 8;
        }
        if (left && (k == 1)) {
            so_rt(c, SR_SHL1);
            k = 0;
        }
    }
    if ((!isk) || (k > 0)) {
        if (isk) so_ldy(c, k);
        else so_cnt(c, n->rhs, w);
        if (w == 2) so_rt(c, (left ? SR_SHL16 : (u ? SR_SHR16 : SR_SAR16)));
        else so_rt(c, (left ? SR_SHL32 : (u ? SR_SHR32 : SR_SAR32)));
    }
    so_fit(c, w, want, u);
}

static void so_div(t6502_ctx_t *c, const sgcc_node_t *n, int want) {
    const int w = ((n->ty->size < 2) ? 2 : n->ty->size);
    const bool mod = (n->kind == ND_MOD);
    // 負にならないと分かっていれば符号なしで割る
    const bool u = (sgcc_is_uns(n->ty) || (sgcc_fits8(n->lhs) && sgcc_fits8(n->rhs)));
    const sgcc_node_t *r = n->rhs;
    const int b = ((u && sgcc_is_num(r)) ? so_log2((uint32_t)so_kval(r)) : -1);
    if (b >= 0) { // 2 のべき乗
        sgcc_node_t k = *r;
        sgcc_node_t m = *n;
        m.rhs = &k;
        k.ival = (mod ? (r->ival - 1) : b);
        m.kind = (mod ? ND_BITAND : ND_SHR);
        so_val(c, &m, want);
        return;
    }
    if (w == 2) {
        so_two(c, n->lhs, r);
        so_rt(c, (u ? (mod ? SR_UMOD16 : SR_UDIV16) : (mod ? SR_SMOD16 : SR_SDIV16)));
    } else {
        (void)so_quad(c, n->lhs, r, false);
        so_rt(c, (u ? (mod ? SR_UMOD32 : SR_UDIV32) : (mod ? SR_SMOD32 : SR_SDIV32)));
    }
    so_fit(c, w, want, sgcc_is_uns(n->ty));
}

static void so_bit16k(t6502_ctx_t *c, int op, uint32_t k) { // AX op= k（AND・OR・EOR）
    const uint32_t lo = (k & 0xFFu);
    const uint32_t hi = ((k >> 8) & 0xFFu);
    const uint32_t same = ((op == SO_AND) ? 0xFFu : 0u); // 何も変わらない値
    if ((op == SO_EOR) && (k == 0xFFFFu)) {
        so_rt(c, SR_NOT16);
        return;
    }
    if (hi == same) {
        so_op8k(c, op, lo);
    } else if ((op == SO_AND) && (hi == 0)) {
        so_op8k(c, op, lo);
        s2(c, 0xA2u, 0);
    } else {
        const bool drop = ((op == SO_AND) && (lo == 0));
        if (!drop) {
            so_op8k(c, op, lo);
            s1(c, 0xA8u);
        }
        s1(c, 0x8Au);
        s2(c, (uint32_t)(op + 0x08), hi);
        s1(c, 0xAAu);
        if (drop) s2(c, 0xA9u, 0);
        else s1(c, 0x98u);
    }
}

static void so_bin(t6502_ctx_t *c, const sgcc_node_t *n, int want) {
    const int ts = ((n->ty->size < 2) ? 2 : n->ty->size);
    const int op = so_op(n->kind);
    const bool bits = ((op == SO_AND) || (op == SO_ORA) || (op == SO_EOR));
    const sgcc_node_t *l = n->lhs;
    const sgcc_node_t *r = n->rhs;
    const bool comm = so_comm(n->kind);
    so_op_t o;
    if ((n->kind == ND_SHL) || (n->kind == ND_SHR)) {
        so_shift(c, n, want);
        return;
    }
    if ((n->kind == ND_DIV) || (n->kind == ND_MOD)) {
        so_div(c, n, want);
        return;
    }
    if ((op != 0) && ((want == 1) || (bits && sgcc_fits8(n)))) {
        so_bin8(c, n);
        so_fit(c, 1, want, true);
        return;
    }
    const int w = ((want >= ts) ? ts : ((want == 1) ? 2 : want));
    if (comm && sgcc_is_num(sgcc_narrow(l, w))) {
        const sgcc_node_t *t = l;
        l = r;
        r = t;
    }
    const bool isk = (so_opnd(c, r, w, &o) && (o.k == 1));
    const uint32_t k = (isk ? ((uint32_t)o.v & ((w == 2) ? 0xFFFFu : 0xFFFFFFFFu)) : 0u);
    if (isk && (n->kind == ND_MUL) && (so_log2(k) >= 0)) { // 2 のべき乗
        sgcc_node_t b = *sgcc_narrow(r, w);
        sgcc_node_t m = *n;
        m.lhs = (sgcc_node_t *)(uintptr_t)l;
        m.rhs = &b;
        b.ival = so_log2(k);
        m.kind = ND_SHL;
        so_shift(c, &m, want);
        return;
    }
    const int zt = c->szt;
    if (w == 2) {
        if (isk && bits) {
            so_val(c, l, 2);
            so_bit16k(c, op, k);
        } else if (isk && (op != 0)) {
            so_val(c, l, 2);
            so_addk(c, ((op == SO_ADC) ? (int32_t)k : -(int32_t)k));
        } else if (isk && (k < 256u)) {
            so_val(c, l, 2);
            so_ldy(c, (int)k);
            so_rt(c, SR_MULK);
        } else if (op == 0) {
            so_two(c, l, r);
            so_rt(c, SR_MUL16);
        } else {
            (void)so_pair(c, l, r, 2, comm, &o);
            so_carry(c, op);
            so_by(c, op, &o, 0);
            if ((o.k >= 3) && (o.size < 2) && (op != SO_AND)) { // 上は桁上がりだけ
                if (op == SO_ADC) {
                    s2(c, OP_BCC, 1);
                    s1(c, 0xE8u);
                } else if (op == SO_SBC) {
                    s2(c, OP_BCS, 1);
                    s1(c, 0xCAu);
                }
            } else {
                s1(c, 0xA8u); // TAY
                s1(c, 0x8Au);
                so_by(c, op, &o, 1);
                s1(c, 0xAAu);
                s1(c, 0x98u);
            }
        }
    } else if (isk && (op == SO_ADC) && (k == 1)) {
        so_val(c, l, 4);
        so_rt(c, SR_INC32);
    } else if (isk && (op == SO_AND) && (k <= 0xFFFFu)) { // 上は 0 になる
        so_val(c, l, 2);
        so_bit16k(c, op, k);
        so_rt(c, SR_EXT0);
    } else {
        (void)so_quad(c, l, r, comm);
        so_rt(c, ((op == SO_ADC) ? SR_ADD32 : ((op == SO_SBC) ? SR_SUB32
                  : ((op == SO_AND) ? SR_AND32 : ((op == SO_ORA) ? SR_OR32
                     : ((op == SO_EOR) ? SR_XOR32 : SR_MUL32))))));
    }
    c->szt = zt;
    so_fit(c, w, want, sgcc_is_uns(n->ty));
}

// ---- 代入 ----
static void so_to(t6502_ctx_t *c, const sgcc_node_t *n, const sgcc_type_t *t) { // 型 t の値に
    if (!sgcc_is_int(t)) {
        so_val(c, n, 2);
    } else if ((t->kind == TY_BOOL) && (!((n->ty != NULL) && (n->ty->kind == TY_BOOL)))) {
        so_truth(c, n, 1);
    } else {
        so_val(c, n, t->size);
    }
}

// 何度も触れる場所。Y か、PTR と Y に番地を入れる
typedef struct {
    so_op_t o; // k が 4 なら PTR から
    int y;     // PTR からの差
    int now;   // いまの Y（分からなければ -1）
} so_am_t;

static void so_am(t6502_ctx_t *c, const sgcc_node_t *lv, int size, so_am_t *m) {
    const sgcc_node_t *e = NULL;
    int add = 0;
    m->now = -1;
    m->y = 0;
    if (so_idx(c, lv, &m->o, &e, &add)) {
        so_idx_y(c, e, add);
        return;
    }
    m->o = (so_op_t){4, 2, ZP_PTR, NULL};
    so_ea(c, lv, size, &m->y);
    so_stz(c, ZP_PTR, 2);
}
static void so_am_op(t6502_ctx_t *c, int op, so_am_t *m, int i) {
    if (m->o.k == 5) {
        so_by(c, op, &m->o, i);
        return;
    }
    if (m->now != (m->y + i)) {
        if ((m->now >= 0) && ((m->now + 1) == (m->y + i))) s1(c, 0xC8u); // INY
        else if ((m->now >= 0) && ((m->now - 1) == (m->y + i))) s1(c, 0x88u); // DEY
        else so_ldy(c, (m->y + i));
        m->now = (m->y + i);
    }
    sz(c, (uint32_t)(op + 0x10), ZP_PTR);
}

// x = x op k の形のうち、短く書けるもの（値は要らないとき）
static bool so_rmw(t6502_ctx_t *c, const sgcc_node_t *lv, const sgcc_node_t *r) {
    const int sz1 = lv->ty->size;
    if (lv->ty->kind == TY_BOOL) return false;
    r = sgcc_narrow(r, sz1);
    const int op = so_op(r->kind);
    if (op == 0) return false;
    const sgcc_node_t *a = sgcc_narrow(r->lhs, sz1);
    const sgcc_node_t *b = sgcc_narrow(r->rhs, sz1);
    if (so_comm(r->kind) && (!sgcc_same(a, lv))) {
        const sgcc_node_t *t = a;
        a = b;
        b = t;
    }
    if ((!sgcc_same(a, lv)) || (!sgcc_no_side(lv))) return false;
    so_op_t o;
    so_op_t k;
    so_am_t m;
    int y = 0;
    const bool st = so_static(c, lv, &o);
    const bool simple = so_opnd(c, b, sz1, &k);
    const bool isk = (simple && (k.k == 1));
    int32_t v = 0;
    if (isk) v = ((op == SO_SBC) ? -k.v : k.v);
    if ((op != SO_ADC) && (op != SO_SBC)) v = 0;
    if (sz1 == 1) v = (int8_t)v;
    if (sz1 == 2) v = (int16_t)v;
    if (st) {
        o.k = 3;
        o.size = (uint8_t)sz1;
        if ((sz1 == 1) && ((v == 1) || (v == -1))) {
            s1(c, ((v == 1) ? 0xEEu : 0xCEu)); // INC / DEC
            so_abs(c, &o, 0);
            return true;
        }
        if ((sz1 == 2) && (v == 1)) {
            s1(c, 0xEEu);
            so_abs(c, &o, 0);
            s2(c, OP_BNE, 3);
            s1(c, 0xEEu);
            so_abs(c, &o, 1);
            return true;
        }
        if ((sz1 == 2) && (v == -1)) {
            so_by(c, SO_LDA, &o, 0);
            s2(c, OP_BNE, 3);
            s1(c, 0xCEu);
            so_abs(c, &o, 1);
            s1(c, 0xCEu);
            so_abs(c, &o, 0);
            return true;
        }
        if ((sz1 == 2) && (v > -256) && (v < 256) && (v != 0)) {
            so_carry(c, ((v > 0) ? SO_ADC : SO_SBC));
            so_by(c, SO_LDA, &o, 0);
            s2(c, ((v > 0) ? 0x69u : 0xE9u), (uint32_t)((v > 0) ? v : -v));
            so_by(c, SO_STA, &o, 0);
            s2(c, ((v > 0) ? OP_BCC : OP_BCS), 3);
            s1(c, ((v > 0) ? 0xEEu : 0xCEu));
            so_abs(c, &o, 1);
            return true;
        }
    }
    if ((sz1 == 4) && (v == 1)) {
        so_addr(c, lv);
        so_rt(c, SR_INCM32);
        return true;
    }
    if (st || (sz1 == 4)) return false;
    const int zt = c->szt;
    if (!simple) { // 先に求めて置いておく
        if (sgcc_has_call(lv) || (!so_tmp(c, sz1, &k))) return false;
        so_val(c, b, sz1);
        so_stz(c, k.v, sz1);
    }
    const sgcc_node_t *e = NULL;
    int add = 0;
    if ((sz1 == 2) && (v == 1) && (!so_idx(c, lv, &o, &e, &add))) {
        so_ea(c, lv, 2, &y);
        so_ldy(c, y);
        so_rt(c, SR_INCM16);
        return true;
    }
    so_am(c, lv, sz1, &m);
    if ((m.o.k == 5) && (sz1 == 1) && ((v == 1) || (v == -1))) {
        s1(c, 0x98u); // TYA
        s1(c, 0xAAu); // TAX
        s1(c, ((v == 1) ? 0xFEu : 0xDEu)); // INC / DEC 番地,X
        so_abs(c, &m.o, 0);
        return true;
    }
    so_carry(c, op);
    for (int i = 0; i < sz1; i++) {
        so_am_op(c, SO_LDA, &m, i);
        so_by(c, op, &k, i);
        so_am_op(c, SO_STA, &m, i);
    }
    c->szt = zt;
    return true;
}

// 決まった番地どうしの計算を、バイトごとに直に書く
static bool so_direct(t6502_ctx_t *c, so_op_t d, const sgcc_node_t *r, int size) {
    so_op_t a;
    so_op_t b;
    d.k = 3;
    d.size = (uint8_t)size;
    r = sgcc_narrow(r, size);
    if (so_opnd(c, r, size, &a) && (a.k == 1) && (size != 1)) { // 定数
        int kinds = 0;
        for (int i = 0; i < size; i++) {
            bool seen = false;
            for (int j = 0; j < i; j++) {
                seen = (seen || (((a.v >> (i * 8)) & 0xFF) == ((a.v >> (j * 8)) & 0xFF)));
            }
            if (!seen) kinds++;
        }
        if (kinds > 1) return false;
        if ((c->cpu == CPU_65C02) && (a.v == 0)) {
            for (int i = 0; i < size; i++) {
                s1(c, 0x9Cu); // STZ
                so_abs(c, &d, i);
            }
            return true;
        }
        s2(c, 0xA9u, (uint32_t)a.v);
        for (int i = 0; i < size; i++) so_by(c, SO_STA, &d, i);
        return true;
    }
    const int op = so_op(r->kind);
    if ((size != 2) || (op == 0) || (!so_opnd(c, r->lhs, size, &a)) ||
        (!so_opnd(c, r->rhs, size, &b))) return false;
    if (so_has(c, &a, 2)) return false; // レジスタにあるならそのほうが短い
    for (int i = 0; i < 2; i++) { // 下を書いてから上を読むので、1 バイトずれて重なるものは避ける
        const so_op_t *s = ((i == 0) ? &a : &b);
        if ((s->k != 3) || ((s->sym == NULL) != (d.sym == NULL))) continue;
        if ((s->sym != NULL) && (strcmp(s->sym, d.sym) != 0)) continue;
        if ((s->v != d.v) && (s->v > (d.v - 2)) && (s->v < (d.v + 2))) return false;
    }
    const bool bits = ((op != SO_ADC) && (op != SO_SBC));
    so_carry(c, op);
    for (int i = 0; i < size; i++) {
        const uint32_t k = (((uint32_t)b.v >> (i * 8)) & 0xFFu);
        const bool isk = (bits && (b.k == 1));
        if (isk && (op == SO_AND) && (k == 0)) {
            s2(c, 0xA9u, 0);
        } else if (isk && (k == ((op == SO_AND) ? 0xFFu : 0u))) {
            if ((a.k == 3) && (a.sym == d.sym) && (a.v == d.v)) continue;
            so_by(c, SO_LDA, &a, i);
        } else {
            so_by(c, SO_LDA, &a, i);
            so_by(c, op, &b, i);
        }
        so_by(c, SO_STA, &d, i);
    }
    return true;
}

// 整数の代入。want が 0 なら値は要らない。ほかは左辺の型の幅で残す
static void so_assign(t6502_ctx_t *c, const sgcc_node_t *n, int want) {
    const sgcc_node_t *lv = n->lhs;
    const sgcc_node_t *r = n->rhs;
    const sgcc_type_t *t = lv->ty;
    const int size = t->size;
    so_op_t d;
    so_op_t o;
    so_am_t m;
    const sgcc_node_t *e = NULL;
    int add = 0;
    int y = 0;
    if ((want == 0) && so_rmw(c, lv, r)) return;
    if (so_static(c, lv, &d)) {
        if ((want == 0) && (t->kind != TY_BOOL) && so_direct(c, d, r, size)) return;
        so_to(c, r, t);
        so_st(c, d, size);
        return;
    }
    const bool simple = ((t->kind != TY_BOOL) && so_opnd(c, r, size, &o));
    const bool calm = (sgcc_no_side(lv) && (!sgcc_has_call(lv)));
    if (size == 4) {
        so_to(c, r, t);
        if (so_keeps(lv)) {
            so_ea(c, lv, 4, &y);
        } else {
            so_rt(c, SR_PUSH32);
            so_ea(c, lv, 4, &y);
            so_rt(c, SR_POPR32);
        }
        so_rty(c, SR_ST32, y);
        return;
    }
    if (size == 1) {
        if (simple) {
            so_am(c, lv, 1, &m);
            so_by(c, SO_LDA, &o, 0);
        } else if (so_idx(c, lv, &m.o, &e, &add) && so_idx_light(c, e, add, &o)) {
            so_to(c, r, t);
            so_any(c, k_so_ldy, &o, 0);
        } else {
            so_to(c, r, t);
            s1(c, 0x48u);
            so_am(c, lv, 1, &m);
            s1(c, 0x68u);
        }
        so_am_op(c, SO_STA, &m, 0);
        return;
    }
    if (so_idx(c, lv, &d, &e, &add)) {
        if (!simple) {
            so_to(c, r, t);
            o = (so_op_t){4, 2, SO_VAL, NULL};
            if (calm) {
                so_stz(c, SO_VAL, 2);
            } else {
                s1(c, 0x48u);
                s1(c, 0x8Au);
                s1(c, 0x48u);
            }
        }
        so_idx_y(c, e, add);
        if ((!simple) && (!calm)) so_rt(c, SR_POPVAL);
        if ((want != 0) || (!simple) || (o.k != 1) || ((o.v & 0xFF) != ((o.v >> 8) & 0xFF))) {
            so_by(c, SO_LDA, &o, 1);
            so_by(c, SO_STA, &d, 1);
            if (want != 0) s1(c, 0xAAu);
        } else {
            s2(c, 0xA9u, (uint32_t)o.v);
            so_by(c, SO_STA, &d, 1);
            so_by(c, SO_STA, &d, 0);
            return;
        }
        so_by(c, SO_LDA, &o, 0);
        so_by(c, SO_STA, &d, 0);
        return;
    }
    if (simple) {
        so_ea(c, lv, 2, &y);
        so_stz(c, ZP_PTR, 2);
        so_ld(c, &o);
        so_ldy(c, y);
        so_rt(c, SR_ST16P);
        return;
    }
    so_to(c, r, t);
    if (calm) {
        so_stz(c, SO_VAL, 2);
        so_ea(c, lv, 2, &y);
    } else {
        s1(c, 0x48u);
        s1(c, 0x8Au);
        s1(c, 0x48u);
        so_ea(c, lv, 2, &y);
        so_rt(c, SR_POPVAL);
    }
    so_rty(c, SR_ST16, y);
}

static void so_copy(t6502_ctx_t *c, const sgcc_node_t *n, int want) { // 構造体など
    const int size = n->lhs->ty->size;
    so_op_t d;
    if (size <= 0) {
        so_void(c, n->rhs);
        if (want != 0) so_addr(c, n->lhs);
        return;
    }
    so_val(c, n->rhs, 2);
    if (so_static(c, n->lhs, &d)) {
        so_stz(c, SO_VAL, 2);
        so_ld(c, &d);
    } else if (sgcc_no_side(n->lhs) && (!sgcc_has_call(n->lhs))) {
        so_stz(c, SO_VAL, 2);
        so_addr(c, n->lhs);
    } else {
        s1(c, 0x48u);
        s1(c, 0x8Au);
        s1(c, 0x48u);
        so_addr(c, n->lhs);
        so_rt(c, SR_POPVAL);
    }
    if (size == 8) {
        so_rt(c, SR_COPY8);
    } else if (size <= 255) {
        so_ldy(c, (size - 1));
        so_rt(c, SR_COPYY);
    } else {
        so_ldy(c, (size & 0xFF));
        sz(c, 0x84u, (ZP_OP + 2));
        so_ldy(c, ((size >> 8) & 0xFF));
        sz(c, 0x84u, (ZP_OP + 3));
        so_rt(c, SR_COPYN);
    }
}

// ---- 呼び出し ----
static void so_pushr(t6502_ctx_t *c, int size) { // 値をハードウェアスタックへ
    if (size == 4) {
        so_rt(c, SR_PUSH32);
        return;
    }
    s1(c, 0x48u);
    if (size == 2) {
        s1(c, 0x8Au);
        s1(c, 0x48u);
    }
}

static void so_fast(t6502_ctx_t *c, const sgcc_node_t *n, sgcc_sfn_t *f) {
    const sgcc_obj_t *pl[16];
    const sgcc_node_t *al[16];
    sgcc_node_t rv;
    so_op_t late[16];
    uint8_t how[16]; // 0 = もう入れた、1 = 積んである、2 = あとで読む
    int np = 0;
    int na = 0;
    bool any = false;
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
        t6502_err(c->diag, n->line, "6502: internal error (argument count)");
        return;
    }
    so_op_t d = {3, 2, 0, c->zname[f - c->plan->f].frame};
    for (int i = (np - 1); i >= 1; i--) {
        const sgcc_obj_t *p = pl[np - 1 - i]; // params は逆順
        const int size = param_size(c, p->ty, n->line);
        bool later = false;
        for (int j = 0; j < i; j++) later = (later || sgcc_has_call(al[j]));
        how[i] = 0;
        if (later) { // あとの引数を求めると、置き場が書き替わるかもしれない
            any = true;
            if ((p->ty->kind != TY_BOOL) && so_opnd(c, al[i], size, &late[i]) &&
                (late[i].k != 3)) {
                how[i] = 2;
                continue;
            }
            so_to(c, al[i], p->ty);
            so_pushr(c, size);
            how[i] = 1;
            continue;
        }
        d.v = p->offset;
        if ((p->ty->kind != TY_BOOL) && so_direct(c, d, al[i], size)) continue;
        so_to(c, al[i], p->ty);
        so_st(c, d, size);
    }
    if (np > 0) so_to(c, al[0], pl[np - 1]->ty);
    if (any) {
        s1(c, 0xA8u); // TAY（X はそのまま）
        for (int i = 1; i < np; i++) {
            const sgcc_obj_t *p = pl[np - 1 - i];
            const int size = param_size(c, p->ty, n->line);
            if (how[i] == 0) continue;
            d.v = p->offset;
            for (int k = 0; k < size; k++) {
                const int at = (((how[i] == 1) && (size == 2)) ? (1 - k) : k);
                if (how[i] == 1) s1(c, 0x68u); // PLA
                else so_by(c, SO_LDA, &late[i], at);
                d.size = 4;
                so_by(c, SO_STA, &d, at);
            }
        }
        s1(c, 0x98u);
    }
    so_jsr(c, 0x20u, c->zname[f - c->plan->f].fast, 0);
}

static bool so_builtin(t6502_ctx_t *c, const sgcc_node_t *n) { // レジスタで渡す組み込み
    static const struct { const char *name; uint8_t argc; uint8_t rt; } k_b[] = {
        {"putchar", 1, SR_PUTCHAR}, {"puts", 1, SR_PUTS}, {"strlen", 1, SR_STRLEN},
        {"strcmp", 2, SR_STRCMP}, {"strcpy", 2, SR_STRCPY}, {"memcpy", 3, SR_MEMCPY},
        {"memset", 3, SR_MEMSET}, {"memcmp", 3, SR_MEMCMP}, {"__sgcc_bdos", 2, SR_BDOS},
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
        if (na == 1) {
            so_val(c, al[0], 2);
            so_rt(c, k_b[i].rt);
            return true;
        }
        so_op_t o;
        const bool late = ((na == 3) && so_opnd(c, al[2], 2, &o));
        if ((na == 3) && (!late)) {
            so_val(c, al[2], 2);
            so_pushr(c, 2);
        }
        so_two(c, al[1], al[0]); // 2 つ目が OP、1 つ目が AX
        if (late) {
            for (int k = 0; k < 2; k++) {
                so_any(c, k_so_ldy, &o, k);
                sz(c, 0x84u, (ZP_OP + 2 + k));
            }
        } else if (na == 3) {
            s1(c, 0xA8u);
            for (int k = 1; k >= 0; k--) {
                s1(c, 0x68u);
                sz(c, 0x85u, (ZP_OP + 2 + k));
            }
            s1(c, 0x98u);
        }
        so_rt(c, k_b[i].rt);
        return true;
    }
    return false;
}

static void so_stacked(t6502_ctx_t *c, const sgcc_node_t *n, int want) { // 積んで渡す
    const sgcc_type_t *fty = call_func_type(n);
    const sgcc_node_t *al[16];
    const sgcc_type_t *at[16];
    int na = 0;
    int total = 0;
    so_op_t o;
    for (const sgcc_node_t *a = n->args; a != NULL; a = a->next) {
        if (na >= 16) {
            t6502_err(c->diag, n->line, "6502: too many arguments");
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
    if (ind && (!(so_opnd(c, n->lhs, 2, &o) && (o.size >= 2)))) {
        so_val(c, n->lhs, 2);
        so_pushr(c, 2);
        held = true;
    }
    for (int i = (na - 1); i >= 0; i--) {
        const int size = (sgcc_is_int(at[i]) ? at[i]->size : 2);
        so_to(c, al[i], at[i]);
        so_rt(c, ((size == 4) ? SR_PUSHR : ((size == 2) ? SR_PUSHAX : SR_PUSHA)));
        total += size;
    }
    if (n->ret_var != NULL) {
        sgcc_node_t rv;
        memset(&rv, 0, sizeof(rv));
        rv.kind = ND_VAR;
        rv.var = n->ret_var;
        rv.ty = n->ret_var->ty;
        so_addr(c, &rv);
        so_rt(c, SR_PUSHAX);
        total += 2;
    }
    if (ind) {
        if (held) {
            s1(c, 0x68u);
            s1(c, 0xAAu);
            s1(c, 0x68u);
        } else {
            so_ld(c, &o);
        }
        so_rt(c, SR_JPAX);
    } else {
        if ((!user_defines_func(c, n->func_name)) && is_builtin_name(n->func_name)) {
            mark_builtin(c, n->func_name);
        }
        so_jsr(c, 0x20u, n->func_name, 0);
    }
    if (total != 0) {
        s2(c, 0xA9u, (uint32_t)total);
        so_rt(c, SR_DROP);
    }
    if ((want != 0) && sgcc_is_int(n->ty)) so_fit(c, 4, n->ty->size, true);
}

static void so_call(t6502_ctx_t *c, const sgcc_node_t *n, int want) { // 戻り値の型の幅で残す
    if ((n->func_name != NULL) && (strcmp(n->func_name, "__sgcc_va_start") == 0)) {
        const so_op_t o = {3, 2, c->zva_off, c->zfsym};
        so_ld(c, &o);
        return;
    }
    const bool mem = ((n->ty != NULL) && (n->ty->kind != TY_VOID) && (!sgcc_is_int(n->ty)));
    if (mem && (n->ret_var == NULL)) {
        t6502_err(c->diag, n->line, "6502: missing hidden return storage");
        return;
    }
    sgcc_sfn_t *f = ((n->func_name != NULL) ? sgcc_plan_find(c->plan, n->func_name) : NULL);
    if ((f != NULL) && sgcc_plan_fast(f, n)) {
        so_fast(c, n, f);
    } else if (!((f == NULL) && (n->func_name != NULL) && so_builtin(c, n))) {
        so_stacked(c, n, want);
    } else if ((want != 0) && sgcc_is_int(n->ty)) { // 組み込みは AX で返す
        so_fit(c, 2, n->ty->size, sgcc_is_uns(n->ty));
    }
    if (mem && (want != 0)) {
        sgcc_node_t rv;
        memset(&rv, 0, sizeof(rv));
        rv.kind = ND_VAR;
        rv.var = n->ret_var;
        rv.ty = n->ret_var->ty;
        so_addr(c, &rv);
    }
}

// ---- 式 ----
static void so_cond(t6502_ctx_t *c, const sgcc_node_t *n, int want) {
    const int other = so_label(c);
    const int end = so_label(c);
    so_br(c, n->cond, false, other);
    for (int i = 0; i < 2; i++) {
        const sgcc_node_t *b = ((i == 0) ? n->then_br : n->else_br);
        if (i == 1) {
            so_jp(c, end);
            so_here(c, other);
        }
        if (want == 0) so_void(c, b);
        else so_val(c, b, want);
    }
    so_here(c, end);
}

static void so_void(t6502_ctx_t *c, const sgcc_node_t *n) {
    if ((n == NULL) || c->diag->has_error) return;
    switch (n->kind) {
    case ND_NUM: case ND_VAR:
        return;
    case ND_ADDR:
        if (!sgcc_no_side(n)) so_addr(c, n->lhs);
        return;
    case ND_ASSIGN:
        if (sgcc_is_int(n->lhs->ty)) so_assign(c, n, 0);
        else so_copy(c, n, 0);
        return;
    case ND_CALL:
        so_call(c, n, 0);
        return;
    case ND_COMMA:
        so_void(c, n->lhs);
        so_void(c, n->rhs);
        return;
    case ND_COND:
        so_cond(c, n, 0);
        return;
    case ND_CAST: case ND_NEG: case ND_BITNOT: case ND_LOGNOT:
        so_void(c, n->lhs);
        return;
    case ND_LOGAND: case ND_LOGOR: {
        const int end = so_label(c);
        so_br(c, n->lhs, (n->kind == ND_LOGOR), end);
        so_void(c, n->rhs);
        so_here(c, end);
        return;
    }
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_BITAND: case ND_BITOR: case ND_BITXOR:
    case ND_SHL: case ND_SHR: case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        so_void(c, n->lhs);
        so_void(c, n->rhs);
        return;
    case ND_STMT_EXPR:
        for (const sgcc_node_t *b = n->body; b != NULL; b = b->next) so_stmt(c, b);
        return;
    default:
        break;
    }
    if ((n->ty == NULL) || (n->ty->kind == TY_VOID)) return;
    so_val(c, n, (sgcc_is_int(n->ty) ? n->ty->size : 2));
}

static void so_val(t6502_ctx_t *c, const sgcc_node_t *n, int want) {
    if ((n == NULL) || c->diag->has_error) return;
    so_op_t o;
    if (so_opnd(c, n, want, &o)) {
        if (want == 4) so_ld4(c, &o);
        else if (want == 2) so_ld(c, &o);
        else so_lda(c, &o);
        return;
    }
    if (n->kind == ND_STMT_EXPR) { // 最後の式の値が全体の値
        for (const sgcc_node_t *b = n->body; b != NULL; b = b->next) {
            if ((b->next == NULL) && (b->kind == ND_EXPR_STMT)) so_val(c, b->lhs, want);
            else so_stmt(c, b);
        }
        return;
    }
    if (n->kind == ND_COMMA) {
        so_void(c, n->lhs);
        so_val(c, n->rhs, want);
        return;
    }
    const bool isint = sgcc_is_int(n->ty);
    const int ts = (isint ? n->ty->size : 2);
    const bool u = ((!isint) || sgcc_is_uns(n->ty));
    const int w = ((want < ts) ? want : ts);
    if (n->kind == ND_CALL) {
        so_call(c, n, want);
        so_fit(c, ts, want, u);
        return;
    }
    if (n->kind == ND_COND) {
        if ((want > 1) && sgcc_fits8(n)) {
            so_cond(c, n, 1);
            so_fit(c, 1, want, true);
        } else {
            so_cond(c, n, w);
            so_fit(c, w, want, u);
        }
        return;
    }
    if (n->kind == ND_ASSIGN) {
        if (sgcc_is_int(n->lhs->ty)) so_assign(c, n, ts);
        else so_copy(c, n, 2);
        so_fit(c, ts, want, u);
        return;
    }
    if (n->kind == ND_ADDR) {
        so_addr(c, n->lhs);
        so_fit(c, 2, want, true);
        return;
    }
    if (!isint) {
        if ((n->ty != NULL) && (n->ty->kind == TY_VOID)) so_void(c, n);
        else if (so_is_lv(n)) so_addr(c, n);
        else if (n->kind == ND_CAST) so_val(c, n->lhs, 2);
        else unsupported_type(c, n->ty, n->line);
        so_fit(c, 2, want, true);
        return;
    }
    switch (n->kind) {
    case ND_VAR: case ND_DEREF: case ND_MEMBER: case ND_CPART:
        if ((want > ts) && so_opnd(c, n, ts, &o)) {
            so_val(c, n, ts);
            so_fit(c, ts, want, u);
            return;
        }
        so_load(c, n, ts, want, u);
        return;
    case ND_CAST:
        if ((n->ty->kind == TY_BOOL) &&
            (!((n->lhs->ty != NULL) && (n->lhs->ty->kind == TY_BOOL)))) {
            so_truth(c, n->lhs, want);
            return;
        }
        so_val(c, n->lhs, w);
        so_fit(c, w, want, u);
        return;
    case ND_NEG: case ND_BITNOT: {
        const int k = (((ts < 2) && (want > 1)) ? 1 : w);
        so_val(c, n->lhs, k);
        if (k == 1) {
            s2(c, 0x49u, 0xFFu);
            if (n->kind == ND_NEG) so_op8k(c, SO_ADC, 1);
            c->zaz_at = c->img.len;
        } else if (k == 2) {
            so_rt(c, ((n->kind == ND_NEG) ? SR_NEG16 : SR_NOT16));
        } else {
            so_rt(c, ((n->kind == ND_NEG) ? SR_NEG32 : SR_NOT32));
        }
        so_fit(c, k, want, u);
        return;
    }
    case ND_LOGNOT: case ND_LOGAND: case ND_LOGOR:
    case ND_EQ: case ND_NE: case ND_LT: case ND_LE:
        so_truth(c, n, want);
        return;
    case ND_ADD: case ND_SUB: case ND_MUL: case ND_DIV: case ND_MOD:
    case ND_BITAND: case ND_BITOR: case ND_BITXOR: case ND_SHL: case ND_SHR:
        if ((ts == 1) && (want > 1)) {
            so_bin(c, n, 1);
            so_fit(c, 1, want, u);
        } else {
            so_bin(c, n, want);
        }
        return;
    default:
        t6502_err(c->diag, n->line, "6502: unsupported expression node %d", (int)n->kind);
        return;
    }
}

// ---- 文 ----
static bool so_enter(t6502_ctx_t *c, bool sw, int brk, int cont) {
    if (c->loop_depth >= 64) {
        t6502_err(c->diag, 0, "6502: too deeply nested loops");
        return false;
    }
    const int d = c->loop_depth++;
    c->frame_switch[d] = sw;
    c->zbrk[d] = brk;
    c->zcont[d] = cont;
    return true;
}

static void so_switch(t6502_ctx_t *c, const sgcc_node_t *n) {
    const int end = so_label(c);
    const bool isint = sgcc_is_int(n->cond->ty);
    const bool by = (isint && sgcc_fits8(n->cond));
    const int w = (by ? 1 : ((isint && (n->cond->ty->size == 4)) ? 4 : 2));
    int nc = 0;
    for (const sgcc_node_t *k = n->case_next; k != NULL; k = k->case_next) {
        if ((w != 1) || (((uint32_t)k->ival & 0xFFFFu) <= 255u)) nc++;
    }
    so_val(c, n->cond, w);
    const int def = ((n->default_case != NULL) ? so_key(c, NULL, n->default_case) : end);
    if ((w < 4) && (nc >= ((w == 1) ? 8 : 4)) && (nc <= ((w == 1) ? 84 : 63))) { // 表を引く
        so_rt(c, ((w == 1) ? SR_SW8 : SR_SW16));
        s1(c, (uint32_t)nc);
        for (const sgcc_node_t *k = n->case_next; k != NULL; k = k->case_next) {
            const uint32_t v = (uint32_t)k->ival;
            if ((w == 1) && ((v & 0xFFFFu) > 255u)) continue;
            s1(c, v);
            if (w == 2) s1(c, (v >> 8));
            so_item(c, 2, 0, so_key(c, NULL, k));
        }
        so_item(c, 2, 0, def);
        c->zdead_at = c->img.len;
    } else {
        for (const sgcc_node_t *k = n->case_next; k != NULL; k = k->case_next) {
            const uint32_t v = (uint32_t)k->ival;
            const int l = so_key(c, NULL, k);
            if (w == 1) {
                if ((v & 0xFFFFu) > 255u) continue;
                s2(c, 0xC9u, v);
            } else if (w == 2) {
                const int next = so_label(c);
                s2(c, 0xC9u, v);
                so_jc(c, OP_BNE, next);
                s2(c, 0xE0u, (v >> 8));
                so_jc(c, OP_BEQ, l);
                so_here(c, next);
                continue;
            } else {
                so_lea(c, (so_op_t){1, 4, (int32_t)v, NULL});
                so_rt(c, SR_CMP32);
            }
            so_jc(c, OP_BEQ, l);
        }
        so_jp(c, def);
    }
    if (!so_enter(c, true, end, 0)) return;
    so_stmt(c, n->then_br);
    c->loop_depth--;
    so_here(c, end);
}

static void so_loop(t6502_ctx_t *c, const sgcc_node_t *n) {
    const int top = so_label(c);
    const int next = so_label(c);
    const int test = so_label(c);
    const int end = so_label(c);
    if (n->init != NULL) so_stmt(c, n->init);
    if ((n->kind != ND_DO) && (n->cond != NULL)) so_jp(c, test);
    so_here(c, top);
    if (!so_enter(c, false, end, ((n->kind == ND_FOR) ? next : test))) return;
    so_stmt(c, n->then_br);
    c->loop_depth--;
    so_here(c, next);
    if (n->inc != NULL) so_void(c, n->inc);
    so_here(c, test);
    if (n->cond != NULL) so_br(c, n->cond, true, top);
    else so_jp(c, top);
    so_here(c, end);
}

static void so_ret(t6502_ctx_t *c) { // RTS。直前が JSR なら JMP にする
    if (so_dead(c)) return;
    if ((c->zcall_at != 0) && (c->zcall_at == c->img.len)) c->img.data[c->img.len - 3u] = 0x4Cu;
    else s1(c, 0x60u);
    c->zdead_at = c->img.len;
}

static void so_stmt(t6502_ctx_t *c, const sgcc_node_t *n) {
    if ((n == NULL) || c->diag->has_error) return;
    switch (n->kind) {
    case ND_BLOCK:
        for (const sgcc_node_t *s = n->body; s != NULL; s = s->next) so_stmt(c, s);
        return;
    case ND_EXPR_STMT:
        so_void(c, n->lhs);
        return;
    case ND_RETURN:
        if (n->lhs != NULL) {
            if (sgcc_is_int(c->cur_ret_ty)) so_to(c, n->lhs, c->cur_ret_ty);
            else so_void(c, n->lhs);
        }
        if (c->zbare) so_ret(c);
        else so_jp(c, 0);
        return;
    case ND_BREAK:
        if (c->loop_depth <= 0) {
            t6502_err(c->diag, n->line, "6502: break outside loop");
            return;
        }
        so_jp(c, c->zbrk[c->loop_depth - 1]);
        return;
    case ND_CONTINUE: {
        int d = (c->loop_depth - 1);
        while ((d >= 0) && c->frame_switch[d]) d--;
        if (d < 0) {
            t6502_err(c->diag, n->line, "6502: continue outside loop");
            return;
        }
        so_jp(c, c->zcont[d]);
        return;
    }
    case ND_LABEL:
        if (n->label_name != NULL) so_here(c, so_key(c, n->label_name, NULL));
        so_stmt(c, n->lhs);
        return;
    case ND_GOTO:
        if (n->label_name != NULL) so_jp(c, so_key(c, n->label_name, NULL));
        return;
    case ND_IF: {
        const int other = so_label(c);
        so_br(c, n->cond, false, other);
        so_stmt(c, n->then_br);
        if (n->else_br != NULL) {
            const int end = so_label(c);
            so_jp(c, end);
            so_here(c, other);
            so_stmt(c, n->else_br);
            so_here(c, end);
        } else {
            so_here(c, other);
        }
        return;
    }
    case ND_WHILE: case ND_DO: case ND_FOR:
        so_loop(c, n);
        return;
    case ND_SWITCH:
        so_switch(c, n);
        return;
    case ND_CASE: case ND_DEFAULT:
        so_here(c, so_key(c, NULL, n));
        so_stmt(c, n->lhs);
        return;
    default:
        t6502_err(c->diag, n->line, "6502: unsupported statement node %d", (int)n->kind);
        return;
    }
}

// ---- 飛び先を埋め、届くものを短い分岐に ----
static int so_before(const t6502_ctx_t *c, uint32_t at) { // at より前にある飛び越しの数
    int lo = 0;
    int hi = c->n_zoj;
    while (lo < hi) {
        const int m = ((lo + hi) / 2);
        if (c->zoj[m].at < at) lo = (m + 1);
        else hi = m;
    }
    return lo;
}

static uint32_t so_jlen(const so_j_t *j) { return ((j->kind == 2) ? 2u : (j->cond ? 5u : 3u)); }

static void so_relax(t6502_ctx_t *c, uint32_t start, int fx0, int nz0, int nm0,
                     const char *fname) {
    const int n = c->n_zoj;
    if (n == 0) return;
    const uint32_t len = (c->img.len - start);
    uint32_t *cut = (uint32_t *)calloc(((size_t)n + 1u), sizeof(uint32_t));
    uint8_t *old = (uint8_t *)malloc((len != 0) ? len : 1u);
    if ((cut == NULL) || (old == NULL)) {
        free(cut);
        free(old);
        t6502_err(c->diag, 0, "6502: out of memory");
        return;
    }
    memcpy(old, &c->img.data[start], len);
    for (int i = 0; i < n; i++) {
        so_j_t *j = &c->zoj[i];
        j->cond = (j->kind == 1);
        j->to = c->zol[j->label];
        if (j->to == 0xFFFFFFFFu) {
            t6502_err(c->diag, 0, "6502: undefined label in '%s'", fname);
            j->to = start;
        }
        j->now = (uint8_t)so_jlen(j);
    }
    for (int i = 0; (i + 1) < n; i++) { // 条件つきで次の JMP を飛び越すだけなら、1 つにする
        so_j_t *j = &c->zoj[i];
        so_j_t *k = &c->zoj[i + 1];
        if ((j->kind != 1) || (k->kind != 0) || (k->at != (j->at + 5u)) ||
            (j->to != (k->at + 3u))) continue;
        bool hit = false;
        for (int l = 0; (l < c->n_zol) && (!hit); l++) hit = (c->zol[l] == k->at);
        if (hit) continue;
        j->cc ^= 0x20u;
        j->to = k->to;
        k->now = 0;
        k->kind = 3; // 消した
    }
    for (int i = 0; i < n; i++) { // 飛び先がまた無条件の飛び越しなら、その先へ
        so_j_t *j = &c->zoj[i];
        for (int k = 0; k < 8; k++) {
            const int m = so_before(c, j->to);
            if ((m >= n) || (c->zoj[m].at != j->to) || (c->zoj[m].kind != 0) || (m == i)) break;
            j->to = c->zoj[m].to;
        }
        const uint32_t t = (j->to - start);
        if ((j->kind == 0) && (t < len) && (old[t] == 0x60u)) { // 飛び先が RTS
            const int m = so_before(c, j->to);
            if ((m >= n) || (c->zoj[m].at != j->to)) j->now = 1;
        }
    }
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < n; i++) {
            cut[i + 1] = (cut[i] + so_jlen(&c->zoj[i]) - c->zoj[i].now);
        }
        for (int i = 0; i < n; i++) {
            so_j_t *j = &c->zoj[i];
            if (j->kind >= 2) continue;
            const uint32_t at = (j->at - cut[i]);
            const uint32_t to = (j->to - cut[so_before(c, j->to)]);
            const int32_t d = ((int32_t)to - (int32_t)(at + 2u));
            int want = j->now;
            if ((to == (at + j->now)) && (j->now != 0)) want = 0;
            else if ((want > 2) && (d >= -126) && (d <= 126) &&
                     (j->cond || (c->cpu == CPU_65C02))) want = 2;
            if (want < j->now) { // 間は縮むだけ
                j->now = (uint8_t)want;
                again = true;
            }
        }
    }
    for (int i = fx0; i < c->n_fixes; i++) { // もう出した番地の場所を、縮んだ分だけ動かす
        const uint32_t d = cut[so_before(c, fix_at(c, i)->off)];
        fix_at(c, i)->off -= d;
        fix_at(c, i)->chunk_off -= d;
    }
    for (int i = nz0; i < c->n_zp; i++) c->zp_sites[i] -= cut[so_before(c, c->zp_sites[i])];
    for (int i = nm0; i < c->n_mem; i++) c->mem_sites[i] -= cut[so_before(c, c->mem_sites[i])];
    c->img.len = start;
    uint32_t from = start;
    for (int i = 0; i <= n; i++) {
        const uint32_t stop = ((i < n) ? c->zoj[i].at : (start + len));
        for (uint32_t k = from; k < stop; k++) s1(c, old[k - start]);
        if (i == n) break;
        const so_j_t *j = &c->zoj[i];
        from = (stop + so_jlen(j));
        const uint32_t to = (j->to - cut[so_before(c, j->to)]);
        if (j->now == 0) continue;
        if (j->now == 1) {
            s1(c, 0x60u);
        } else if ((j->now == 2) && (j->kind < 2)) {
            s1(c, (j->cond ? j->cc : 0x80u)); // BRA
            s1(c, (uint32_t)((int32_t)to - (int32_t)(c->img.len + 1u)));
        } else {
            if (j->cond) {
                s2(c, (j->cc ^ 0x20u), 3);
            }
            if (j->kind < 2) s1(c, 0x4Cu);
            emit_abs16(c, fname, (int32_t)(to - start));
        }
    }
    free(cut);
    free(old);
}

// ---- 関数 ----
// 局所変数の置き場所を決める（全部の関数で先に済ませる。呼ぶ側が相手の置き場を知るため）
static bool so_frame(t6502_ctx_t *c, int idx) {
    sgcc_sfn_t *f = &c->plan->f[idx];
    sgcc_obj_t *pl[16];
    so_name_t *z = &c->zname[idx];
    int np = 0;
    int off = 0;
    snprintf(z->frame, sizeof(z->frame), ".F%d", idx);
    snprintf(z->label, sizeof(z->label), ".zf%d", idx);
    z->fast = ((f->abi && f->fast) ? z->label : f->fn->name);
    if (f->old) return true;
    for (sgcc_obj_t *p = f->fn->params; p != NULL; p = p->next) {
        if (np >= 16) {
            t6502_err(c->diag, 0, "6502: function '%s' has too many parameters (max 16)",
                      f->fn->name);
            return false;
        }
        pl[np++] = p;
    }
    for (int i = (np - 1); i >= 0; i--) {
        const int size = param_size(c, pl[i]->ty, 0);
        if (size <= 0) return false;
        pl[i]->offset = off;
        off += size;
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
        const int size = alloc_type_size(c, v->ty, 0);
        if (size <= 0) return false;
        // 自分へ戻ってくる関数で、番地を使われるものはスタックの上に置く
        if (f->rec && (v->cg_taken || (!sgcc_is_int(v->ty)))) {
            v->cg_skip = true;
            v->offset = z->extra;
            z->extra += size;
        } else {
            v->offset = off;
            off += size;
        }
        if ((off > 60000) || (z->extra > 60000)) {
            t6502_err(c->diag, 0, "6502: function '%s' frame is too large", f->fn->name);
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

static void so_res(t6502_ctx_t *c, int size) { // 結果を作業場へ（4 バイトはもうある）
    if ((size != 0) && (size != 4) && (!so_dead(c))) so_stz(c, ZP_RES, size);
}

static void so_function(t6502_ctx_t *c, int idx) {
    sgcc_sfn_t *f = &c->plan->f[idx];
    sgcc_obj_t *fn = f->fn;
    const so_name_t *z = &c->zname[idx];
    const int rs = ((sgcc_is_int((fn->ty != NULL) ? fn->ty->ret_ty : NULL))
                        ? fn->ty->ret_ty->size : 0);
    const bool both = (f->abi && f->fast);
    const bool thunk = (both && ((z->args != 0) || ((rs != 0) && (rs != 4))));
    const so_op_t slot = {2, 2, 0, z->frame};
    const sgcc_obj_t *a0 = fn->params; // params は逆順なので、最後が 1 つ目
    while ((a0 != NULL) && (a0->next != NULL)) a0 = a0->next;
    c->n_zol = 0;
    c->n_zoj = 0;
    c->n_zok = 0;
    c->loop_depth = 0;
    c->szt = SO_POOL;
    so_forget(c);
    c->cur_fn = fn;
    c->cur_ret_ty = ((fn->ty != NULL) ? fn->ty->ret_ty : NULL);
    c->zfsym = z->frame;
    c->zfp_off = z->fp;
    c->zva_off = z->va;
    fn->sym_addr = c->img.len;
    sym_define(c, fn->name, c->img.len);
    const int a0s = ((a0 != NULL) ? param_size(c, a0->ty, 0) : 0);
    const int ent = ((a0s == 0) ? 0 : ((a0s == 4) ? 7 : (a0s * 3))); // 1 つ目をしまう命令
    if (thunk) {
        if (z->args != 0) {
            so_rt(c, SR_ARGS);
            so_abs(c, &slot, 0);
            s1(c, (uint32_t)z->args);
        }
        const bool tail = ((rs == 0) || (rs == 4));
        so_jsr(c, (tail ? 0x4Cu : 0x20u), z->fast, ent);
        if (!tail) {
            so_res(c, rs);
            s1(c, 0x60u);
        }
    }
    if (both) sym_define(c, z->label, c->img.len);
    const uint32_t start = c->img.len;
    const int fx0 = c->n_fixes;
    const int nz0 = c->n_zp;
    const int nm0 = c->n_mem;
    (void)so_label(c); // 0 番は出口
    c->zbare = (thunk || (rs == 0) || (rs == 4) || (!f->abi));
    if (f->rec) {
        c->zbare = false;
        so_rt(c, SR_ENTER);
        so_abs(c, &slot, 0);
        s1(c, (uint32_t)f->size); s1(c, ((uint32_t)f->size >> 8));
        s1(c, (uint32_t)z->extra); s1(c, ((uint32_t)z->extra >> 8));
        s1(c, (uint32_t)z->args);
    } else if (f->abi && (!thunk)) {
        if (z->args != 0) {
            so_rt(c, SR_ARGS);
            so_abs(c, &slot, 0);
            s1(c, (uint32_t)z->args);
        }
        if ((fn->ty != NULL) && fn->ty->is_variadic) {
            so_op_t va = slot;
            va.v = z->va;
            sz(c, 0xA5u, ZP_SP);
            sz(c, 0xA6u, (ZP_SP + 1));
            so_addk(c, z->args);
            so_st(c, va, 2);
        }
    } else if (a0s != 0) {
        so_st(c, slot, a0s);
    }
    so_forget(c); // 引数の入り口では、途中から入ってくることがある
    so_stmt(c, fn->body);
    if (c->zbare) {
        so_ret(c);
    } else {
        so_here(c, 0);
        so_res(c, rs);
        if (f->rec) {
            const so_op_t me = {2, 2, 3, fn->name};
            so_ld(c, &me);
            so_rt(c, SR_LEAVE);
        }
        c->zdead_at = 0;
        so_ret(c);
    }
    if (!c->diag->has_error) {
        so_relax(c, start, fx0, nz0, nm0, (both ? z->label : fn->name));
    }
}

// ---- 補助ルーチンと置き場 ----
static void so_emit_rt(t6502_ctx_t *c) {
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < SR_N; i++) {
            if (((c->zneed[i >> 5] >> (i & 31)) & 1u) == 0) continue;
            for (int k = 0; k < 4; k++) {
                const int d = k_so_rt[i].dep[k];
                if ((d == SR_N) || (((c->zneed[d >> 5] >> (d & 31)) & 1u) != 0)) continue;
                c->zneed[d >> 5] |= (1u << (d & 31));
                again = true;
            }
        }
    }
    c->asm_zp = true;
    for (int i = 0; (i < SR_N) && (!c->diag->has_error); i++) {
        if (((c->zneed[i >> 5] >> (i & 31)) & 1u) == 0) continue;
        sym_define(c, k_so_rt[i].name, c->img.len);
        emit_inline_asm_6502(c, k_so_rt[i].text, 0);
    }
    c->asm_zp = false;
    if (c->n_zk > 0) {
        sym_define(c, ".zk", c->img.len);
        for (int i = 0; i < c->n_zk; i++) {
            for (int k = 0; k < 4; k++) s1(c, (c->zk[i] >> (k * 8)));
        }
    }
}

static void so_emit_bss(t6502_ctx_t *c) {
    const int total = sgcc_plan_layout(c->plan);
    if (total == 0) return;
    const int ch = chunk_begin(c, ".bss", "__t6502_frames", 1, c->img.len);
    const uint32_t base = c->img.len;
    for (int i = 0; i < c->plan->n; i++) {
        if (!c->plan->f[i].old) {
            sym_define(c, c->zname[i].frame, (base + (uint32_t)c->plan->f[i].base));
        }
    }
    for (int i = 0; i < total; i++) s1(c, 0);
    chunk_end(c, ch);
}

static bool so_begin(t6502_ctx_t *c, const char *const *names, int n, const char *entry) {
    c->plan = sgcc_plan_new(c->unit, names, n, c->object_mode, entry);
    c->zname = (so_name_t *)calloc(((size_t)n + 1u), sizeof(*c->zname));
    if ((c->plan == NULL) || (c->zname == NULL)) {
        t6502_err(c->diag, 0, "6502: out of memory");
        return false;
    }
    for (int i = 0; i < c->plan->n; i++) {
        if (!so_frame(c, i)) return false;
    }
    return true;
}

static void so_free(t6502_ctx_t *c) {
    sgcc_plan_free(c->plan);
    free(c->zname);
    free(c->zol);
    free(c->zoj);
    free(c->zok);
    free(c->zk);
}
