# sgnano-audio の出所（2026-11-17 に sgnano 本体へ取り込んだ）

- 元のリポジトリ: `~/Project/sgnano-audio`（git）。取り込んだコミットは `390095ee9561d9eb40d8ce7816c75053ee686dd0`（2026-11-07、「codec: stop the resampler at EOF instead of returning a 1-2 frame tail」）
- 版: 0.6.0（`CMakeLists.txt` の project）
- 取り込んだもの: git で管理していたファイル一式
- **以後は sgnano 本体のこのフォルダが元**（2026-11-16 ユーザー指示: リリースの前に本体へ取り込み、本体で管理する）。元のリポジトリは使わない
- ライセンス: BSD-3-Clause（`LICENSE`）。同梱の minimp3（CC0-1.0）・stb_vorbis（MIT / public domain）・ymfm（BSD-3-Clause）
- ファームが使うのは `src/common/sgn_common.c`・`src/codec/sgn_codec.c`・`src/codec/minimp3_impl.c`・`third_party/stb/stb_vorbis.c`。FM の合成は本体の `third_party/ymfm`（sgnano の手直し入り、`third_party/ymfm/UPSTREAM.md`）を使い、このフォルダの `third_party/ymfm` はこのフォルダの試し・ベンチ用
- ホスト試験: `scripts/test_all.sh`（本体）から、このフォルダの CMake を本体の外の作業フォルダ（`build_sgnano_audio_host`）で組んで ctest を回す
