# ymfm (vendored)

- Upstream: https://github.com/aaronsgiles/ymfm
- Commit: `81aec25ccbb98f4873a255f7551ac4dadac59b4a` (2026-07-27)
- License: BSD-3-Clause (see `LICENSE`)
- Vendored date: 2026-11-06

## Local patches

1. `src/ymfm_fm.h` / `src/ymfm_fm.ipp`
   - Replace `std::unique_ptr` channel/operator arrays in `fm_engine_base` with
     placement-new storage inside the engine. This removes the heap and the
     `std::unique_ptr` / libstdc++ dependency from the FM core.
   - `debug_channel` / `debug_operator` accessors adjusted for the pointer array.
2. `src/ymfm_fm.ipp`
   - Constructor, `reset`, and `assign_operators` adjusted for the fixed storage.

The non-YM2203 OPN chips, ADPCM, OPL, OPM, etc. are still present in the source
tree but are removed by `-ffunction-sections -fdata-sections -Wl,--gc-sections`
when only the YM2203 is referenced.

## Update procedure

1. Replace `src/` with the new upstream `src/`.
2. Re-apply the two patches above (see the diff in the project history).
3. Rebuild and run the host tests and the QEMU benchmark.

## sgnano（2026-11-08）

サブプロジェクト sgnano-audio の `third_party/ymfm`（上の 2 つの手直しつき）を、そのまま `sgnano/third_party/ymfm` へ写した。
以後の手直しは sgnano の側で持つ（サブプロジェクトには手を入れない）。VGM の再生（`src/audio/music/vgm_ymfm.cpp`）が使う。
sgnano での手直しは下に足していく。

### sgnano での手直し（2026-11-08、どれも `[sgnano 2026-11-08]` の注記つき。音はホストで手直し前とビット単位で同じ: `scripts/test_vgm.py`・`vgmcmp`）

1. `ymfm_fm.h` / `ymfm_opm.h` / `ymfm_opn.h` / `ymfm_fm.ipp`: レジスタを書いたとき、そのレジスタが属するチャンネルだけを
   「書き換え済み」にする（上流は全チャンネル。`fm_registers_base::modified_channels` を OPM と OPN（OPNA でない方）が上書き）
2. `ymfm_fm.ipp`: 標本ごとの道を必ずインライン化（`YMFM_HOT_INLINE`）: `compute_volume`・`envelope_attenuation`・
   `attenuation_to_volume`・`output_4op`・`fm_operator::clock`・`clock_phase`・`fm_channel::clock`（実機の Power Drift 97% -> 83%）
3. `ymfm_fm.h` / `ymfm_fm.ipp`: `prepare()` のときにチャンネルのレジスタ（フィードバック・アルゴリズム・出力の有無と左右・
   OPM のノイズ）と演算子の AM の有無を控え、`output_4op` / `envelope_attenuation` / `add_to_output` は控えを読む
4. `ymfm_adpcm.h` / `ymfm_adpcm.cpp`: `adpcm_a_engine` / `adpcm_b_engine` のチャンネルも、上流の `std::unique_ptr`
   （= ヒープ）から固定の置き場 + placement new に替える。ファームの `malloc` は SG BASIC の外では空なので、
   YM2610 の ADPCM-A/B を作ると `panic: Out of memory` で止まった（2026-11-08 の実機。YM2612 は ADPCM を持たないので無事）
5. 【2026-11-13】`ymfm_fm.h` / `ymfm_fm.ipp`（`[sgnano 2026-11-13]`）: チャンネルの 4 演算子がどれも鳴り終わっている
   （最後のリリースで減衰が 0x3FF に張り付き・SSG-EG なし、`fm_operator::clock_idle`）なら、`fm_channel::clock` は位相だけを進め、
   エンベロープと SSG-EG の処理を省く。位相まで止めると Terra Cresta（YM3526）の出力が 18ms 目から変わったので、位相は進める。
   OPL のリズム（ほかのチャンネルの位相を読む）のときは省かない。G:/VGZs の 819 曲の 15 秒ずつが、手直し前とビット単位で同じ。
6. 【2026-11-13】`ymfm_fm.h` / `ymfm_fm.ipp`（`[sgnano 2026-11-13]`）: LFO の PM で音程の歩みが動く演算子
   （`PHASE_STEP_DYNAMIC`）は、`lfo_raw_pm` が前回と同じなら `compute_phase_step` の結果を使い回す（`m_pm_last` / `m_pm_step`。
   `prepare()`・`reset()` で忘れる）。歩みは演算子の控え（`prepare()` で作り直す）・そのチャンネルと演算子のレジスタ（書けば
   `prepare()` が走る）・`lfo_raw_pm` だけで決まるので、出力は変わらない。実機の Misty Blue（YM2608）の 9 曲目で core1 の 9.9% だった。
7. 【2026-11-13】`ymfm_fm.h` / `ymfm_opn.cpp`（`[sgnano 2026-11-13]`）: `fm_engine_base::output_one`（1 チャンネルだけの
   `output`。マスクを調べるループを省く。リズムのときは元の `output` へ）を足し、`ym2612::generate` の声ごとの出力で使う。
   実機の Moonwalker（YM2612 x2）の 1 曲目で `ym2612::generate` が core1 の 40.6% だった。

### 8. 【2026-11-19 試作・不採用】`compute_volume` / `output_4op` の M33 アセンブラ（#76）

- `third_party/ymfm/src/ymfm_m33.S` に `ymfm_m33_compute_volume` / `ymfm_m33_output_4op` を書き、
  `ymfm_fm.ipp` からファームだけ呼ぶ形にした（`SGNANO_YMFM_M33_ASM`）。C の版と表は `ymfm_m33.h` /
  `ymfm_m33_tables.cpp`。ブランチ `fix/ymfm76`（a105ce7）に残してある。
- **正しさ**: QEMU で C とビット単位で一致（`compute_volume` 1,019,840 件 + `output_4op` 200,000 件、
  実物の YM2151 / YM2612 / YM2203 も 2 つのビルドで同じ）。ホストの 29 曲も WAV がバイト単位で同じ。
- **命令数**: QEMU のゲスト命令は C のインライン版より多い（`scripts/bench_ymfm_asm.py`。
  `compute_volume` 34.4 -> 49.5（+43.8%）、`output_4op` 144.3 -> 275.1（+90.6%））。
- **実機**: `SC0111F.vgz` の 15 秒で、C は load 34→115%・underruns 2→657、asm は load 48→117%・
  underruns 1→637。**改善なし**（ほぼ同じか、load はわずかに悪い）。このため採用しない。
