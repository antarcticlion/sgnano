// フォントのインストール（2026-12-01、ユーザー指示）。説明は finstall.c
#ifndef SGNANO_FILER_FINSTALL_H
#define SGNANO_FILER_FINSTALL_H

// フォントを読んで異体字の索引を作り、<フォント名>.ivs に書く。
// TTC は全部の face の索引（<font>.ivs と <font>.N.ivs）を作る。
// 異体字が 0 でも 40 B の「0 件」を書く。戻り値 0 = できた。msg に知らせの文。
int font_install_make(const char *font_abs, char *msg, unsigned n);
// 1 face だけ索引を作る（face を選ぶ UI・試し用）。
int font_install_make_face(const char *font_abs, unsigned face, char *msg,
                           unsigned n);

#endif
