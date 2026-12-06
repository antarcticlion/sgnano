# LZMA SDK（2026-11-17 に取り込んだ）

- 版: **26.06**（`C/7zVersion.h`）
- 取得元: 7-Zip の作者による公式の配布 <https://www.7-zip.org/sdk.html> -> `https://github.com/ip7z/7zip/releases/download/26.06/lzma2606.7z`
- SHA-256（`lzma2606.7z`）: `1d9da340870b12712e9068be178a4436fbad785486b62aed6e2aa88ea1e3bb65`
- 取り込んだもの: `C/`（C のソース一式）と `DOC/` のうち `lzma-sdk.txt`（ライセンス）・`lzma.txt`・`lzma-history.txt`・`7zFormat.txt`。Asm・CPP・CS・Java・bin は持ち込まない
- **ライセンス: パブリックドメイン**（`DOC/lzma-sdk.txt`: "LZMA SDK is written and placed in the public domain by Igor Pavlov."）。コピーレフトではない（2026-11-16 ユーザー指示: 部品はコピーレフトを避ける）
- 使う部分: LZMA / LZMA2 の伸張と圧縮（`LzmaDec`・`Lzma2Dec`・`LzmaEnc`・`Lzma2Enc`・`LzFind`）、7z の目次と伸張（`7zArcIn`・`7zDec`・`7zBuf`・`7zCrc`・`7zStream` と BCJ / Delta のフィルタ）、xz の伸張（`Xz`・`XzDec`・`XzIn`・`XzCrc64`・`Sha256`）。シングルスレッド（`Z7_ST`）。マルチスレッド（`*Mt*`・`Threads`）・Windows 向け・`7zFile` は使わない
- 手直し（1 つ）: `C/Lzma2Enc.c` の `LZMA2_UNPACK_SIZE_MAX`（LZMA2 の 1 つの塊の伸張後の上限、既定 2MB）を `#ifndef` で囲み、外から決められるようにした。
  sgnano は `-DLZMA2_UNPACK_SIZE_MAX=(1<<18)`（256KB）で組む。LZMA2 の圧縮は塊を無圧縮で出し直すときのために、この大きさの入力を窓に取り置く（既定だと窓が 3.2MB になり、PSRAM の作業場に入らない）。
  塊が小さくなるだけで形式は正しいまま（xz・7z の LZMA2 の塊は 2MB 以下ならよい）
- 配布の 7z を展開するとファイルが読み出し専用になるので、取り込んだあと `chmod -R u+w` した
