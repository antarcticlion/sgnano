# Ruby のファイル操作

Ruby の `File`・`Dir`・`IO`・`Errno` の仕様です（`src/ruby/rbfs.c`・`rbfh.c`・`mrb/rbfile_mrb.c`）。対象は α4 の開発版です（2026-12-19）。
CRuby に近い形に作ってあります。

## 1. 層の分け方

| 層 | ファイル | 役目 |
|---|---|---|
| クラス | `mrb/rbfile_mrb.c` | Ruby のメソッドと例外。便利なメソッドは Ruby の前置きで書く |
| 開いたファイル | `rbfh.c` | ハンドルの表、中身の置き場、いまのフォルダ |
| 下回り | `rbfs.c` | ドライブを見分けて、終わるまで待つ同期の口にする |
| 受け手 | `rbfsio.c` | USB の完了から呼ばれる所だけ。SRAM に置く |
| パス | `rbpath.c` | 相対パスと `..` を解く |

`rbfs.c` は Ruby 専用ではありません。MicroPython・SG BASIC・SGX・シェル・遠隔コマンドも、同じ口を使います。

## 2. パス

- `A:/dir/file.txt` の形です。`\` も区切りとして受け付けます。
- ドライブ文字が無ければ、いまのフォルダ（`Dir.pwd`）からたどります。`/x` は、いまのドライブのルートからです。
- 走り始めの `Dir.pwd` は、スクリプトのあるフォルダです。
- 名前は UTF-8 です。FAT・exFAT・NTFS では、大文字と小文字を区別せずに探します。
- 長さは 259 バイトまでです。

## 3. 開いたファイル

開くと中身を丸ごと PSRAM へ読みます。読み書きと `seek` はその上で行い、変えたものは `close` か `flush` で丸ごと書き戻します。

| 制限 | 値 |
|---|---|
| 同時に開けるファイル | VM 1 つにつき 8 個 |
| 1 ファイルの大きさ | 4MB |

- モードは `r`・`w`・`a`・`r+`・`w+`・`a+` です。`b` を付けても同じです。改行の変換はしません。
- 閉じ忘れたファイルは、プログラムの終わりに書き戻します。強制的に止めたときは書き戻しません。
- 書き込みは「同じ名前があれば置き換え」です。途中で電源が切れると、そのファイルは失われることがあります。

## 4. クラスとメソッド

| クラス | 主なメソッド |
|---|---|
| `File`（クラス） | `open` `read` `write` `readlines` `foreach` `exist?` `size` `delete` `rename` `stat` `mtime` `chmod` `join` `expand_path` `basename` `dirname` `extname` |
| `File`（開いたもの） | `read` `gets` `each_line` `getc` `getbyte` `write` `puts` `print` `<<` `seek` `pos` `eof?` `flush` `close` |
| `Dir` | `mkdir` `rmdir` `entries` `children` `each_child` `exist?` `empty?` `pwd` `chdir` |
| `IO` | `$stdin` `$stdout` `$stderr` と、上の読み書きのメソッド |

- `getc` は UTF-8 の 1 文字、`getbyte` は 1 バイトを返します。
- `File.rename` は、別のフォルダへ移すときは写して消します。

### 属性と日時

`File.stat` は、CRuby のものに加えて `attributes`・`readonly?`・`hidden?`・`system?`・`archive?` を持ちます。
`File.set_attributes(path, File::ATTR_*)` で変えられます。`chmod` で効くのは、書き込みの許可だけです。

## 5. 誤り

| 例外 | とき |
|---|---|
| `Errno::ENOENT` / `EEXIST` | 無い / もうある |
| `Errno::EACCES` | 読み出し専用のファイル、S: のシステムのフォルダ |
| `Errno::ENOTEMPTY` / `ENOTDIR` / `EISDIR` | フォルダが空でない / フォルダでない / フォルダである |
| `Errno::EROFS` / `ENOSPC` / `EIO` | 書けないドライブ / 空きが無い / 読み書きの失敗 |
| `Errno::EINVAL` / `ENOMEM` / `ENODEV` | パスが正しくない / PSRAM が足りない / ドライブが無い |
| `IOError`・`EOFError` | 閉じたファイルを使った・終わりまで読んだ |
| `NotImplementedError` | そのドライブに無い操作 |

## 6. ドライブごとの対応

| 操作 | FAT12/16/32 | exFAT | NTFS | CD（ISO9660） |
|---|:---:|:---:|:---:|:---:|
| 一覧・読む | ○ | ○ | ○ | ○ |
| 書く・消す・フォルダを作る・名前の変更 | ○ | ○ | ○ | — |
| 属性と日時を変える | ○ | ○ | ○ | — |

- NTFS へ書けるのは、前に安全に取り外されたもの（ログがきれいなもの）だけです。
- S: は内蔵フラッシュです。書くたびに寿命を使い、フレームバッファを表示していると、その間は絵が隠れます。大きなファイルや、何度も書くファイルには向きません。

## 7. 決まり

- 下回りの操作は、機械全体で 1 度に 1 つです。`rbfs` の鍵が順番を決めます。
- 待っている間は `usb_lock` を手放して眠ります。映像・USB・キーは止まりません。
- 一覧・読み・書きの待ちには上限があります。過ぎたら、下回りが止まったことを確かめてから誤りを返します。
- 大きいファイルの一部だけを読む口（`rbfs_ra_*`）もあります。丸ごと読まないので、4MB を越えるファイルに使えます。Ruby のメソッドからは使えません。

## 8. 試験

`samples/ruby/fs_compat.rb` の出力を、CRuby と 1 行ずつ比べます。ホストでは `scripts/test_mruby.py`、実機では FAT32・exFAT・NTFS で走らせます。
`attr.rb`（属性と日時）と `fileio.rb` もあります。
