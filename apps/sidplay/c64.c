// C64 の環境（SPEC_sidplay.md §5.1）。64KB の RAM と、init / play の呼び出し。
// 2026-11-22: 2SID / 3SID（左右と中央）、RSID の CIA1 / CIA2 と VIC のラスタ割り込み。
//
// C64 の ROM は持たない。$A000〜$BFFF と $E000〜$FFFF は、読み込んだデータに掛からない所だけ
// 0x60（RTS）で埋め、KERNAL の割り込みの入口・出口と NMI の入口だけ自分で書く（Commodore の ROM の写しではない）。
// RSID の曲は init が割り込みを仕掛けて戻るので、そのあとは 1 標本ごとに CPU を進める（continuous）。
#include "c64.h"

#include <stdio.h>
#include <string.h>

static bool in_io(uint16_t a) {
    return (((a >= 0xD000u) && (a < 0xE000u)));
}

static int sid_for(c64_t *c, uint16_t a) {
    for (unsigned i = 0; (i < c->nsid); (i++)) {
        const uint16_t b = c->sid_addr[i];
        if (((a >= b) && (a < (uint16_t)(b + 0x20u))))
            return (int)i;
    }
    return -1;
}

// ---- CIA 6526（タイマー A / B と割り込みだけ。TOD・シリアル・CNT は持たない）----
static bool cia_irq(const c64_cia_t *ci) {
    return ((((ci->icr & ci->imask) & 0x1Fu) != 0));
}

static bool cia_tick(c64_cia_t *ci) {
    bool uf = false;
    if ((ci->cra & 0x01u)) {
        if ((ci->ta == 0)) {
            ci->ta = ci->la;
            ci->icr |= 0x01u;
            uf = true;
            if ((ci->cra & 0x08u))
                ci->cra &= (uint8_t)(~0x01u); // one-shot
        } else
            ci->ta--;
    }
    if ((ci->crb & 0x01u)) {
        const bool count =
            (((ci->crb & 0x20u) ? uf
                                : true)); // bit5 = タイマー A の下がりで数える
        if (count) {
            if ((ci->tb == 0)) {
                ci->tb = ci->lb;
                ci->icr |= 0x02u;
                if ((ci->crb & 0x08u))
                    ci->crb &= (uint8_t)(~0x01u);
            } else
                ci->tb--;
        }
    }
    return uf;
}

static uint8_t cia_rd(c64_cia_t *ci, unsigned r) {
    switch ((r & 0x0Fu)) {
    case 0x04:
        return (uint8_t)(ci->ta & 0xFFu);
    case 0x05:
        return (uint8_t)(ci->ta >> 8);
    case 0x06:
        return (uint8_t)(ci->tb & 0xFFu);
    case 0x07:
        return (uint8_t)(ci->tb >> 8);
    case 0x0D: {
        const bool irq = cia_irq(ci);
        const uint8_t v = ci->icr;
        ci->icr = 0; // 読むと旗が消える
        return (uint8_t)(v | (irq ? 0x80u : 0u));
    }
    case 0x0E:
        return (uint8_t)(ci->cra & (~0x10u));
    case 0x0F:
        return (uint8_t)(ci->crb & (~0x10u));
    default:
        return ci->port[(r & 3u)];
    }
}

static void cia_wr(c64_cia_t *ci, unsigned r, uint8_t v) {
    switch ((r & 0x0Fu)) {
    case 0x04:
        ci->la = (uint16_t)((ci->la & 0xFF00u) | v);
        ci->ta = ci->la;
        break;
    case 0x05:
        ci->la = (uint16_t)((ci->la & 0x00FFu) | ((uint16_t)v << 8));
        ci->ta = ci->la;
        break;
    case 0x06:
        ci->lb = (uint16_t)((ci->lb & 0xFF00u) | v);
        ci->tb = ci->lb;
        break;
    case 0x07:
        ci->lb = (uint16_t)((ci->lb & 0x00FFu) | ((uint16_t)v << 8));
        ci->tb = ci->lb;
        break;
    case 0x0D:
        if ((v & 0x80u))
            ci->imask |= (uint8_t)(v & 0x1Fu);
        else
            ci->imask &= (uint8_t)(~(v & 0x1Fu));
        break;
    case 0x0E:
        ci->cra = (uint8_t)(v & (~0x10u));
        if ((v & 0x10u))
            ci->ta = ci->la; // force load
        break;
    case 0x0F:
        ci->crb = (uint8_t)(v & (~0x10u));
        if ((v & 0x10u))
            ci->tb = ci->lb;
        break;
    default:
        ci->port[(r & 3u)] = v;
        break;
    }
}

// ---- VIC-II（$D011 / $D012 / $D019 / $D01A とラスタだけ）----
static void c64_update_irq(c64_t *c);

static uint8_t vic_rd(c64_t *c, uint16_t a) {
    const unsigned r = ((a & 0x3Fu));
    switch (r) {
    case 0x11:
        return (uint8_t)((c->vic[r] & 0x7Fu) |
                         ((c->raster & 0x100u) ? 0x80u : 0u));
    case 0x12:
        return (uint8_t)(c->raster & 0xFFu);
    case 0x19: {
        uint8_t v = (uint8_t)(c->vic_irq & 0x0Fu);
        if ((v & c->vic_imask))
            v |= 0x80u;
        return (uint8_t)(v | 0x70u);
    }
    case 0x1A:
        return (uint8_t)(c->vic_imask | 0xF0u);
    default:
        return c->vic[r];
    }
}

static void vic_wr(c64_t *c, uint16_t a, uint8_t v) {
    const unsigned r = ((a & 0x3Fu));
    switch (r) {
    case 0x19:
        c->vic_irq &= (uint8_t)(~(v & 0x0Fu));
        break; // 1 を書いた旗を消す
    case 0x1A:
        c->vic_imask = (uint8_t)(v & 0x0Fu);
        break;
    default:
        c->vic[r] = v;
        break;
    }
    c64_update_irq(c);
}

static void c64_update_irq(c64_t *c) {
    const bool irq = ((cia_irq((&c->cia[0])) ||
                       (((c->vic_irq & c->vic_imask) & 0x0Fu) != 0)));
    cpu6502_set_irq((&c->cpu), irq);
    const bool nmi = cia_irq((&c->cia[1]));
    if ((nmi && (!c->cia2_nmi)))
        cpu6502_nmi((&c->cpu));
    c->cia2_nmi = nmi;
}

static void c64_advance(c64_t *c, uint32_t cycles) {
    while ((cycles--)) {
        (void)cia_tick((&c->cia[0]));
        (void)cia_tick((&c->cia[1]));
        if (((++c->raster_cycle) >= c->cycles_per_line)) {
            c->raster_cycle = 0;
            if (((++c->raster) >= c->lines))
                c->raster = 0;
            const uint16_t cmp =
                (uint16_t)(c->vic[0x12] |
                           ((uint16_t)(c->vic[0x11] & 0x80u) << 1));
            if ((((c->raster & 0x1FFu) == cmp) && (c->vic_imask & 0x01u)))
                c->vic_irq |= 0x01u;
        }
    }
    c64_update_irq(c);
}

// ---- バス ----
static uint8_t c64_rd(void *ctx, uint16_t a) {
    c64_t *c = ctx;
    if ((in_io(a) && (c->ram[1] & 0x04u))) { // $01 の bit2 = I/O を見る
        const int si = sid_for(c, a);
        if ((si >= 0))
            return sid_read((&c->sid[si]), (uint16_t)(a & 0x1Fu));
        if (((a >= 0xD800u) && (a < 0xDC00u)))
            return c->ram[a]; // 色 RAM は RAM
        if (((a >= 0xDC00u) && (a < 0xDD00u)))
            return cia_rd((&c->cia[0]), (a & 0x0Fu));
        if (((a >= 0xDD00u) && (a < 0xDE00u)))
            return cia_rd((&c->cia[1]), (a & 0x0Fu));
        if ((a < 0xD400u))
            return vic_rd(c, a);
        return 0; // SID の無い番地・未使用の I/O
    }
    return c->ram[a];
}

static void c64_wr(void *ctx, uint16_t a, uint8_t v) {
    c64_t *c = ctx;
    if ((in_io(a) && (c->ram[1] & 0x04u))) {
        const int si = sid_for(c, a);
        if ((si >= 0)) {
            sid_write((&c->sid[si]), (uint16_t)(a & 0x1Fu), v);
            return;
        }
        if (((a >= 0xD800u) && (a < 0xDC00u))) {
            c->ram[a] = v;
            return;
        }
        if (((a >= 0xDC00u) && (a < 0xDD00u))) {
            cia_wr((&c->cia[0]), (a & 0x0Fu), v);
            c64_update_irq(c);
            return;
        }
        if (((a >= 0xDD00u) && (a < 0xDE00u))) {
            cia_wr((&c->cia[1]), (a & 0x0Fu), v);
            c64_update_irq(c);
            return;
        }
        if ((a < 0xD400u)) {
            vic_wr(c, a, v);
            return;
        }
        return;
    }
    c->ram[a] = v;
}

// ---- ROM の代わりの差し替え ----
static bool covered(const sid_file_t *f, uint32_t a, uint32_t n) {
    return (((a >= f->load) && ((a + n) <= ((uint32_t)f->load + f->data_len))));
}

static void poke(c64_t *c, const sid_file_t *f, uint16_t a, const uint8_t *p,
                 unsigned n) {
    if ((!covered(f, a, n)))
        memcpy((c->ram + a), p, n);
}

static void fill(c64_t *c, const sid_file_t *f, uint16_t a, unsigned n,
                 uint8_t v) {
    for (unsigned i = 0; (i < n); (i++))
        if ((!covered(f, (uint32_t)(a + i), 1)))
            c->ram[(a + i)] = v;
}

// KERNAL の IRQ / NMI の入口と出口（Commodore の ROM の写しではなく、必要な数バイトだけ）。
static const uint8_t irq_entry[] = {
    0x48, 0x8A, 0x48, 0x98, 0x48, // PHA / TXA / PHA / TYA / PHA
    0x6C, 0x14, 0x03              // JMP ($0314)
};
static const uint8_t irq_exit[] = {
    0xAD, 0x0D, 0xDC,                  // LDA $DC0D（CIA1 の旗を消す）
    0xAD, 0x0D, 0xDD,                  // LDA $DD0D（CIA2）
    0x68, 0xA8, 0x68, 0xAA, 0x68, 0x40 // PLA / TAY / PLA / TAX / PLA / RTI
};
static const uint8_t irq_rti_only[] = {
    0x68, 0xA8, 0x68,
    0xAA, 0x68, 0x40 // PLA / TAY / PLA / TAX / PLA / RTI ($EA81 / $FEBC)
};
static const uint8_t nmi_entry[] = {
    0x48, 0x8A, 0x48, 0x98, 0x48, // PHA / TXA / PHA / TYA / PHA
    0xAD, 0x0D, 0xDD,             // LDA $DD0D
    0x6C, 0x18, 0x03              // JMP ($0318)
};
static const uint8_t stub_ret0[] = {
    0xA9, 0x00, 0x18, 0x60}; // LDA #$00 / CLC / RTS ($FFE4 GETIN, $FFCF CHRIN)
static const uint8_t stub_stop[] = {
    0xA9, 0xFF, 0x60}; // LDA #$FF / RTS ($FFE1 STOP: Z=0 = not pressed)

// RSID で init==0（BASIC 起動型: $0801 に "10 SYS <addr>" がある）の開始番地を取り出す（BASIC ROM を使わない）
static uint16_t parse_basic_sys(const uint8_t *ram) {
    uint16_t p = 0x0801u;
    for (int lines = 0; (((lines < 16) && (p >= 0x0801u)) && (p < 0x9F00u));
         (lines++)) {
        const uint16_t next =
            (uint16_t)(ram[p] | ((uint16_t)ram[(p + 1)] << 8));
        if ((next == 0))
            break;
        uint16_t q = (uint16_t)(p + 4u); // next(2) + lineno(2) を飛ばす
        while (((q < 0x9FF0u) && (ram[q] != 0))) {
            if ((ram[q] == 0x9Eu)) { // BASIC トークン SYS
                q++;
                while (((q < 0x9FF0u) && ((ram[q] == ' ') || (ram[q] == '('))))
                    q++;
                uint32_t addr = 0;
                bool any = false;
                while (
                    (((q < 0x9FF0u) && (ram[q] >= '0')) && (ram[q] <= '9'))) {
                    addr = (((addr * 10u) + (uint32_t)(ram[q] - '0')));
                    any = true;
                    q++;
                }
                if (((any && (addr >= 0x0002u)) && (addr <= 0xFFFFu)))
                    return (uint16_t)addr;
            }
            q++;
        }
        p = next;
    }
    return 0;
}

static uint16_t install_kernal(c64_t *c, const sid_file_t *f, int clock_kind) {
    // 使われていない ROM の所は RTS で埋める（KERNAL / BASIC の関数を呼ぶ曲が、そのまま戻れるように）
    fill(c, f, 0xA000u, 0x2000u, 0x60);
    fill(c, f, 0xE000u, 0x1FFAu, 0x60);
    poke(c, f, 0xFF48u, irq_entry, sizeof irq_entry);
    poke(c, f, 0xEA31u, irq_exit, sizeof irq_exit);
    poke(c, f, 0xEA81u, irq_rti_only, sizeof irq_rti_only);
    poke(c, f, 0xFEBCu, irq_rti_only, sizeof irq_rti_only);
    poke(c, f, 0xFE43u, nmi_entry, sizeof nmi_entry);
    poke(c, f, 0xFFE4u, stub_ret0, sizeof stub_ret0);
    poke(c, f, 0xFFCFu, stub_ret0, sizeof stub_ret0);
    poke(c, f, 0xFFE1u, stub_stop, sizeof stub_stop);
    const uint8_t irq_lo = 0x48, irq_hi = 0xFF, nmi_lo = 0x43, nmi_hi = 0xFE;
    if ((!covered(f, 0xFFFAu, 2))) {
        c->ram[0xFFFA] = nmi_lo;
        c->ram[0xFFFB] = nmi_hi;
    }
    if ((!covered(f, 0xFFFEu, 2))) {
        c->ram[0xFFFE] = irq_lo;
        c->ram[0xFFFF] = irq_hi;
    }
    if ((!covered(f, 0x0314u, 2))) {
        c->ram[0x0314] = 0x31;
        c->ram[0x0315] = 0xEA;
    }
    if ((!covered(f, 0x0316u, 2))) {
        c->ram[0x0316] = 0x81;
        c->ram[0x0317] = 0xEA;
    }
    if ((!covered(f, 0x0318u, 2))) {
        c->ram[0x0318] = 0xBC;
        c->ram[0x0319] = 0xFE;
    }
    c->ram[0x02A6] = (uint8_t)((clock_kind == 2) ? 0x00 : 0x01); // PAL / NTSC

    // 割り込みだけで鳴る曲のための待ちの輪。データに掛からない所を選ぶ
    uint16_t idle = 0xFF00u;
    if (covered(f, idle, 3))
        idle = 0xFF10u;
    if (covered(f, idle, 3))
        idle = 0x033Cu;
    if (covered(f, idle, 3))
        idle = 0x03F0u;
    c->ram[idle] = 0x4C; // JMP idle
    c->ram[(idle + 1)] = (uint8_t)idle;
    c->ram[(idle + 2)] = (uint8_t)(idle >> 8);
    return idle;
}

// 呼び出しの戻り番地の番兵。RTS で 0xFFFF に戻る。
static void push_sentinel(c64_t *c) {
    c->ram[0x1FD] = 0xFF;
    c->ram[0x1FC] = 0xFE;
    c->cpu.sp = 0xFB;
}

bool c64_init(c64_t *c, uint8_t *ram, const sid_file_t *f, double rate,
              int model, int clock_kind, unsigned subtune, char *err,
              unsigned err_n) {
    memset(c, 0, sizeof *c);
    c->ram = ram;
    c->rate = rate;
    c->clock = (((clock_kind == 2) ? 1022727.0 : 985248.0));
    c->init = f->init;
    c->play = f->play;
    c->rsid = f->rsid;
    c->nsid = sidfile_sid_count(f);
    for (unsigned i = 0; (i < c->nsid); (i++)) {
        c->sid_addr[i] = sidfile_sid_addr(f, i);
        sid_init((&c->sid[i]), c->clock, rate,
                 ((i == 0) ? model : sidfile_model_n(f, i)));
    }
    c->cycles_per_line = (uint16_t)((clock_kind == 2) ? 65u : 63u);
    c->lines = (uint16_t)((clock_kind == 2) ? 263u : 312u);

    cpu6502_init((&c->cpu), c64_rd, c64_wr, c);
    for (unsigned p = 0; (p < 256); (p++)) {
        const bool io =
            (((p >= 0xD0u) &&
              (p <= 0xDFu))); // I/O は関数を通す（$D800 の色 RAM もここを通る）
        c->cpu.rd_page[p] = ((io ? NULL : (ram + (p * 256u))));
        c->cpu.wr_page[p] = ((io ? NULL : (ram + (p * 256u))));
    }

    memset(ram, 0, 65536);
    ram[0x01] = 0x37; // 既定のメモリの割り当て（I/O を見る）
    memcpy((ram + f->load), f->data, f->data_len);
    const uint16_t idle = install_kernal(c, f, clock_kind);

    if ((f->rsid &&
         ((c->init == 0) || ((f->load == 0x0801u) && (c->init == 0x0801u))))) {
        const uint16_t sys_addr = parse_basic_sys(ram);
        if (sys_addr)
            c->init = sys_addr;
    }
    if (((!f->play) && (!f->rsid)))
        snprintf(err, err_n, "play address is 0");

    c->cpu.a = (uint8_t)(subtune ? (subtune - 1) : 0);
    c->cpu.x = 0;
    c->cpu.y = 0;
    c->cpu.p = ((P_I | P_U));
    c->cpu.pc = c->init;
    c->cpu.sp = 0xFD;
    c->cpu.stop_pc = 0xFFFF;
    c->cpu.stop_pc_en = true;
    push_sentinel(c);
    (void)cpu6502_run((&c->cpu), 5000000);
    if (c->cpu.jam) {
        snprintf(err, err_n, "JAM in init at 0x%04X", c->cpu.pc);
        return false;
    }
    const bool returned = ((c->cpu.pc == 0xFFFF));

    c->continuous =
        ((c->play == 0)); // RSID は play が 0。PSID でも 0 なら同じ扱い
    if (c->continuous) {
        if (returned)
            c->cpu.pc = idle;
        c->cpu.stop_pc_en = false;
        c->cpu.p &=
            (uint8_t)(~P_I); // 割り込みを受ける（KERNAL の待ちの輪と同じ）
        c->cycle_acc = (double)c->cpu.cycles;
        c->frame_pos = 0.0;
        return true;
    }

    if ((!returned)) {
        snprintf(err, err_n, "init did not return (pc=0x%04X)", c->cpu.pc);
        return false;
    }
    c->cia_ta = c->cia[0].la;
    const bool cia = sidfile_song_is_cia(f, subtune);
    if ((cia && c->cia_ta))
        c->frame_hz = ((c->clock / (double)(c->cia_ta + 1u)));
    else
        c->frame_hz = ((c->clock / ((clock_kind == 2) ? 17095.0 : 19656.0)));
    if (((c->frame_hz < 20.0) || (c->frame_hz > 400.0)))
        c->frame_hz = ((c->clock / 19656.0));
    c->samples_per_frame = ((c->rate / c->frame_hz));
    c->frame_pos = 0.0;
    return true;
}

void c64_play(c64_t *c) {
    if (((c->continuous || (!c->play)) || c->jam))
        return;
    c->cpu.pc = c->play;
    c->cpu.sp = 0xFD;
    push_sentinel(c);
    c->cpu.stop_pc_en = true;
    const uint32_t used = cpu6502_run((&c->cpu), 20000);
    if ((used > c->play_cycles_max))
        c->play_cycles_max = used;
    if ((c->cpu.pc != 0xFFFF))
        c->play_overruns++;
    if (c->cpu.jam)
        c->jam = true;
    c->play_calls++;
}

static c64_stereo_t c64_mix(c64_t *c) {
    int32_t o[C64_MAX_SIDS] = {0, 0, 0};
    for (unsigned i = 0; (i < c->nsid); (i++))
        o[i] = sid_render((&c->sid[i]));
    c64_stereo_t s = {o[0], o[0]};
    if ((c->nsid == 2)) {
        s.l = o[0];
        s.r = o[1];
    } else if ((c->nsid >= 3)) {
        s.l = ((((2 * o[0]) + o[2]) / 3));
        s.r = ((((2 * o[1]) + o[2]) / 3));
    }
    return s;
}

c64_stereo_t c64_next_sample(c64_t *c) {
    if (c->continuous) {
        c->cycle_acc += ((c->clock / c->rate));
        while ((((double)c->cpu.cycles < c->cycle_acc) && (!c->jam))) {
            c64_update_irq(c);
            const uint64_t before = c->cpu.cycles;
            (void)cpu6502_run((&c->cpu),
                              1); // 命令 1 つ（IRQ を受けることもある）
            uint64_t d = ((c->cpu.cycles - before));
            if ((!d))
                d = 1;
            c64_advance(c, (uint32_t)d);
        }
    } else {
        if ((c->frame_pos <= 0.0)) {
            c64_play(c);
            c->frame_pos += c->samples_per_frame;
        }
        c->frame_pos -= 1.0;
    }
    return c64_mix(c);
}

void c64_set_mute(c64_t *c, int mask) {
    for (unsigned i = 0; (i < c->nsid); (i++))
        c->sid[i].mute_mask = mask;
}
