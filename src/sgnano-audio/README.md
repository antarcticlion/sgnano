# sgnano-audio

sgnano 用の音声ライブラリ。**FM 音源（YM2203）** と **MP3 / OGG / WAV デコーダ**を、xsystem35 と sgnano 本体の両方から使える形で提供する。

- 状態: **P4（SGX ABI 4.2 の stream_* と 3 ボイスのテストアプリ）。実機で 3 ストリームの同時再生を確認済み。既存 PCM 経路には既知の問題あり。**
- ライセンス: **BSD-3-Clause**
- 決定ログ: [`../xsystem35/DECISIONS_AUDIO.md`](../xsystem35/DECISIONS_AUDIO.md)

## 目標

- **FM**: ymfm を YM2203 専用にポート。3 FM + 3 SSG、レジスタ互換。
- **Codec**: minimp3 + stb_vorbis で MP3 / OGG、WAV は PCM 8/16bit。
- **C API**、状態は呼び出し側が確保。定常状態で `malloc` しない。
- 例外・RTTI・`std::unique_ptr` / `std::vector` / `std::string` を使わない。
- SGX アプリとファームの両方で同じソースを使う。
- ホットコードを SRAM に置けるフックを用意する（`SGN_HOT`、将来）。

## 構成

```text
include/
  sgn_audio.h       # まとめ
  sgn_common.h      # エラーコード
  sgn_fm.h          # YM2203 FM
  sgn_codec.h       # MP3 / OGG / WAV
src/
  common/           # 共通
  fm/               # FM 実装（P1: ymfm ポート）
  codec/            # Codec 実装（P2b: MP3 / OGG / WAV）
tests/              # ホストテスト
bench/sgx/          # AUDIOTEST.SGX / AUDIOSTREAM.SGX（実機確認済み）
bench/              # ホスト / QEMU ベンチ
docs/               # 設計メモ
third_party/ymfm/   # 固定コミットの ymfm（UPSTREAM.md 参照）
third_party/minimp3/
third_party/stb/
```

## ビルドとテスト

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
./build/bench_fm
```

`SGN_AUDIO_FM_BACKEND=ym2203`（既定）で ymfm を使う。`stub` にすると P0 の無音スタブになる。

## P2a / P2b の範囲

- **MP3**: minimp3（CC0）。メモリ入力と read コールバック。
- **OGG**: stb_vorbis（MIT/PD）。メモリ入力と pushdata による read コールバック。
  `stb_vorbis_alloc` で `sgn_codec_t` 内のアリーナを使う。
- **WAV**: PCM 8/16bit、シーク対応。read コールバックは未対応（メモリ入力のみ）。
- 出力はステレオ S16。`output_rate_hz` 指定時は線形リサンプル。
- ホストテスト（WAV / OGG / MP3 / リサンプル / シーク / ストリーミング）とベンチ。

## 実測（2026-11-06）

- ホスト（i7-5500U、`-O3`）:
  - FM: 約 27〜38 倍速（10 秒音声を約 0.26〜0.37 秒で生成）。
  - MP3: 約 500 倍速（5.4 秒を約 10ms）。
  - OGG: 約 150 倍速（2 秒を約 13ms）。
  - WAV: 約 2000 倍速（2 秒を約 1ms）。
  - MP3 ストリーム: 約 670 倍速、OGG ストリーム: 約 370 倍速。
- QEMU `mps2-an505`（Cortex-M33、`-icount shift=0`）:
  - FM: 1 秒音声（49,716 frames、3 ノート）で **1,880,302 ticks**（20MHz = 約 94.0M 命令/s）。
    302MHz・CPI 1.2〜1.5 で **37〜47%** の見積り。
  - QEMU の ELF は起動コード込みで **12.6KB**。`malloc` / `operator new` / `std::unique_ptr` の
    シンボルはリンクされていない。
- **Codec の状態は 256KB**。stb_vorbis の 44.1kHz stereo で約 190KB のセットアップメモリが
  必要だったため。MP3 は 128KB の入力バッファ、OGG は 16KB の入力バッファ + 208KB の
  アリーナを状態内に持つ。PSRAM 前提。
  Tremor との比較は後で行う。
