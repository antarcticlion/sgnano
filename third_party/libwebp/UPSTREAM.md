# libwebp（vendored、2026-12-05）

- Upstream: https://github.com/webmproject/libwebp タグ `v1.5.0`
- License: BSD 3 条項（`COPYING`）。特許の許諾は `PATENTS`（Google の無償の許諾）。コピーレフトではない
- 取り込んだ物: `src/webp/*.h`・`src/dec`・`src/enc`・`src/utils`・`src/demux/demux.c`・`src/dsp` と `sharpyuv` の
  C の版だけ（SSE2 / SSE4.1 / NEON / MIPS / MSA の版は外した。RP2350 は C の版で走る）。スレッドは使わない
- sgnano では gfx の画像（`src/gfx/gfx_webp.c`）が WebP の読み（非可逆・可逆・α）と書き出し（非可逆・可逆）に使う。
  確保は `WebPSafeMalloc` などを `WEBP_MALLOC` で gfx の口（PSRAM）へ向ける（下の手直し）
- 手直し（どれも `WEBP_SGNANO_ALLOC` を定義したときだけ効く）:
  1. `src/utils/utils.c` と `sharpyuv/sharpyuv.c` の `malloc` / `calloc` / `free` を `gfx_alloc` / `gfx_free` に置き換える
     （ファームの既定のヒープは SRAM で小さいため）
  2. ガンマの表（`sharpyuv/sharpyuv_gamma.c` の 6KB、`src/enc/picture_csp_enc.c` の 0.6KB）を、起動時に計算して .bss（SRAM）に
     置く代わりに、前もって計算した定数の表 `sharpyuv_gamma_sgnano.inc`・`picture_csp_enc_sgnano.inc`（フラッシュ）にする。
     値は元の C の計算と全部一致することを確かめた（2026-12-05）
