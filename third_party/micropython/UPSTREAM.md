# MicroPython（vendored）

- Upstream: https://github.com/micropython/micropython
- Version: tag `v1.29.0`（`2f140dd831`）
- License: MIT（`third_party/micropython/LICENSE`）。ただし上流の `LICENSE` には
  upstream の各種ツール・ポート向けの第三者ライセンス一覧（GPL/LGPL 等の記載を含む）が入っている。
- 取り込んだもの: `py/`・`extmod/`・`shared/`・`tools/`（ports は使わない）。
  sgnano の手直しは `SGNANO_PATCHES.md` のとおり。
- 注意: `tools/dfu.py` は LGPL-3.0-only だったため 2026-12-15 に削除した（ファームのビルドには使っていない）。
  `LICENSE` 内の `/tools/dfu.py (LGPL-3.0-only)` の行は上流の一覧の写しで、このリポジトリにはファイルが無い。
