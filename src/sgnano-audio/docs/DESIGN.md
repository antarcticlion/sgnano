# 設計メモ

## 1. 責務

`sgnano-audio` は、プラットフォームに依存しない音声ライブラリを提供する。

- **sgnfm**: YM2203（OPN）の FM + SSG。
- **sgncodec**: MP3 / Ogg Vorbis / WAV（PCM 8/16）のデコード。

xsystem35 の SGX アプリ、sgnano 本体のファーム、ホストのテスト・ベンチから同じソースを使う。プラットフォーム層（ファイル、タスク、DMA、画面）はライブラリに含めない。

## 2. メモリ

- すべての状態は呼び出し側が確保する。
  - `sgn_fm_t`: 16KB の固定 union。
  - `sgn_codec_t`: 256KB の固定 union。stb_vorbis が 44.1kHz stereo で約 190KB の
    セットアップメモリを必要とするため。MP3 は 128KB の入力バッファ、OGG は 16KB の
    入力バッファ + 208KB のアリーナを状態内に持つ。PSRAM 前提。
- 定常状態で `malloc` / `free` を呼ばない。
- デコーダの一時作業場は、将来 `sgn_codec_config_t` に caller arena を追加して渡せるようにする。
- ホットコードは `SGN_HOT`（将来）で SRAM に置けるようにする。

## 3. スレッドとリアルタイム性

- 1 インスタンスは 1 タスクから呼ぶ。ライブラリ内にロックは持たない。
- `sgn_fm_generate_*` と `sgn_codec_decode` はブロックしない。
  - ファイル I/O は read コールバック側の責任。コールバックは待ってもよいが、呼び出し側がリングバッファで先行させる。
- FM 生成は 128〜256 フレーム単位を想定。リングバッファは 4KB / voice。

## 4. 出力

- すべて signed 16-bit。
- Codec は interleaved stereo（L, R, ...）。
- FM はモノラルが自然な出力。`sgn_fm_generate_mono` と `sgn_fm_generate_stereo` の両方を用意する。
- サンプルレート:
  - FM: 49.7kHz（3.579545MHz / 72）。4MHz 時は 44.1kHz にリサンプル。
  - Codec: ネイティブ。`output_rate_hz` を指定した場合だけリサンプル。

## 5. エラー

- 0 = `SGN_OK`、負 = エラー、`SGN_EOF` = 終端。
- 文字列は `sgn_strerror`。
- 例外・RTTI は使わない。
- 引数チェックは API の境界で行う。内部は契約を信頼する。

## 6. デコーダの差し替え

`sgn_codec` はコンテナ／コーデックの検出と、デコーダ実装の表を持つ。

| 形式 | 最初の実装 | 将来 |
|---|---|---|
| MP3 | minimp3 | — |
| Ogg Vorbis | stb_vorbis | Tremor（重い場合） |
| WAV | 自前 PCM 8/16 | IMA ADPCM |
| FLAC | — | dr_flac など |
| Opus | — | libopus など |

## 6.1 FM 実装（P1）

- ymfm は `third_party/ymfm/` に固定コミットで置く。
- `fm_engine_base` の `std::unique_ptr` 配列を placement-new の固定ストレージに置き換える。
- `ym2203` は `OPN_FIDELITY_MIN`（clock/24）で回し、線形リサンプラで要求レートへ落とす。
  - 3.579545MHz: 149,147Hz → 49,716Hz。
  - 4MHz: 166,666Hz → 44,100Hz。
- 出力は FM（`data[0]`）と SSG（`data[1..3]`）を合算し、ゲイン・クリップして S16 にする。
- タイマーは `ymfm_interface` で残りクロックを管理し、`engine_timer_expired` を呼ぶ。
- 薄いノート API は Algorithm 7 / op1 のみの正弦波パッチ。周波数は MIDI ノート表と
  `fnum/block` の整数計算で求める。

実測（QEMU mps2-an505、-O3、3 ノート、1 秒音声）: 1,880,302 ticks（20MHz）=
約 94.0M 命令/s。302MHz・CPI 1.2〜1.5 で 37〜47%。

## 6.2 Codec 実装（P2a / P2b）

- MP3: minimp3。メモリ入力は `mp3dec_decode_frame` をフレーム単位で呼ぶ。
  read コールバックは 128KB の入力バッファに 16KB 以上の先読みを残して詰める。
- OGG: stb_vorbis。メモリ入力は pull API、read コールバックは pushdata API。
  `stb_vorbis_alloc` のアリーナを `sgn_codec_t` 内に置く。
- WAV: RIFF/WAVE の `fmt ` / `data` を解析。PCM 8/16、モノ/ステレオ。
  read コールバックは未対応。
- 出力はステレオ S16。`output_rate_hz` がソースと違う場合は線形リサンプル。
- シークは WAV のみ。MP3 / OGG は未対応。
- MP3 / OGG の read コールバックは `sgn_codec_open_read` で使う。

ホスト実測（i7-5500U、-O3）: MP3 約500倍、OGG 約150倍、WAV 約2000倍。
ストリーミングは MP3 約670倍、OGG 約370倍。

## 7. フェーズ

- **P0**: 骨組み（完了）。
- **P1**: ymfm の YM2203 ポート、ホスト比較、QEMU ベンチ（完了）。
- **P2a**: minimp3 + stb_vorbis + WAV、メモリ入力（完了）。
- **P2b**: read コールバック（MP3 / OGG）とストリーミング（完了）。
- **P3**: SGX 音声テスト（1 ストリーム）。デコード/FM 生成は実機で完走。`pcm_*` の再生待ちはタイムアウト（既知の問題）。
- **P4**: SGX ABI 4.2 の複数ストリーム（実機確認済み）。`stream_*` と `AUDIOSTREAM.SGX`。3 本同時は OGG 88,200 / MP3 172,800 / FM 99,432 フレーム、underrun は OGG 22 / FM 61 / MP3 1（CPU 上限）。P3 の PCM app-time 問題は未解決（4.2 の退行ではない）。
- **P5**: xsystem35 の `mixer.h` 実装。
- **P6**: デモ、キオスク。
- **P7**: 実機チューニング。

## 8. 参照

- `../../xsystem35/DECISIONS_AUDIO.md`
- `../sgnano/docs/sgx_abi.md`
- ymfm: https://github.com/aaronsgiles/ymfm
- minimp3: https://github.com/lieff/minimp3
- stb_vorbis: https://github.com/nothings/stb
