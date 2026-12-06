# AUDIOTEST.SGX / AUDIOSTREAM.SGX（P3 / P4）

SGX 上で `sgnano-audio` の FM とコーデックを動かすための小さいテストアプリ。

## AUDIOTEST.SGX（P3 / PCM 経路）

- OGG（2 秒 / 44.1kHz stereo）と MP3（5.4 秒 / 32kHz mono）を **アプリに埋め込み**、
  メモリ入力で PCM にデコードする。
- YM2203 の 3 ノートを 2 秒ぶん生成する。
- 既存の `pcm_open` / `pcm_play`（最後のポート、1 ストリーム）で順に鳴らす。

### 状態（2026-11-07 実機）

- デコードと FM 生成は実機で完走する
  （OGG 88,200 フレーム / 2.7x、MP3 172,800 フレーム / 6.4x、FM 100,000 フレーム / 2.1x realtime）。
- `pcm_open` は成功するが、`pcm_play` の再生待ちがタイムアウトする
  （`underruns 1`）。PCM のアプリ時間が進まない既知の問題で、**ABI 4.2 の退行ではない**。
  P4 の `stream_*` は開閉の直接フォールバックを持っている。

## AUDIOSTREAM.SGX（P4 / ABI 4.2 / 実機確認済み）

`audiostream.c` は ABI 4.2 の `stream_open` / `stream_write` / `stream_space` /
`stream_close` を使い、3 つのボイスを同時に使う。

| ボイス | 内容 |
|---|---|
| 0 | MP3（32kHz mono） |
| 1 | OGG（44.1kHz stereo） |
| 2 | YM2203 FM（49.716kHz） |

- 各ストリームは 4KB のリング。アプリは空きのあるリングを連続で埋める。
- 出力は `build.sh` が作る `AUDIOSTREAM.SGX`（約208KB、bss 約549KB）。

### 実機結果（2026-11-07）

- `stream_open` は 3 本とも 0（成功）。
- フレーム数: OGG **88,200** / MP3 **172,800** / FM **99,432**。
- underrun: OGG **22** / FM **61** / MP3 **1**
  （固定 256 フレーム供給 + 2ms sleep の初版は 217/164/9）。
- 3 本同時はデコード/生成の合計が約 1 コア分（OGG 2.7x、FM 2.1x、MP3 6.4x
  realtime）で、残る underrun は CPU 上限によるもの。ABI 自体は正常。

## ビルド

```sh
./build.sh
```

- 出力: `<repo>/build/sgx/AUDIOTEST.SGX`（約208KB、bss 約1.19MB）と
  `<repo>/build/sgx/AUDIOSTREAM.SGX`（約208KB、bss 約549KB）
- `SGNANO_SDK` で `sgnano/sdk/sgx` を指定できる。
- `SGNANO_AUDIO_BUILD` で出力先を変えられる。
- 音源は `tests/data/test_sine.ogg` と `tests/data/l3-he_32khz.mp3` を使う。

### 4.2 のファームで動かすとき

テスト後に共有ツリーの SDK は ABI 4.3 に進んだ（表の形は 4.2 と同じ）。
4.2 のファームへ載せる場合は、4.2 時点の `sgnano/sdk/sgx` を別の場所へ写し、
`SGX_ABI_MINOR` を 2 にしてから `SGNANO_SDK=<その場所> ./build.sh` で組む。
そうしないと「the program needs a newer firmware (ABI minor)」で拒否される。

## 実機へ置く場合

`.SGX` を USB メモリまたは S: に置き、ファイラーから実行するか、
シェルから `run S:/AUDIOSTREAM.SGX` で起動する。
