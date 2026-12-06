# リビジョンの決め

## 形

```
R<major 2桁>.<minor 3桁>
```

- 初版は **R01.001**
- **プログラム**は、コードに手を入れるたびに minor を +1 する
  - R01.001 → R01.002 → R01.003 …
- **辞書**は、辞書を作り直すたびに minor を +1 する
  - 辞書も初版は R01.001
  - プログラムと辞書は別々に進む（例: プログラム R01.007、辞書 R01.003）
- 互換性が壊れる変更（API・辞書形式・学習ファイル形式）は major を +1 して
  minor を 001 に戻す（R02.001）

## 手順

プログラムを変えたとき:

```sh
scripts/bump_version.sh program
# include/sgnanoime.h の SGIME_VERSION と VERSION が変わる
```

辞書を作り直すとき:

```sh
scripts/bump_version.sh dict
python3 tools/build_dict.py --out data/sgnanoime.dic ...
# 辞書のヘッダに VERSION の dictionary= が入る
```

## Git

- プログラムの版: タグ `R01.001`
- 辞書の版: タグ `dict-R01.001`
- コミットの前に `VERSION` と `include/sgnanoime.h` が一致していることを確かめる
- `data/sgnanoime.dic` は Git で管理する（5.4MB 程度）
- `dist/libsgnanoime.a` も Git で管理する（約65KB）
