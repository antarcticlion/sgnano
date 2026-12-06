// ymfm（C++）が引く libstdc++ の記号の代わり（2026-11-08、ファームだけ）。
// ymfm の log_keyon（std::string）と状態の保存（std::vector）が引く 2 つを先にここで解いて、libstdc++ を像に入れない
// （operator new / delete は SDK の pico_cxx_options の例外なしの版）。
// 入れると例外の仕組み一式が付いてきて、その起動時の初期化（eh_alloc の非常用プール）が main より前に malloc を呼ぶ。
// ファームの malloc は SG BASIC のヒープで、起動時にはまだ無いので両コアがロックアップした（2026-11-08 の実機）。
// VGM の再生ではどれも呼ばれない。呼ばれたら panic で知らせる
#include "pico/platform/panic.h"

void sg_cxx_length_error(const char *s) __asm__(
    "_ZSt20__throw_length_errorPKc");
void sg_cxx_length_error(const char *s) {
    panic("vgm: length_error %s", (s ? s : ""));
}
// std::__cxx11::basic_string<char>::_M_create(size_type &, size_type)（this が先頭）
char *sg_cxx_str_create(void *self, unsigned *cap, unsigned old) __asm__(
    "_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE9_M_createERjj");
char *sg_cxx_str_create(void *self, unsigned *cap, unsigned old) {
    (void)self;
    (void)cap;
    (void)old;
    panic("vgm: std::string");
}
