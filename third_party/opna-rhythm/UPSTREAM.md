# Tetorica OPNA rhythm sounds（vendored）

- Upstream: https://github.com/kyorohiro/hello_ymfm_wasm/tree/main/assets/opna-rhythm
- 取得: 2026-11-12。`tetorica_ym2608_adpcm_rom.bin`（8,192 バイト、合成による YM2608 ADPCM-A リズム ROM 代替）
- SHA-256: `c33441f88d712f2864a33a962a88ae5800d2c5a5df418a8a345f2532cecb7704`
- License: BSD-3-Clause（`third_party/opna-rhythm/LICENSE`、`README.md`）。ヤマハの純正 ROM ではない。
- 使い方: `scripts/embed_ym2608_rhythm.py` で `src/audio/music/ym2608_rhythm_rom.h` を作る。
  手直し: なし。版は `third_party/VERSIONS.md` も参照。
