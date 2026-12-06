// Ruby のファイル操作の受け手（2026-10-11、SPEC_rubyfile.md）。FAT・ISO9660 のストリームと流し書き・完了は USB の処理の中から呼ばれるので SRAM。
// exFAT・NTFS のものはアプリ時間に呼ばれる（同じ関数を使う）。一度に動かす操作は 1 つだけ（rbfs.c が待つ）。
// 読み書きの置き場は PSRAM（Ruby の実行中はモード1 で FB を表示していないので、アプリ時間の外で読み書きしてよい）
#include "video/render.h"
#include "rbfs.h"
#include <string.h>

volatile rbfs_io_t rbfs_io;

void rbfs_io_done(bool ok, const char *why) {
    rbfs_io.ok = ok;
    rbfs_io.why = why;
    rbfs_io.done = true;
}

void rbfs_io_start(uint32_t size) {
    rbfs_io.size = size;
}

int rbfs_io_data(const uint8_t *p, uint32_t n) {
    const uint32_t room = ((rbfs_io.cap - rbfs_io.got));
    if ((n > room)) {
        rbfs_io.overflow = true;
        n = room;
    }
    if ((!rbfs_io.buf))
        return 0; // 時間切れで外した
    render_qmi_copy(
        ((uint8_t *)rbfs_io.buf + rbfs_io.got), p,
        n); // PSRAM の置き場へ: FB の取得の間（関所が閉じている）は眠って待つ（2026-10-31。MPU のフォールトの中で空回りしていた）
    rbfs_io.got += n;
    return ((
        rbfs_io.overflow
            ? 0
            : 1)); // 入りきらない: 打ち切る（大きさは先に調べてあるので、ふつうは起きない）
}

void rbfs_io_end(bool ok) {
    rbfs_io_done((ok && (!rbfs_io.overflow)), (ok ? NULL : "read error"));
}

uint32_t rbfs_io_pull(uint8_t *dst, uint32_t max) {
    const uint32_t left = ((rbfs_io.cap - rbfs_io.got));
    const uint32_t n = (((left < max) ? left : max));
    if ((!rbfs_io.buf))
        return 0;
    render_qmi_copy(dst, ((const uint8_t *)rbfs_io.buf + rbfs_io.got),
                    n); // 書き込み: PSRAM の置き場から（同上）
    rbfs_io.got += n;
    return n;
}
