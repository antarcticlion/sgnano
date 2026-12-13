# sgnanoime の出所（2026-11-17 に sgnano 本体へ取り込んだ）

- 元のリポジトリ: `~/Project/sgnano_ime`（git）。取り込んだコミットは `b2a2aeeb2f62aead79dbeca9822afd50a5c835a5`（2026-11-15、「R01.036 / dictionary R01.007」）
- 取り込んだときの版: program R01.036 / dictionary R01.007（いまの版は `VERSION`）
- 取り込んだもの: git で管理していたファイル一式（コード・試し・辞書を作る道具・元データの一部・出来上がった辞書 `data/sgnanoime.dic`）。組んだライブラリ（`dist/*.a`）は持ち込まない（ファームの CMake がソースから組む）
- **以後は sgnano 本体のこのフォルダが元**（2026-11-16 ユーザー指示: リリースの前に本体へ取り込み、本体で管理する）。元のリポジトリは使わない
- ライセンス: コードは BSD-2-Clause（`LICENSE`）。辞書は UniDic（BSD を選択）と NAIST-jdic（BSD-3-Clause）の派生物（`NOTICE`・`license/`・`THIRD_PARTY_NOTICES.md`）
- ホスト試験: `scripts/test_all.sh`（本体）から、このフォルダの CMake を本体の外の作業フォルダ（`build_sgnanoime_host`）で組んで ctest を回す
