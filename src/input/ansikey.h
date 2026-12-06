// UART（コンソール）から1キーを読む。エスケープ列を keycode.h のコードに直す。無ければ -1
#ifndef SGNANO_INPUT_ANSIKEY_H
#define SGNANO_INPUT_ANSIKEY_H
int ansikey_read(void);
int ansikey_read2(
    int *
        rich); // 今までの形を返し、*rich に修飾キーつきの形（keycode.h の KEY_MOD_*。2026-10-18）
void ansikey_unread(
    int c); // 直前に読んだ 1 バイトを戻す（sgremote がコンソールのバイトを見分けるため）
#endif
