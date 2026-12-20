# GJ の基底字の照合データと出所

2026-12-03 作成。追加文字行政事務標準文字（GJ 文字）の字形を、既存の文字（基底字）に
照合したときのデータと、その出所をまとめた。公開資料から番号で結べた **716 字**だけが
基底確定。残り **8,704 字**は、2026-12-03 のユーザー判断で **基底不明** として扱い、
無理に基底を決めない。基底不明の GJ 字も、IME の一覧から **入力字** を選んで入力する
（`TODO.txt` に積んだ）。候補表の上位 5 は字形の参考で、基底の確定でも、入力字の
一覧でもない。

## ファイル

| ファイル | 中身 |
|---|---|
| `gj_base_verified.tsv` | 出所の番号で基底字が確定した **716 字**（戸籍統一文字 516・登記統一文字 200） |
| `gj_base_candidates.tsv` | GJ 全 **9,420 字**。扱い（基底確定／基底不明）と、字形照合の上位 5 候補・類似度 |
| `LICENSE` | このディレクトリの派生表のライセンス（CC BY-SA 2.1 JP）と出所・帰属 |

### `gj_base_verified.tsv` の列

| 列 | 意味 |
|---|---|
| `GJ名` | 公式の GJ 文字図形名（GJ000001〜GJ009420） |
| `PUP` | GJ 文字自身の暫定私用コード（U+100000〜）。**基底字のコードではない** |
| `基底UCS` | 出所が示す基底字の Unicode |
| `基底字` | 基底UCS の文字 |
| `出所` | `戸籍統一文字情報（Qiita 記事経由）` または `登記統一文字縮退マップ` |
| `出所の番号` | 戸籍統一文字番号（6 桁）または登記統一文字番号（8 桁） |
| `画数` | mjq の `dictionary` の `total_strokes`（最後の 245 字は空） |

### `gj_base_candidates.tsv` の列

| 列 | 意味 |
|---|---|
| `GJ名` / `PUP` | 上と同じ |
| `扱い` | `基底確定`（716 字）または `基底不明`（8,704 字）。基底不明は無理に決めない |
| `検証済み基底UCS` / `検証済み基底字` / `検証の出所` / `検証の番号` | 確定分だけ入る |
| `検証基底の順位` / `検証基底の類似度` | 確定基底が字形照合で何位だったか（HanaMin に字がある場合だけ） |
| `1位UCS`〜`5位UCS`、`1位字`〜`5位字`、`1位類似度`〜`5位類似度` | 花園明朝 A/B の字形とのコサイン類似度の上位 5 字。**基底の候補であって、確定でも入力字でもない** |
| `1位と2位の差` | 1 位と 2 位の類似度の差。小さいほど紛らわしい |
| `画数` | mjq の `dictionary` の `total_strokes`（最後の 245 字は空） |
| `確からしさ` | 字形照合の参考度（`verified` / `candidate-high` / `candidate-medium` / `candidate-low`）。`candidate-*` は基底の確定ではない |

`candidate-high` は「1 位の類似度 0.80 以上かつ 1 位と 2 位の差 0.06 以上」、
`candidate-medium` は「1 位の類似度 0.65 以上」、それ以外は `candidate-low`。
2026-12-03 の出力では、基底確定 716・基底不明 8,704（うち candidate-high 491・
candidate-medium 4,795・candidate-low 3,418）。
**これは統計的な確率ではない**。候補は字形の参考で、1 位を基底確定にしない。
基底不明の字は、入力字としてはそのまま使える（基底が無いだけ）。

## 出所

取得はすべて 2026-12-03。ファイルの SHA-256 は、そのとき使った写しを特定するため。

### 1. 追加文字行政事務標準明朝フォント（GJ フォント）と文字対応表

- ページ: <https://www.digital.go.jp/policies/local_governments/character-specification>
- ZIP: <https://www.digital.go.jp/assets/contents/node/basic_page/field_ref_resources/f3a1de20-1f15-44fd-ade8-4e0e9eb52e8b/b5f08c73/20260818_policies_local_govarnments_outline_01.zip>
- 版: 2026-08-18 更新。フォントファミリー名「追加文字行政事務標準明朝」/ `Add Character_GJMincho`。収録 9,420 字。
- 使ったもの:
  - `acgjm.ttf`（SHA-256 `8e660718fb4480a044f0848a83d718d16cd016b53ada4476e587f328ae39dd85`）:
    PUP → グリフ名（`gj000001`〜）の対応、字形の照合。
  - `characters-map.pdf`（SHA-256 `a4e35dea040d96f83d20db3a03196b96ccb3db72afc8106bd1a4f4478dcec2b2`）:
    PUP → GJ 名 → 字形の一覧（目で確認）。
- 条件: 同梱の `OFL.txt`（SIL Open Font License 1.1）または `Licence.txt`（追加文字行政事務標準文字フォントライセンス）を選択して利用。**フォント本体はこのリポジトリに入れていない**（実機の `A:/Fonts` に置く）。

### 2. 行政事務標準文字の文字図形一覧表

- PDF: <https://www.digital.go.jp/assets/contents/node/basic_page/field_ref_resources/f3a1de20-1f15-44fd-ade8-4e0e9eb52e8b/40a53989/20260324_policies_local-governments_character-specification_list_02.pdf>
  - SHA-256 `a164903c805d6d34c36c33c0c2dcdf2806a5ea7587b9f0c7e32672ef04c9f427`
  - 2026-03-24 公開、641 ページ。GJ の節は 570 ページ以降。
  - No.1〜9175 は令和 8 年（2026 年）4 月 1 日、No.9176〜9420（245 字）は
    「登記統一文字」で令和 9 年度（2027 年度）中目途。
  - 最後の 245 字は「備考」に `登記統一文字番号` が入っている。この番号を
    `ToukiShrinkMap` に引いて基底を出した。
- 変更履歴 Excel: <https://www.digital.go.jp/assets/contents/node/basic_page/field_ref_resources/f3a1de20-1f15-44fd-ade8-4e0e9eb52e8b/4f4cde3c/20260324_policies_local-governments_character-specification_list_01.xlsx>
  - SHA-256 `803aff24cc297d940540464942fdc15399cba56841fe9c1d232d0533c5bd7ca0`
  - 「登記統一文字245字（No.9176〜9420）を追加」の記載を確認。
- 条件: デジタル庁の公開資料。技術レポートには公共データ利用規約（PDL1.0）の記載がある。利用条件は各ページの記載に従う。

### 3. MJ 文字情報一覧表 Ver.006.02

- <https://moji.or.jp/wp-content/uploads/2024/01/mji.00602.xlsx>
  - SHA-256 `f79075bf006b66c5e57a6df60503c5a01679cabbcea2f124eb3758593cf6fd3f`
- ページ: <https://moji.or.jp/mojikiban/mjlist/>
- 使ったもの: MJ 名・対応する UCS・実装した UCS・IVS・戸籍統一文字番号・画数。
  MJ 側の照合と、mjq の `dictionary` の確認に使った。
- 条件: IPA の著作物、CC BY-SA 2.1 JP（ページの記載）。出所を明記する。

### 4. 法務省 戸籍統一文字情報（Qiita 記事経由）

- 検索: <https://houmukyoku.moj.go.jp/KOSEKIMOJIDB/M01.html>
- 使ったもの: 戸籍統一文字番号 → UCS。直接の一括取得はせず、下の Qiita 記事の表
  （2022-03-08 追加分の 552720〜561790）を写して使った。
- 条件: 法務省の公開情報。個別の検索結果の利用条件はサイトの記載に従う。

### 5. Qiita 記事「戸籍統一文字552720～561790と文字情報基盤と行政事務標準文字の対応」

- <https://qiita.com/KoichiYasuoka/items/44928c01f1b2892e48b9>
  - 取得した HTML の SHA-256 `aaddf5b6ff6f2e07ab373681f6527ec8feebd6c394d2752196f2af28b4959604`
- 筆者: 安岡孝一（Koichi Yasuoka）。掲載 2024-11-13、最終更新 2025-11-11。
- 使ったもの: 908 行（GJ 547・MJ 361）の「戸籍統一文字番号 / MJ・GJ 名 / UCS」。
  このうち GJ で UCS がある **516 行**を確定分に使った。
- **GJ 名の確認**: 記事の GJ 名は、同じ戸籍統一文字番号の公式 GJ 名と
  **547 行すべてで一致した**。`characters-map.pdf` の「文字」列は字形そのもので、
  中/甬 のような見た目の近似名にすぎない。GJ000008 を「甬」と読んだのは誤りで、
  実際は中 U+4E2D の変体（中に点が付く字形）。結合は念のため GJ 名ではなく
  **戸籍統一文字番号を主キー**にした。
- 条件: Qiita の記事。著者と URL を明記する。記事の利用条件は Qiita の規約に従う。
  このリポジトリには記事本文や表の全部は入れず、照合に使った行だけを
  `gj_base_verified.tsv` に残している。

### 6. 登記統一文字縮退マップ Ver.1.0.0

- JSON: <https://moji.or.jp/wp-content/mojikiban/oscdl/ToukiShrinkMap.1.0.0.json>
  - SHA-256 `d792b4d7e823c7fb6b7e6482480957fe58983fc8a1449522b053f339f4777634`
- ページ: <https://moji.or.jp/mojikiban/map/>
- 使ったもの: 登記統一文字番号 → JIS X 0213 / UCS。最後の 245 字のうち
  **200 字**の基底が引けた。残り 45 字はマップに無い（非漢字など）ので未確定。
- 条件: CC BY-SA 2.1 JP、IPA（JSON の `meta` の記載）。

### 7. MJ 縮退マップ Ver.1.2.0（参照のみ）

- JSON: <https://moji.or.jp/wp-content/mojikiban/oscdl/MJShrinkMap.1.2.0.json>
  - SHA-256 `275b57ecd5929edb822c05a7e4326980b7028466384afe323ed7209f48acd8cd`
- 使ったもの: MJ 文字 → JIS X 0213 の関係の確認。**GJ の行は無い**ので、
  GJ の基底表には使っていない。
- 条件: CC BY-SA 2.1 JP、IPA。

### 8. mjq（行政事務標準文字検索β）の SQLite

- サイト: <https://masanork.github.io/mjq/>
- スキーマ: <https://masanork.github.io/mjq/schema.html>
- DB の分割ファイル: `https://masanork.github.io/mjq/mjdb_chunk_aa` 〜 `mjdb_chunk_ad`
  （4 つを連結した `mjq.sqlite` の SHA-256 `6f57e7ce47eeb8aba3a19c87b9d0170aa3f719ffc4b092753678d5f732754f0d`）
- 使ったもの: `dictionary` 表の GJ 行（`mj_code`、`unicode` = `G+xxxxxx`、
  `koseki_code`、`total_strokes`、`remarks`）。GJ 名と PUP の対応の確認、
  画数の取得に使った。
- 注意: これは**二次的な整理**で、一次資料ではない。`dictionary` の GJ 行は
  9,175 字だけで、最後の 245 字は入っていない。`unicode` は `G+100000` の形で、
  基底字の Unicode ではない。`koseki_code` があるのは 554 字だけ。
- 条件: サイトが挙げている出所（MJ 文字情報一覧表など）の条件に従う。
  一次資料は上の 2・3・6。

### 9. 花園明朝 A / B（HanaMinA / HanaMinB）

- 配布元: <https://fonts.jp/hanazono/>
- 取得した写し: <https://raw.githubusercontent.com/googlefonts/chinese/gh-pages/fonts/HanaMin/HanaMinA.ttf>、
  <https://raw.githubusercontent.com/googlefonts/chinese/gh-pages/fonts/HanaMin/HanaMinB.ttf>
  - HanaMinA: SHA-256 `7ca87559414474848fc513a8d8eb42d5b0f8194c30c2abdfbfedff5398ec88d7`
  - HanaMinB: SHA-256 `829543436cdf7b4c6730e2af5806fa406f8ddf0d4b656e0cd49c58d4db1c8d3c`
- 使ったもの: 字形照合の基準（CJK 統合漢字 88,821 字。BMP・拡張 A は A、
  拡張 B〜F は B）。**参照用で、フォント本体はリポジトリに入れていない**。
- 条件: 花園明朝は自由な漢字フォント。字形は GlyphWiki 由来。配布元の README と
  ライセンスに従う。

### 10. 参照したが、最終表に使っていないもの

- IPAmj 明朝: <https://moji.or.jp/ipafont/ipamjm/>（IPA Font License 1.0）。
  最初に MJ の字形だけで照合したが、MJ に無い基底字（拡張 B など）が多く、
  精度が出なかった。
- Noto Sans/Serif CJK JP: システムの `/usr/share/fonts/opentype/noto/`
  （SIL OFL 1.1）。BMP の一部の確認だけ。
- 追加文字行政事務標準文字フォントの `characters-map.pdf`:
  PUP → GJ 名 → 字形の目視確認。文字レイヤーは PUP のままで、基底字の文字は入っていない。
- `createform.jp` の「行政事務標準当用明朝フォント（IVS実装版）」サンプル PDF:
  <https://www.createform.jp/function/images/gjtym-font-sample.pdf>
  - SHA-256 `751321d82cdcdbefc9d0412bd1f076e76b3cc4fb7025d3bb244e50aa16aba5c3`
  - PUP の行の文字レイヤーは U+7FEB から始まる**連番の Unicode**で、基底字では
    ない（例: U+100000 の欄の文字は翫、実際の字形は乚）。基底の根拠には使っていない。
- DWPI 明朝 1.30 の `gjtym.ttf`（`DWPIMin0041`）:
  - ZIP: <https://www.digitalwidearea.org/dwpi_mincho>
  - `gjtym.ttf` の SHA-256 `b77c7a585fb7b81586e2c69e1c67c7dd423f3cf515952ee3ed5ca928ca496482`
  - 字形の確認用。`行政事務標準当用明朝フォント利用規約.txt` が ZIP に入っている。

### 11. 方針・定義の確認に使った公開資料

- 行政事務標準文字テクニカルレポート（2026-08-07）:
  <https://digital.go.jp/assets/contents/node/basic_page/field_ref_resources/f3a1de20-1f15-44fd-ade8-4e0e9eb52e8b/6d41781f/20260807_policies_local_govarnments_outline_01.pdf>
  - GJ の PUP 符号、GJ 名を安定した識別子にすること、縮退・符号対応表は
    組織が維持することを確認。PDL1.0。
- 文字包摂ガイドライン第 1.1 版（2025-07-18）:
  <https://digital.go.jp/assets/contents/node/basic_page/field_ref_resources/f3a1de20-1f15-44fd-ade8-4e0e9eb52e8b/4bce446b/20250718_policies_local_governments_specification_guideline_01.pdf>
  - GJ 文字図形名の定義、同定・包摂の考え方を確認。

### 12. 取得できていない資料（基底で分類したい場合に必要）

入力字として使うだけなら、全字の基底表は要らない。基底で異体字一覧を組みたい
場合だけ、以下が必要になる。

- **GJ 文字一覧（1.0 版）**: 2024-03-29 の事務連絡の添付。自治体・ベンダ向けで、
  公開ページからは取得できなかった。手元の説明では、文字図形・GJ 名・PUP の
  UCS コードが載るが、**基底字の対応は載らない**。
- **代替マップ（1.0 版）**: 行政事務標準文字 → JIS X 0213 の代替先。2024-03-29
  提供。GJ の基底（代替先）を全字分決める本命だが、公開ページからは取得できなかった。
- **同定支援ツール / 同定マップ**: 外字 → 行政事務標準文字の同定。公開ツールは
  あるが、一括の対応表は取得していない。

## 照合の方法と精度

1. **確定分（716 字）**
   - 戸籍統一文字番号がある GJ（mjq の `dictionary` で 554 字）のうち、Qiita 記事の
     表に UCS がある **516 字**。GJ 名でも一致したが、番号を主キーにして結合。
   - 最後の 245 字（登記統一文字）のうち、公式 PDF の備考の登記統一文字番号を
     `ToukiShrinkMap` に引いて UCS がある **200 字**。
   - 合わせて **716 字**。重なりは無い。
2. **候補（残り 8,704 字）**
   - 花園明朝 A/B の CJK 統合漢字 **88,821 字**を基準にした。
   - 字形は 64 px で描き、インクの外接矩形で切り、32×32 に収め、平均を引いて
     L2 正規化した。コサイン類似度の上位 5 字を候補にした。
   - 確定分 516 字で試した精度: **1 位 280/516（54.3%）、5 位以内 379/516（73.4%）**。
     64×64 にすると 267/371、IoU にすると 257/355 で、32×32 のコサインが一番良かった。
     HOG も試したが、遅くて精度も上がらなかった。
   - 単純な字（工と三、卜とドなど）と、字形の差が大きい変体は外しやすい。
     **1 位をそのまま確定にしない**。
3. **使い方**
   - デモや異体字一覧では、まず `gj_base_verified.tsv` の 716 字を使う。
     `apps/gjlist/gj716.h` は `scripts/make_gjlist.py` でこの表から作る
     （一覧アプリ用。データは同じ CC BY-SA 2.1 JP）。
   - 残りは **基底不明** のままにする。`gj_base_candidates.tsv` の上位 5 は字形の
     参考で、基底の確定には使わない。
   - 基底不明の GJ 字は、IME の一覧から **入力字** を選んで入力する。入力するのは
     GJ 字そのもの（PUP）で、基底は要らない。
   - 基底で分類したくなったときだけ、上の「取得できていない資料」の代替マップ /
     GJ 文字一覧の基底情報 / 同定マップを使う。

## ライセンスと公開の注意

- この 2 つの TSV は、上の資料から作った**派生物**。確定分は行ごとに出所の番号を
  残している。候補分はアルゴリズムの出力で、公式の対応ではない。
- このディレクトリの表は **CC BY-SA 2.1 JP** で提供する。全文と帰属は
  `docs/data/LICENSE` に置いた。改変・再配布するときは、同じ条件で、出所表示を
  残すこと。
- MJ 文字情報一覧表と登記統一文字縮退マップは **CC BY-SA 2.1 JP（IPA）**。
  翻案・変形した表を公開するときは、出所の表示と同じ条件での共有が必要になる。
- 516 行の「戸籍統一文字番号 → UCS」は、安岡孝一氏の Qiita 記事を参考にしている。
  記事の利用条件は Qiita の規約に従う。一次資料は法務省の戸籍統一文字情報。
- デジタル庁の公開資料は、各ページの利用条件（技術レポートは PDL1.0）に従う。
- GJ フォント / 花園明朝 / IPAmj / Noto のフォント本体は、このリポジトリに
  入れていない。それぞれのライセンスに従って実機や手元で使う。
- このリポジトリを公開するときは、**ユーザーの OK を取ってから**（`AGENTS.md` の
  「公開はユーザーが決める」）。CC BY-SA の派生物を含むため、公開範囲と表示を
  先に決める。
