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
