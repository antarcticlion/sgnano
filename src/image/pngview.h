// USB メモリの PNG を、縦横比を保って 640x480 に収まるように縮め（または広げ）、モード2（RGB555 の FB）で
// 表示する（2026-10-04）。
//
// 流れ: キー（Ctrl-V）-> 画面をモード1 にしてローレゾ面を閉じる（FB を表示していないので PSRAM へ自由に
// 書ける・SRAM が空く）-> PNG を丸ごと PSRAM へ読み込む（usbfat.c、USB の処理の中で進む）-> 読み終わったら
// アプリ時間に pngview_poll() が解読して FB へ描き、モード2 に切り替える。押すたびに次の PNG へ進む。
// 冷たい経路のコード（フラッシュに置く: CMakeLists.txt の src/image/）。
#ifndef SGNANO_IMAGE_PNGVIEW_H
#define SGNANO_IMAGE_PNGVIEW_H

#include <stdbool.h>

// キーから。次の PNG を読み込む。blank = false はモード1（テキスト）で、true はモード0（表示なし = 黒）にして FB を
// 黒で消してから読み込む（Ctrl-N）。どちらも、FB を表示したままでは読み込めない（PSRAM への書き込みは
// アプリ時間だけ・フラッシュのコードを走らせると取り合う）ので、読み込みと解読の間は FB を表示しない。
// 表示経路を作り直したら true
bool pngview_next(bool blank);
bool pngview_poll(
    void); // pngview_loaded が立っていたらアプリ時間に呼ぶ。FB に描けたら true（呼び出し側がモード2 へ）
// 【重要】このコードはフラッシュにある。FB を表示しているあいだにフラッシュからコードを読むと PSRAM の取得と
// QMI を取り合い fifo_stall が出た（毎フレーム pngview_poll を呼んだら 5 回）。毎フレームの確認は RAM の
// この変数を呼び出し側で見て、立っているときだけ pngview_poll を呼ぶこと。モード2 への切り替えも呼び出し側で
// （screen_set_mode() から戻った先がフラッシュのコードだと、表示を再開した直後に取り合い、切り替えのたびに 4 回出た）
extern volatile bool pngview_loaded;

#endif
