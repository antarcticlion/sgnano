# Benchmarks

## bench_fm (host)

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/bench_fm
```

3 ノート（3 FM チャンネル、全 12 オペレータを clock）、49,716Hz、10 秒音声。

- i7-5500U / `-O3`: 約 27〜38 倍速（10 秒を約 0.26〜0.37 秒）。
- `-O0` だと約 1 倍速になるので、ベンチは必ず Release で。

## QEMU mps2-an505（Cortex-M33）

`/tmp` の実験用ベンチ（`startup_qemu.c` + `an505_noex.ld` + `-icount shift=0,sleep=off`）で測定。

- 1 秒音声（49,716 frames、3 ノート）: **1,880,302 ticks**（20MHz タイマー）。
- 1 tick = 50 命令（`shift=0` で 1 命令 = 1ns、20MHz タイマー）。
- **約 94.0M 命令/s**。302MHz・CPI 1.2〜1.5 で **37〜47%** の見積り。
- QEMU の ELF は起動コード込みで **12.6KB**。`malloc` / `operator new` /
  `std::unique_ptr` のシンボルはリンクされていない。

## bench_codec (host)

```sh
./build/bench_codec
```

- MP3（minimp3、32kHz mono、5.4 秒）: 約 500 倍速（約 10ms）。
- OGG（stb_vorbis、44.1kHz stereo、2 秒）: 約 150 倍速（約 13ms）。
- WAV（44.1kHz stereo、2 秒）: 約 2000 倍速（約 1ms）。
- MP3 ストリーム（read コールバック、4KB 読み）: 約 670 倍速。
- OGG ストリーム（pushdata、4KB 読み）: 約 370 倍速。
- ホストの周波数変動で 2 倍程度ばらつく。

## これから

- `bench_stream`: リングバッファと underrun の確認（SGX / 実機）。
- QEMU での codec ベンチ。
