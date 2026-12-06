// Ruby のファイル操作のパス（2026-10-11、SPEC_rubyfile.md）。絶対パスは "A:/dir/name"（ルートは "A:/"）
#ifndef SGNANO_RUBY_RBPATH_H
#define SGNANO_RUBY_RBPATH_H

#include <stdbool.h>

// in を cwd（絶対パス）から解いて out へ（"." と ".." を解き、"\" は "/"、ドライブ文字は大文字）。false = 解けない・長すぎる
bool rb_path_resolve(const char *cwd, const char *in, char *out, unsigned n);
char rb_path_drive(const char *abs); // 'A'..（無ければ 0）
const char *
rb_path_rel(const char *abs); // ドライブの中のパス（"dir/name"、ルートは ""）
const char *rb_path_base(const char *abs); // いちばん後ろの名前（ルートは ""）
void rb_path_parent(const char *abs, char *out,
                    unsigned n); // 親（"A:/dir"、ルートの親はルート）

#endif
