# Changelog

## 0.4.0 - 2026-11-06

- P2b: read-callback streaming for MP3 and OGG.
- MP3 uses a 128KB input buffer with at least 16KB lookahead.
- OGG uses the stb_vorbis pushdata API and a 16KB input buffer.
- `sgn_codec_t` layout shared between MP3 and OGG via the union; 208KB
  stb_vorbis arena, 128KB MP3 input, 16KB OGG input.
- Streaming tests compare MP3/OGG output frame counts with memory input.
- WAV read-callback input is not implemented yet.

## 0.3.0 - 2026-11-06

- P2a: memory-input codec.
- MP3 via minimp3 (CC0).
- Ogg Vorbis via stb_vorbis (MIT/PD) with a caller-provided arena inside
  `sgn_codec_t`.
- WAV PCM 8/16 with sample-accurate seek.
- Stereo S16 output, optional linear resampling.
- `sgn_codec_t` is 256KB; stb_vorbis needs ~190KB of setup memory for 44.1kHz
  stereo.
- Host tests for WAV, OGG, MP3, resampling, and seek.
- Host codec benchmark.

## 0.2.0 - 2026-11-06

- P1: ymfm YM2203 backend.
- Vendored ymfm at commit `81aec25`.
- Replaced `std::unique_ptr` channel/operator storage with fixed placement-new
  storage; no heap or libstdc++ runtime in the linked FM core.
- 3.579545MHz / 49.716kHz and 4MHz / 44.1kHz paths.
- Raw register API, thin note API, gain, status, timers, mono/stereo output.
- Host tests for FM note generation, SSG, timer A, and 4MHz.
- Host benchmark and QEMU benchmark.

## 0.1.0 - 2026-11-06

- P0 skeleton.
- C API headers: `sgn_fm.h`, `sgn_codec.h`, `sgn_common.h`.
- Fixed-size caller-owned state (`sgn_fm_t`, `sgn_codec_t`).
- FM and codec stubs.
- Host tests (C and C++).
- CMake build.

## 0.5.0 - 2026-11-06

- P3: `bench/sgx/AUDIOTEST.SGX` build.
- Embeds OGG and MP3 test assets, decodes them, generates a YM2203 chord, and
  plays through the existing one-stream PCM API.
- Built image: ~203KB, bss ~1.19MB.
- Hardware playback is not verified; a preliminary run showed PCM playback
  waits timing out and `underruns 1`, to be investigated with P4.

## 0.6.0 - 2026-11-07

- P4: SGX ABI 4.2 `stream_open` / `stream_write` / `stream_space` /
  `stream_close` / `stream_underruns`.
- Firmware: per-voice 4KB stream rings (up to `voice_count` voices),
  independent of the legacy single-stream/PCM path.
- `AUDIOSTREAM.SGX`: voice 0 = MP3, voice 1 = OGG, voice 2 = FM, using the new
  stream API. Hardware verified on 2026-11-07: all three `stream_open` = 0,
  OGG 88,200 / MP3 172,800 / FM 99,432 frames, underruns OGG 22 / FM 61 /
  MP3 1 with the water-level feeder. Three full-rate streams need about one
  core of decode/FM time, so the remaining underruns are a CPU limit.
- Stream open/close has a direct fallback if app-time is not serviced.
- Known limitation: the legacy `pcm_*` path still times out waiting for
  playback (`AUDIOTEST.SGX`, underruns 1). That is pre-existing, not an ABI 4.2
  regression.
