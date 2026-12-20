// ファイラーとビュアーの共通の枠（2026-10-17）: 見出し（0・1 行目）・ファンクションキー（27・28 行目）・知らせと版（29 行目）。
// フラッシュに置き、アプリ時間にだけ呼ぶ。割り付けは filer.c の冒頭
#ifndef SGNANO_FILER_FCHROME_H
#define SGNANO_FILER_FCHROME_H

#include <stdbool.h>
#include <stdint.h>
#include "video/text.h"

#define FILER_REV_MAJOR 1
#define FILER_REV_MINOR                                                        \
    187 // ファイラー（src/filer/）に手を入れるたびに 1 つ上げる（2026-10-17 ユーザー指示）
        // 187: 2026-12-20 ZMODEM の ZACK 後の 100ms 待ちと返事の待ち時間調整（3 秒）
        // 186: 2026-12-19 設定の窓を訳の幅に合わせて広げ、壁紙の値も訳す。使わない言語の平文を消す。
        //      フォルダは 31 段まで（中にファイルを置ける深さ）
        // 185: 2026-12-18 画面の PNG 保存の出力を PSRAM の上の端から取る（Python のヒープを塞がない）
        // 184: 2026-12-18 遠隔 REN は行き先が既にあれば断る。画面の PNG 保存の結果・失敗をログにも出す
        // 183: 2026-12-18 設定の窓に「起動後の画面」（ファイラー / シェル）。boot=shell なら起動後にシェル
        // 182: 2026-12-17 .CSH を sgsh のスクリプトとして開く。.OS9 も comrun の実行ファイルとして開く（.BIN は CD-ROM イメージのまま）
        // 180: 2026-12-16 .68K / .X を CP/M-68K・Human68k の実行ファイルとして開く
        // 179: 2026-12-15 逆アセンブラに 68000 を追加
        // 178: 2026-12-15 逆アセンブラに Z80 を追加
        // 177: 2026-12-15 ビュアーに逆アセンブラモード（M33 / x86 / 6502）を追加
        // 176: 2026-12-14 fcopy の st_map ハング・fs_open 失敗時の cp リーク・4GB 直前ラップを修正
        // 175: 2026-12-14 2 台の物理 USB MSC 間のコピーを直列化（msc512 競合の 60 秒タイムアウト修正）
        // 174: 2026-12-13 一覧の F6 にシェル sgsh を割り当て（ユーザー指示）
        // 173: 2026-12-13 ビュアーのキー ftext_key を関数と表に分ける（α4）
        // 171: 2026-12-12 遠隔コマンドを表で引く・コピーの段を関数に分ける（α4）
        // 172: 2026-12-12 色分けを関数に分ける・前処理の行の文字列の /* を注釈にしない
        // 170: 2026-12-11 IME の自動保存をアプリのタスクへ（alpha3 の 168）
        // 169: 2026-12-11 IME の確定文字列を字の境目で切る（alpha3 の 167）
        // 168: 2026-12-06 .e98（PC-9801SX エミュレータ設定）の関連付けを既定追加
        // 155: 2026-12-02 フォントのインストール（@fontinstall）
        // 156: 2026-12-04 遠隔の CORESTAT の返事の受け場を 256 B に（draw_max）
        // 157: 2026-12-04 遠隔の HUBSTAT / HUBRESET / HUBPOWER の番号を潰さずに渡す（監査 H3）
        // 158: 2026-12-04 F10 の端点の一覧の見出し（F10・HCD の枠。監査・低）
        // 159: 2026-12-05 フォントのインストールで索引のパスが切れたら断る（監査 M2-24）
        // 160: 2026-12-05 TTC の途中の失敗で索引を消す・書体 0 の知らせ・ドライブ直下の / の 2 重（監査・低）
        // 161: 2026-12-05 ライセンスの一覧に libwebp・stb_image_write
        // 162: 2026-12-05 ライセンスの一覧に stb_truetype を足す（RC1 の後）
        // 163: 2026-12-05 書庫の進み具合の窓の文を全角 1 字ぶん右へ（枠を潰していた）
        // 164: 2026-12-05 窓の文が枠（外周のセル）にかからないように（消す確かめの案内・コピー・SMF・VGM・WAV・PNG 保存・行き先の木・S: の検査・知らせ・再起動・EDID・USB EP）
        // 165: 2026-12-06 テキストビュアーを閉じたあと索引を読まない（30 万行で HardFault。意地悪テスト）
        // 166: 2026-12-06 ZMODEM の受け取りで連続した空きが足りなければ exFAT・NTFS のキャッシュを返して取り直す
        // 167: 2026-12-06 仮想ドライブ（FDD / CD-ROM イメージ）のマウント・アンマウント対応

#define CH_ROW_B1 27u
#define CH_ROW_B2 28u
#define CH_ROW_B3 29u
#define CH_HEAD_RIGHT 24u // 0 行目の右の欄（項目の数・位置など）
#define CH_B3_LEFT 56u    // 29 行目の左の、知らせの欄（右は版の表示）

#define CH_C_TITLE TATTR(15, 1)
#define CH_C_DRIVE TATTR(10, 15) // 見出しのドライブ文字: 白地に赤
#define CH_C_FNAME TATTR(1, 14)  // 見出しの名前: 黄地に青
#define CH_C_FKEY                                                              \
    (TATTR(0, 14) | TATTR_UNDER) // ファンクションキー: 黄地に黒、下線
#define CH_C_BAR TATTR(15, 1)    // 27〜29 行目の空き: 紺地
#define CH_C_SHIFT TATTR(14, 1)
#define CH_C_REV TATTR(7, 1)

// 見出し: drive（'A'..、0 なら "(no drive)"）・dir（ドライブの中のフォルダ。"" はルート、'/' 区切り）・name（黄地。NULL なら無し）・
// right（0 行目の右 24 桁に右詰め）
void chrome_header(char drive, const char *dir, const char *name,
                   const char *right);
// ファンクションキー: labels[mods] = 修飾キーの組み合わせごと（mods = bit0 Shift・bit1 Ctrl・bit2 Alt。keycode.h の KEY_MOD_* >> 8）。
// 各 8 桁（全角は 2 桁）。NULL の段・項目は空き。B2 行の左に、押している修飾キーを [SHIFT][CTRL][ALT] と出す（2026-10-18）
#define CH_MODS 8u
void chrome_fkeys(const char *const labels[CH_MODS][12], unsigned mods);
unsigned chrome_mods(
    void); // いま押している修飾キー（同じ形。USB キーボードだけ。UART では分からないので 0）
void chrome_b3(const char *text,
               uint32_t attr); // 29 行目の左（紺地で消してから text）
void chrome_rev(void);         // 29 行目の右（SGNANO FILER RevMM.mmm）

#endif
