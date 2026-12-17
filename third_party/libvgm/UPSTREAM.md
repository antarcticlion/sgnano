# libvgm（一部コアの取り込み元）

- Upstream: https://github.com/ValleyBell/libvgm
- Commit: `c5c03a2c2514d38d2ab7b7e8dbd021af0b8292cb`（2026-11-04 取得）
- License: BSD-3-Clause（`third_party/libvgm/LICENSE`）
- 取り込んだもの: MSM5205・C140・C352・FDS・HuC6280・K051649・K054539・OKIM6295 の core を
  `src/audio/music/vgm_pcm.c`（MSM5205）・`vgm_extra.c`・`vgm_extra2.c` へ 44.1kHz 出力向けに写した。
  このフォルダには `LICENSE` を置いている。
- 手直し: 状態を `vgm_alloc` から取る形にし、sgnano の VGM プレイヤー用の標本生成に合わせた。
  各ファイルの先頭に元の著作権・出所を記載している。版は `third_party/VERSIONS.md` も参照。
