// VGM のチップの口（エンジンの内側、2026-11-07）。どれも 44.1kHz（VGM の時間の単位）の出力を mix（左, 右の int32）へ足す。
// 状態は vgm_alloc / vgm_free（vgm_engine.c が vgm_set_mem のつなぎ口へ向ける）から取る
#ifndef VGM_CHIPS_H
#define VGM_CHIPS_H
#include <stdbool.h>
#include <stdint.h>

#define VGM_RATE 44100u

#ifdef __cplusplus
extern "C" {
#endif

void *vgm_alloc(uint32_t bytes); // vgm_engine.c
void vgm_free(void *p);
void *vgm_alloc_fast(
    uint32_t
        bytes); // よく触るチップの状態（SRAM など。取れなければふつうの置き場）
void vgm_free_fast(void *p);

// 大きな PCM ROM の置き場（2026-11-13）。VGM のデータブロックは「宣言した ROM の大きさ」より
// ずっと小さいことが多い（C352 の Ridge Racer は 16MB のうち 47KB だけ）。丸ごと写すと置き場が
// 足りないので、データブロックをそのまま指す断片（start, len）を並べ、番地で引く。
#define VGM_ROM_SEGS 64
typedef struct {
    struct {
        uint32_t start, len;
        const uint8_t *data;
    } seg[VGM_ROM_SEGS];
    unsigned nseg, last;
    uint32_t size, mask;
} vgm_rom_t;
// 書き出しのときの「仮のポインタ」（2026-11-16）: VGM_VPTR_BASE + ファイルの中の位置。読むのは vgm_rom_read だけ（中身はページのキャッシュから）
#define VGM_VPTR_BASE 0xC0000000u
#define VGM_IS_VPTR(p)                                                         \
    ((uintptr_t)(p) - VGM_VPTR_BASE <                                          \
     0x10000000u) // 0xC0000000〜0xCFFFFFFF だけ（64 ビットのホストの本物のポインタを取り違えない）
uint8_t
vgm_page_byte(uint32_t off); // vgm_engine.c: ページのキャッシュから 1 バイト
bool vgm_rom_set(vgm_rom_t *r, uint32_t size, uint32_t start,
                 const uint8_t *data, uint32_t len);
uint8_t
vgm_rom_read(vgm_rom_t *r,
             uint32_t addr);     // 無い所は 0xFF（何も書いていない ROM と同じ）
void vgm_rom_free(vgm_rom_t *r); // 指しているだけなので、返す物は無い

// RF5C68 / RF5C164（vgm_rf5c.c）: i = 0 が RF5C68（VGM 0xB0・0xC1、頭 0x40）、1 が RF5C164（0xB1・0xC2、頭 0x6C）
bool vgm_rf5c_open(unsigned i, uint32_t clock);
void vgm_rf5c_write(unsigned i, uint8_t reg, uint8_t data);
void vgm_rf5c_mem(unsigned i, uint16_t offset,
                  uint8_t data); // 書き込みの窓（4KB）の中
void vgm_rf5c_ram(unsigned i, uint32_t addr, const uint8_t *data,
                  uint32_t len); // RAM の番地へそのまま
void vgm_rf5c_render(unsigned i, int32_t *mix, unsigned frames);
void vgm_rf5c_close(void);

// ymfm（vgm_ymfm.cpp）
bool vgm_opn_open(unsigned i,
                  uint32_t clock); // YM2203（i = 0, 1）。FM + SSG をモノラルで
void vgm_opn_write(unsigned i, uint8_t reg, uint8_t data);
void vgm_opn_render(unsigned i, int32_t *mix, unsigned frames);
void vgm_opn_set_ssg_pct(
    unsigned
        pct); // YM2203 内蔵 SSG の大きさ（%、100 = 元の大きさ。2026-11-08）
unsigned vgm_opn_ssg_pct(void);
bool vgm_opm_open(uint32_t clock); // YM2151
void vgm_opm_write(uint8_t reg, uint8_t data);
void vgm_opm_render(int32_t *mix, unsigned frames);
bool vgm_ssg_open(
    unsigned i,
    uint32_t clock); // YM2149 / AY-3-8910（i = 0 / 1。VGM の 0xA0 の bit7）
void vgm_ssg_write(unsigned i, uint8_t reg, uint8_t data);
void vgm_ssg_set_stereo(
    unsigned i,
    uint8_t
        mask); // VGM 0x31（bit0-5 = A/B/C の左右、bit6 = AY/YM2203、bit7 = 2 個目）
void vgm_ssg_render(
    int32_t *mix,
    unsigned frames); // 2 台とも同じ混ぜ場へ（1 ボイスにまとめる）
bool vgm_ym2612_open(
    unsigned i,
    uint32_t clock); // YM2612 / YM3438（i = 0, 1。1 はクロックの bit30）
void vgm_ym2612_write(unsigned i, unsigned port, uint8_t reg, uint8_t data);
void vgm_ym2612_dac(unsigned i,
                    uint8_t data); // VGM 0x8n・DAC ストリーム（DAC のデータ）
void vgm_ym2612_render(unsigned i, int32_t *mix, unsigned frames);
bool vgm_ym2610_open(uint32_t clock, bool is_b); // YM2610 / YM2610B
void vgm_ym2610_write(unsigned port, uint8_t reg, uint8_t data);
void vgm_ym2610_rom(uint8_t type, uint32_t rom_size, uint32_t start,
                    const uint8_t *data, uint32_t len);
void vgm_ym2610_render(int32_t *mix, unsigned frames);
bool vgm_ym2608_open(
    uint32_t clock); // YM2608（OPNA）。ADPCM-A は同梱のリズム ROM（テトリカ）
void vgm_ym2608_write(unsigned port, uint8_t reg, uint8_t data);
void vgm_ym2608_rom(uint8_t type, uint32_t rom_size, uint32_t start,
                    const uint8_t *data, uint32_t len);
void vgm_ym2608_render(int32_t *mix, unsigned frames);
bool vgm_ym3526_open(uint32_t clock); // YM3526（OPL）
void vgm_ym3526_write(uint8_t reg, uint8_t data);
void vgm_ym3526_render(int32_t *mix, unsigned frames);
bool vgm_ym3812_open(uint32_t clock); // YM3812（OPL2）
void vgm_ym3812_write(uint8_t reg, uint8_t data);
void vgm_ym3812_render(int32_t *mix, unsigned frames);
bool vgm_ymf262_open(uint32_t clock); // YMF262（OPL3）
void vgm_ymf262_write(unsigned port, uint8_t reg, uint8_t data);
void vgm_ymf262_render(int32_t *mix, unsigned frames);
void vgm_ymfm_close(void);
void vgm_ymfm_opl_close(void); // OPL 系（vgm_ymfm_opl.cpp、2026-11-13）
const void *vgm_ymfm_opl_state(unsigned which);
void vgm_ymfm_opm_close(void); // OPM 系（vgm_ymfm_opm.cpp、2026-11-27）
const void *vgm_ymfm_opm_state(void);
const void *vgm_ymfm_state(
    unsigned
        which); // 試し（-bench）: 0 = YM2203 #1, 1 = #2, 2 = YM2151, 3 = YM2149 #1, 4 = YM2612, 5 = YM2610, 6 = YM2149 #2, 7 = YM2608, 8 = YM3526, 9 = YM3812, 10 = YMF262

// SN76489（vgm_pcm.c）: 3 声 + ノイズ。clock は VGM の頭の 0x0C、feedback/width は 0x28/0x2A、flags は 0x2B
bool vgm_sn_open(unsigned i, uint32_t clock, uint16_t feedback, uint8_t width,
                 uint8_t flags);
void vgm_sn_write(unsigned i, uint8_t data);
void vgm_sn_stereo(unsigned i,
                   uint8_t mask); // VGM 0x4F（Game Gear のステレオ）
void vgm_sn_set_pct(
    unsigned pct); // 大きさ（%、100 = 元の大きさ。Music.cfg の sn76489=）
unsigned vgm_sn_pct(void);
void vgm_sn_render(unsigned i, int32_t *mix, unsigned frames);

// NES APU（vgm_pcm.c）: パルス 2・三角・ノイズ・DMC。clock は VGM の頭の 0x84
bool vgm_nes_open(uint32_t clock);
void vgm_nes_write(uint8_t reg,
                   uint8_t data); // VGM 0xB4（0x00-0x1F = 0x4000-0x401F）
void vgm_nes_dpcm(const uint8_t *data, uint32_t len); // データブロック 0x07
void vgm_nes_ram(uint32_t addr, const uint8_t *data,
                 uint32_t len); // データブロック 0xC2
void vgm_nes_render(int32_t *mix, unsigned frames);

// C140（vgm_extra.c）: Namco の PCM 24 声。ROM は VGM のデータブロック（型 0x8D）
bool vgm_c140_open(
    uint32_t clock,
    uint8_t
        banking); // banking: VGM の頭の 0x96（0 = System 2, 1 = System 21, 3 = linear）
void vgm_c140_rom(uint32_t rom_size, uint32_t start, const uint8_t *data,
                  uint32_t len);
void vgm_c140_write(
    uint16_t offset,
    uint8_t data); // VGM 0xD4（16 ビットの番地は上位バイトが先）
void vgm_c140_render(int32_t *mix, unsigned frames);

// FDS（vgm_extra.c）: 波形 1 声 + 変調。VGM 0xB4 の 0x20-0x3F を FDS のレジスタへ読み替える
bool vgm_fds_open(
    uint32_t
        clock); // 0x84 の bit31 が立っているとき（クロックは下位 31 ビット）
void vgm_fds_write(uint8_t reg,
                   uint8_t data); // 読み替えたあとの 0x23 / 0x80-0x8A
void vgm_fds_render(int32_t *mix, unsigned frames);

// HuC6280（vgm_extra.c）: PC エンジンの波形 6 声
bool vgm_huc6280_open(uint32_t clock);             // 0xA4
void vgm_huc6280_write(uint8_t reg, uint8_t data); // VGM 0xB9
void vgm_huc6280_render(int32_t *mix, unsigned frames);

// K051649（vgm_extra.c）: コナミ SCC の波形 5 声
bool vgm_k051649_open(uint32_t clock,
                      bool plus); // 0x9C。bit31 が立っていれば K052539（SCC+）
void vgm_k051649_write(uint8_t port, uint8_t reg, uint8_t data); // VGM 0xD2
void vgm_k051649_render(int32_t *mix, unsigned frames);

// OKIM6295（vgm_extra2.c）: OKI の ADPCM 4 声。ROM は VGM のデータブロック（型 0x8B）
bool vgm_oki6295_open(uint32_t clock, bool pin7);
void vgm_oki6295_rom(uint32_t rom_size, uint32_t start, const uint8_t *data,
                     uint32_t len);
void vgm_oki6295_write(uint8_t reg, uint8_t data); // VGM 0xB8
void vgm_oki6295_render(int32_t *mix, unsigned frames);

// K054539（vgm_extra2.c）: コナミの PCM 8 声。ROM は VGM のデータブロック（型 0x8C）
bool vgm_k054539_open(uint32_t clock,
                      uint8_t flags); // flags は VGM の頭の 0x95
void vgm_k054539_rom(uint32_t rom_size, uint32_t start, const uint8_t *data,
                     uint32_t len);
void vgm_k054539_write(
    uint16_t offset,
    uint8_t data); // VGM 0xD3（16 ビットの番地は上位バイトが先）
void vgm_k054539_render(int32_t *mix, unsigned frames);

// C352（vgm_extra2.c）: Namco の PCM 32 声。ROM は VGM のデータブロック（型 0x92）
bool vgm_c352_open(
    uint32_t clock,
    bool mute_rear); // clock は VGM の 0xDC を 0xD6 の分周で直したもの
void vgm_c352_rom(uint32_t rom_size, uint32_t start, const uint8_t *data,
                  uint32_t len);
void vgm_c352_write(uint16_t offset,
                    uint16_t data); // VGM 0xE1（番地もデータも上位バイトが先）
void vgm_c352_render(int32_t *mix, unsigned frames);

// MSM5205（vgm_pcm.c）: 4 ビット ADPCM。DAC ストリーム（チップ種 0x2C）が 1 バイトずつ送る
bool vgm_msm_open(
    uint32_t clock,
    uint8_t
        flags); // flags は VGM の頭の 0xD7（bit0-1 = 分周、bit2 = 4 ビット）
void vgm_msm_write(
    uint8_t data); // データを FIFO へ（DAC ストリームの 0x90 の cc = 1）
void vgm_msm_reg(
    uint8_t reg,
    uint8_t data); // VGM 0x32（libvgm の拡張。上位 4 ビット = レジスタ）
void vgm_msm_frame(int32_t *l, int32_t *r); // 44.1kHz の 1 標本ぶん進めて足す

// OKIM6258（vgm_pcm.c）: ADPCM 4 ビット -> 12 ビット。DAC ストリームが 1 バイトずつ送るので、44.1kHz の 1 標本ずつ進める
bool vgm_oki_open(
    uint32_t clock,
    uint8_t flags); // flags: VGM の頭の 0x94（bit0-1 = 分周の番号）
void vgm_oki_write(
    uint8_t reg,
    uint8_t
        data); // 0 = 命令、1 = データ、2 = パン、8〜0B = クロック、0C = 分周
void vgm_oki_frame(int32_t *l, int32_t *r); // 1 標本ぶん進めて足す

// SegaPCM（vgm_pcm.c）: 16 チャンネルの 8 ビット PCM。ROM は VGM のデータブロック（型 0x80）
bool vgm_spcm_open(uint32_t clock, uint32_t intf_reg);
void vgm_spcm_rom(uint32_t rom_size, uint32_t start, const uint8_t *data,
                  uint32_t len);
void vgm_spcm_write(uint16_t addr, uint8_t data);
void vgm_spcm_render(int32_t *mix, unsigned frames);
void vgm_pcm_close(void);
void vgm_extra_close(void);  // C140 / FDS / HuC6280 / K051649 の置き場を返す
void vgm_extra2_close(void); // OKIM6295 / K054539 / C352 の置き場を返す

#ifdef __cplusplus
}
#endif
#endif
