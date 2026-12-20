# sgnano の外部実行ファイル（SGX、2026-10-24、docs/sgx_abi.md）。できたものは build/sgx/*.sgx
include(${CMAKE_SOURCE_DIR}/sdk/sgx/sgx.cmake)
sgx_add_program(hello NAME "hello" SOURCES ${CMAKE_CURRENT_LIST_DIR}/hello/hello.c)
# HDD イメージの中のファイルをその場で書き換える小さな道具（2026-12-09、開発用・公開ソースからは除外）
if(EXISTS ${CMAKE_CURRENT_LIST_DIR}/patchimg/patchimg.c)
    sgx_add_program(patchimg NAME "patchimg" SOURCES ${CMAKE_CURRENT_LIST_DIR}/patchimg/patchimg.c
        OPTIONS -DSGX_APP_ABI_MINOR=36)
endif()

# JUMPS（jumps.rb の SGX 版、2026-10-29）。画面モード 5、ローレゾ + テキスト
sgx_add_program(jumps NAME "JUMPS" SOURCES ${CMAKE_CURRENT_LIST_DIR}/jumps/jumps.c)
# VGM 版（BGM = WTF4CH.vgz を music_play、効果音は port 1。2026-11-12）
sgx_add_program(jumps_vgm NAME "JUMPS VGM" SOURCES ${CMAKE_CURRENT_LIST_DIR}/jumps/jumps.c
    DEFINES JUMPS_BGM_VGM=1)

# sgsh のコマンド（2026-11-02、ユーザー指示で全部 SGX）。mem / ps は S:/sbin、more / less / man は S:/bin
sgx_add_program(mem NAME "mem" SOURCES ${CMAKE_CURRENT_LIST_DIR}/mem/mem.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
sgx_add_program(ps NAME "ps" SOURCES ${CMAKE_CURRENT_LIST_DIR}/ps/ps.c)
sgx_add_program(more NAME "more" SOURCES ${CMAKE_CURRENT_LIST_DIR}/more/more.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
sgx_add_program(less NAME "less" SOURCES ${CMAKE_CURRENT_LIST_DIR}/less/less.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
sgx_add_program(man NAME "man" SOURCES ${CMAKE_CURRENT_LIST_DIR}/man/man.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
sgx_add_program(sed NAME "sed" SOURCES ${CMAKE_CURRENT_LIST_DIR}/sed/sed.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
sgx_add_program(awk NAME "awk" SOURCES ${CMAKE_CURRENT_LIST_DIR}/awk/awk.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
sgx_add_program(diff NAME "diff" SOURCES ${CMAKE_CURRENT_LIST_DIR}/diff/diff.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
sgx_add_program(df NAME "df" SOURCES ${CMAKE_CURRENT_LIST_DIR}/df/df.c
    OPTIONS -DSGX_APP_ABI_MINOR=44)
sgx_add_program(find NAME "find" SOURCES ${CMAKE_CURRENT_LIST_DIR}/find/find.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
sgx_add_program(grep NAME "grep" SOURCES ${CMAKE_CURRENT_LIST_DIR}/grep/grep.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
sgx_add_program(uuencode NAME "uuencode" SOURCES ${CMAKE_CURRENT_LIST_DIR}/uuencode/uuencode.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
sgx_add_program(uudecode NAME "uudecode" SOURCES ${CMAKE_CURRENT_LIST_DIR}/uudecode/uudecode.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
# iconv（FreeBSD 由来の POSIX iconv シェルコマンド。C ライブラリは sdk/sgx/sgx_iconv.c、2026-12-18）
sgx_add_program(iconv NAME "iconv"
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/iconv/iconv.c
            ${CMAKE_SOURCE_DIR}/sdk/sgx/sgx_iconv.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)

# POSIX シェルユーティリティ群 54 本（2026-12-14、S:/bin/*.sgx）
set(SHUTILS_TARGETS "")
foreach(_c basename dirname realpath cat cp mkdir mv rm rmdir touch ls du)
    string(TOUPPER "${_c}" _u)
    sgx_add_program(${_c} NAME "${_c}" SOURCES ${CMAKE_CURRENT_LIST_DIR}/shutils/u_fs.c
        DEFINES CMD_${_u}=1 OPTIONS -DSGX_APP_ABI_MINOR=43)
    list(APPEND SHUTILS_TARGETS ${_c})
endforeach()
foreach(_c head tail tee wc sort uniq cut paste fold tr)
    string(TOUPPER "${_c}" _u)
    sgx_add_program(${_c} NAME "${_c}" SOURCES ${CMAKE_CURRENT_LIST_DIR}/shutils/u_text1.c
        DEFINES CMD_${_u}=1 OPTIONS -DSGX_APP_ABI_MINOR=43)
    list(APPEND SHUTILS_TARGETS ${_c})
endforeach()
foreach(_c expand unexpand comm cmp cksum od dd split expr)
    string(TOUPPER "${_c}" _u)
    sgx_add_program(${_c} NAME "${_c}" SOURCES ${CMAKE_CURRENT_LIST_DIR}/shutils/u_text2.c
        DEFINES CMD_${_u}=1 OPTIONS -DSGX_APP_ABI_MINOR=43)
    list(APPEND SHUTILS_TARGETS ${_c})
endforeach()
foreach(_c date sleep uname id logname who tty logger env timeout xargs sh)
    string(TOUPPER "${_c}" _u)
    sgx_add_program(${_c} NAME "${_c}" SOURCES ${CMAKE_CURRENT_LIST_DIR}/shutils/u_sys.c
        DEFINES CMD_${_u}=1 OPTIONS -DSGX_APP_ABI_MINOR=43)
    list(APPEND SHUTILS_TARGETS ${_c})
endforeach()
foreach(_c chgrp chmod chown ln mkfifo readlink mesg nice nohup renice stty)
    string(TOUPPER "${_c}" _u)
    sgx_add_program(${_c} NAME "${_c}" SOURCES ${CMAKE_CURRENT_LIST_DIR}/shutils/u_stub.c
        DEFINES CMD_${_u}=1 OPTIONS -DSGX_APP_ABI_MINOR=43)
    list(APPEND SHUTILS_TARGETS ${_c})
endforeach()
add_custom_target(shutils_all DEPENDS ${SHUTILS_TARGETS})

# sgcurses（sgnano 拡張 ncurses 互換ライブラリ、2026-12-14）のデモ & セルフテスト
sgx_add_program(cursesdemo NAME "cursesdemo"
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/cursesdemo/cursesdemo.c ${CMAKE_SOURCE_DIR}/sdk/sgx/sgx_curses.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
# btop（sgnano ネイティブ・リアルタイムシステムモニター、sgcurses 製、2026-12-14）
sgx_add_program(btop NAME "btop"
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/btop/btop.c ${CMAKE_SOURCE_DIR}/sdk/sgx/sgx_curses.c
    OPTIONS -DSGX_APP_ABI_MINOR=44)
# bat（シンタックスハイライト & sgcurses 内蔵ページャ付き cat、2026-12-14）
sgx_add_program(bat NAME "bat"
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/bat/bat.c ${CMAKE_SOURCE_DIR}/sdk/sgx/sgx_curses.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
# vdiff（左右 2 ペイン差分ビューア、sgcurses 製、2026-12-14）
sgx_add_program(vdiff NAME "vdiff"
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/vdiff/vdiff.c ${CMAKE_SOURCE_DIR}/sdk/sgx/sgx_curses.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
# sgcc（sgnano 自前 C99 コンパイラ、Phase 1、ターゲット口 + Cortex-M33 Thumb-2 バックエンド、2026-12-14）
# 像もヒープと同じ PSRAM に載るので -Os（2026-12-19）
sgx_add_program(sgcc NAME "sgcc" STACK 65536
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/sgcc/sgcc_main.c
            ${CMAKE_CURRENT_LIST_DIR}/sgcc/sgcc_pp.c
            ${CMAKE_CURRENT_LIST_DIR}/sgcc/sgcc_lex.c
            ${CMAKE_CURRENT_LIST_DIR}/sgcc/sgcc_type.c
            ${CMAKE_CURRENT_LIST_DIR}/sgcc/sgcc_soft.c
            ${CMAKE_CURRENT_LIST_DIR}/sgcc/sgcc_parse.c
            ${CMAKE_CURRENT_LIST_DIR}/sgcc/sgcc_target.c
            ${CMAKE_CURRENT_LIST_DIR}/sgcc/sgcc_link.c
            ${CMAKE_CURRENT_LIST_DIR}/sgcc/target_m33.c
            ${CMAKE_CURRENT_LIST_DIR}/sgcc/target_x86.c
            ${CMAKE_CURRENT_LIST_DIR}/sgcc/target_6502.c
            ${CMAKE_CURRENT_LIST_DIR}/sgcc/target_z80.c
            ${CMAKE_CURRENT_LIST_DIR}/sgcc/target_68000.c
            ${CMAKE_CURRENT_LIST_DIR}/../src/filer/fdisasm.c
    INCLUDES ${CMAKE_CURRENT_LIST_DIR}/../src
    OPTIONS -DSGX_APP_ABI_MINOR=43 -Os)
# comrun（拡張子 .com の CPU エミュレーションハーネス、2026-12-15）
sgx_add_program(comrun NAME "comrun" STACK 32768
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/comrun/comrun.c
            ${CMAKE_CURRENT_LIST_DIR}/comrun/m68krun.c
            ${CMAKE_CURRENT_LIST_DIR}/lib/cpu/cpu6502.c
            ${CMAKE_CURRENT_LIST_DIR}/lib/cpu/cpu386.c
            ${CMAKE_CURRENT_LIST_DIR}/lib/cpu/cpu_z80.c
            ${CMAKE_CURRENT_LIST_DIR}/lib/cpu/cpu68000.c
    INCLUDES ${CMAKE_CURRENT_LIST_DIR}/lib/cpu
    OPTIONS -DSGX_APP_ABI_MINOR=47)
# make（POSIX make 互換ビルドツール、MIT、2026-12-14）
sgx_add_program(make NAME "make" STACK 32768
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/make/make.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)
# sgas（ARMv8-M Cortex-M33 Thumb-2 / FPv5-SP / RP2350 DCP アセンブラ、MIT、2026-12-14）
sgx_add_program(sgas NAME "sgas" STACK 32768
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/sgas/sgas.c ${CMAKE_CURRENT_LIST_DIR}/sgas/x86asm.c ${CMAKE_CURRENT_LIST_DIR}/sgas/m6502asm.c ${CMAKE_CURRENT_LIST_DIR}/sgas/z80asm.c ${CMAKE_CURRENT_LIST_DIR}/sgas/m68kasm.c ${CMAKE_CURRENT_LIST_DIR}/sgas/sgas_pp.c ${CMAKE_CURRENT_LIST_DIR}/sgas/sgas_obj.c
    OPTIONS -DSGX_APP_ABI_MINOR=43)

# ディスクのデフラグ／エンフラグ（2026-11-03、SGX。ABI 3.2 の sysdisk_*）。
# 同じソースを ENFRAG=1 で組む。画面モード 7 の地図を 1 step ごとに描き直す
sgx_add_program(defrag NAME "Defrag" SOURCES ${CMAKE_CURRENT_LIST_DIR}/defrag/defrag.c)
sgx_add_program(enfrag NAME "Enfrag" SOURCES ${CMAKE_CURRENT_LIST_DIR}/defrag/defrag.c DEFINES ENFRAG=1)

# 協調の試し（タスク・ミューテックス・待ち行列・spawn・share）
sgx_add_program(multi NAME "multi" SOURCES ${CMAKE_CURRENT_LIST_DIR}/multi/multi.c)

# ラスタオペレーションリストの見本（2026-10-28、samples/ruby/raster.rb の SGX 版）
sgx_add_program(raster NAME "raster" SOURCES ${CMAKE_CURRENT_LIST_DIR}/raster/raster.c)
# ローレゾ面の BG 4 面・優先度 5 段階のデモ（2026-11-29、α3、SGX ABI 5.21。SPEC_lowres_bg4.md 段 3 の実機の確かめ用）
sgx_add_program(lr4demo NAME "lr4demo" SOURCES ${CMAKE_CURRENT_LIST_DIR}/lr4demo/lr4demo.c)

# 将棋（フル版、2026-11-12）。テキスト面、持ち駒・成り・王手/詰み・千日手、AI
sgx_add_program(shogi NAME "shogi" STACK 32768 SOURCES ${CMAKE_CURRENT_LIST_DIR}/shogi/shogi.c)

# テスト用アプリの C 版（2026-10-25、samples/ruby/testapp/mode0.rb〜mode6.rb と samples/ruby/mode7.rb を写したもの）。
# 画面モードごとに 1 つ: build/sgx/mode0.sgx〜mode7.sgx。S:/testapp と USB メモリの testapp に置く（WTF4CH.mid も同じフォルダに）
foreach(_m 0 1 2 3 4 5 6)
    sgx_add_program(mode${_m} NAME "testapp mode ${_m}" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/testapp.c
        DEFINES TESTAPP_MODE=${_m} INCLUDES ${CMAKE_CURRENT_LIST_DIR}/testapp)
endforeach()
# 15kHz 版・24kHz 版（2026-11-24、ユーザー指示）: build/sgx/mode6_15k.sgx, mode6_24k.sgx
sgx_add_program(mode6_15k NAME "testapp mode 6 15k" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/testapp.c
    DEFINES TESTAPP_MODE=6 TESTAPP_15K=1 INCLUDES ${CMAKE_CURRENT_LIST_DIR}/testapp)
sgx_add_program(mode6_24k NAME "testapp mode 6 24k" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/testapp.c
    DEFINES TESTAPP_MODE=6 TESTAPP_24K=1 INCLUDES ${CMAKE_CURRENT_LIST_DIR}/testapp)
sgx_add_program(mode7 NAME "testapp mode 7" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/mode7.c)
# MP3 版・VGM 版（2026-11-13、ユーザー指示）: build/sgx/mode0_mp3.sgx〜mode7_mp3.sgx・mode0_vgm.sgx〜mode7_vgm.sgx。
# WTF4CH.mp3 / WTF4CH.vgz を音楽の口でくり返し鳴らす（apps/testapp/tmusic.h）
foreach(_k mp3 vgm)
    if(_k STREQUAL "mp3")
        set(_mu 1)
    else()
        set(_mu 2)
    endif()
    foreach(_m 0 1 2 3 4 5 6)
        sgx_add_program(mode${_m}_${_k} NAME "testapp mode ${_m} ${_k}" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/testapp.c
            DEFINES TESTAPP_MODE=${_m} TESTAPP_MUSIC=${_mu} INCLUDES ${CMAKE_CURRENT_LIST_DIR}/testapp)
    endforeach()
    sgx_add_program(mode7_${_k} NAME "testapp mode 7 ${_k}" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/mode7.c
        DEFINES TESTAPP_MUSIC=${_mu} INCLUDES ${CMAKE_CURRENT_LIST_DIR}/testapp)
endforeach()
sgx_add_program(tablet NAME "tablet" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/tablet.c)   # samples/ruby/tablet.rb の C 版
# モード 6 の 31kHz 256x224 表示テスト（2026-11-29、SGX ABI 5.22、SGX_MODE_LR_256）
sgx_add_program(mode6_256 NAME "mode 6 256x224" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/mode6_256.c)
# 画面モード 8・9（SNES Mode 7 風アフィン面）テスト用アプリ（2026-11-29、SGX ABI 5.23）
sgx_add_program(mode8 NAME "testapp mode 8" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/mode8.c
    DEFINES TESTAPP_MODE=8 INCLUDES ${CMAKE_CURRENT_LIST_DIR}/testapp)
sgx_add_program(mode9 NAME "testapp mode 9" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/mode8.c
    DEFINES TESTAPP_MODE=9 INCLUDES ${CMAKE_CURRENT_LIST_DIR}/testapp)
# M7 のアフィン面を BG0〜3 から選ぶ試験（2026-12-03、SGX ABI 5.31）
sgx_add_program(m7plane NAME "M7 plane select" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/m7plane.c)
# オブジェクトの回転・拡大縮小の試験（2026-12-03、SGX ABI 5.32）
sgx_add_program(objxform NAME "object transform" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/objxform.c)
# オブジェクト変形のベンチマーク（2026-12-03、SGX ABI 5.32）
sgx_add_program(xfbench NAME "object transform benchmark" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/xfbench.c)
# BG4 + M7 + 複数の変形オブジェクトのデモ（2026-12-03、SGX ABI 5.31/5.32）
sgx_add_program(xfdemo NAME "BG4 + M7 + objects demo" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/xfdemo.c)
# 31kHz 版（15kHz が映らないモニタ用。オブジェクト 2 個）
sgx_add_program(xfdemo31 NAME "BG4 + M7 + objects demo (31k)" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/xfdemo31.c)
foreach(_k mp3 vgm)
    if(_k STREQUAL "mp3")
        set(_mu 1)
    else()
        set(_mu 2)
    endif()
    sgx_add_program(mode8_${_k} NAME "testapp mode 8 ${_k}" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/mode8.c
        DEFINES TESTAPP_MODE=8 TESTAPP_MUSIC=${_mu} INCLUDES ${CMAKE_CURRENT_LIST_DIR}/testapp)
    sgx_add_program(mode9_${_k} NAME "testapp mode 9 ${_k}" SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/mode8.c
        DEFINES TESTAPP_MODE=9 TESTAPP_MUSIC=${_mu} INCLUDES ${CMAKE_CURRENT_LIST_DIR}/testapp)
endforeach()
# FB のプリミティブ描画の見本（2026-11-13、SGX ABI 5.3）。samples/ruby/gfxdemo.rb などと同じ絵
sgx_add_program(gfxdemo NAME "gfx demo" SOURCES ${CMAKE_CURRENT_LIST_DIR}/gfxdemo/gfxdemo.c)
# TrueType の見本（2026-12-02、ユーザー指示）。samples/{ruby,python,basic}/ttfdemo.* と同じ絵
sgx_add_program(ttfdemo NAME "ttfdemo" SOURCES ${CMAKE_CURRENT_LIST_DIR}/ttfdemo/ttfdemo.c)
# 確定 716 字の GJ 一覧（2026-12-03、α3）。基底と PUP の字形を並べ、選んだ PUP を入力行へ差し込む
sgx_add_program(gjlist NAME "GJ list" SOURCES ${CMAKE_CURRENT_LIST_DIR}/gjlist/gjlist.c)
# 日本語ワープロ Fumit（2026-12-03、α3）。エディット（モード 4）とレイアウト（モード 2）
# FLAGS 1 = SGX_F_ESC_KEY（2026-12-04）: ESC を Fumit が受ける（変換の取消・レイアウトから戻る・保存して終わる）。
# 無いとファームが ESC で止め、保存せずに終わっていた。止めるのは Shift+ESC
sgx_add_program(fumit NAME "Fumit" FLAGS 1 SOURCES ${CMAKE_CURRENT_LIST_DIR}/fumit/fumit.c)
# PDF ビュアー（2026-12-05、α3）。芯は scripts/host_pdf/ の PC の試しと同じ。ファイラーの .pdf で開く
# FLAGS 9 = SGX_F_ESC_KEY | SGX_F_FULL_TEXT（30 行目に状態の行）
sgx_add_program(pdfview NAME "PDF Viewer" FLAGS 9 SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/pdfview/pdfview.c ${CMAKE_CURRENT_LIST_DIR}/pdfview/pdf_obj.c
    ${CMAKE_CURRENT_LIST_DIR}/pdfview/pdf_font.c ${CMAKE_CURRENT_LIST_DIR}/pdfview/pdf_page.c
    ${CMAKE_CURRENT_LIST_DIR}/pdfview/pdf_crypt.c ${CMAKE_CURRENT_LIST_DIR}/pdfview/pdf_ras.c
    INCLUDES ${CMAKE_CURRENT_LIST_DIR}/pdfview ${CMAKE_SOURCE_DIR}/third_party/stb)
# NEON CIRCUIT の SGX 版（2026-11-15）。samples/ruby/neon_c/neon_c.rb と同じ絵。同じフォルダに NEON_CIRCUIT_POLY_8.DAT を置く
sgx_add_program(neon_c NAME "NEON CIRCUIT" SOURCES ${CMAKE_CURRENT_LIST_DIR}/neon_c/neon_c.c)
# S:/testapp の HAT.RB・M640.RB・MANDEL.RB の C 版（2026-10-25）
sgx_add_program(hat NAME "hat" FLAGS 4 SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/hat.c)
sgx_add_program(m640 NAME "m640" FLAGS 4 SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/m640.c)
sgx_add_program(mandel NAME "mandel" FLAGS 4 SOURCES ${CMAKE_CURRENT_LIST_DIR}/testapp/mandel.c)

# 負荷試験（2026-10-31、実機の標準の試し。scripts/stress_sgx.sh）: モード 3 で描画に負荷をかけ、オブジェクトを増減させながら、ファイルの読み書きを 60 秒
sgx_add_program(stress NAME "stress" SOURCES ${CMAKE_CURRENT_LIST_DIR}/stress/stress.c)

# CPU パワーの計測（2026-11-20、ユーザー指示）: 画面モードと音（無し / MP3 / YM2151 + C352 の VGM）の負荷の下で、
# Dhrystone 2.1（DMIPS = VAX MIPS）と Linpack の単精度・倍精度（MFLOPS）を測り、S:/SystemLogs/cpubench.csv に残す。
# 計算の本体は third_party の元の版をそのまま組む（Dhrystone は K&R の書き方なので -std=gnu89、main などをつなぎへ名前を替える）。
# FLAGS 17 = SGX_F_ESC_KEY | SGX_F_LOCALIZE。曲は同じフォルダの skyward_pulse.vgz / .mp3（resources/bench）
set(_dhry ${CMAKE_CURRENT_LIST_DIR}/../third_party/dhrystone)
sgx_add_program(cpubench NAME "CPU BENCH" FLAGS 17
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/cpubench/cpubench.c ${CMAKE_CURRENT_LIST_DIR}/cpubench/bench_dhry.c
            ${CMAKE_CURRENT_LIST_DIR}/cpubench/lp_sp.c ${CMAKE_CURRENT_LIST_DIR}/cpubench/lp_dp.c
            ${_dhry}/dhry_1.c ${_dhry}/dhry_2.c
            ${CMAKE_CURRENT_LIST_DIR}/cpubench/dhry0_1.c ${CMAKE_CURRENT_LIST_DIR}/cpubench/dhry0_2.c)
set_source_files_properties(${_dhry}/dhry_1.c ${_dhry}/dhry_2.c PROPERTIES COMPILE_OPTIONS
    "-std=gnu89;-w;-DTIME;-Dmain=dhry_main;-Dscanf=dhry_scanf;-Dprintf=dhry_printf;-Dmalloc=dhry_malloc;-Dtime=dhry_time;-include;${CMAKE_CURRENT_LIST_DIR}/cpubench/dhry_shim.h")
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/cpubench/dhry0_1.c ${CMAKE_CURRENT_LIST_DIR}/cpubench/dhry0_2.c PROPERTIES COMPILE_OPTIONS
    "-std=gnu89;-w;-DTIME;-I${_dhry}")
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/cpubench/lp_sp.c ${CMAKE_CURRENT_LIST_DIR}/cpubench/lp_dp.c PROPERTIES COMPILE_OPTIONS "-w")

# SGNO TRACKER（2026-11-04 にサブプロジェクトから取り込み、ビルトイン）。
# 画面モード 7 のテキスト、BSS が約 1.5MB（PSRAM）。ホスト試験は ~/Project/sgnano_tracker/tests/c。
set(_tracker ${CMAKE_CURRENT_LIST_DIR}/tracker)
sgx_add_program(tracker NAME "SGNO TRACKER" FLAGS 16
    SOURCES ${_tracker}/app.c ${_tracker}/audio.c ${_tracker}/instrument.c ${_tracker}/main.c
            ${_tracker}/pattern.c ${_tracker}/player.c ${_tracker}/song.c ${_tracker}/smf.c
            ${_tracker}/storage.c ${_tracker}/ui.c ${_tracker}/util.c
    INCLUDES ${_tracker})

# SGCALC（Lotus 1-2-3 風の表計算、2026-11-04 にサブプロジェクトから取り込み）。
# 画面モード 3、テキスト 30 行（SGX_F_FULL_TEXT）、UI は表示言語（SGX_F_LOCALIZE）、グラフは FB。ホスト試験は apps/sgcalc/Makefile。
file(GLOB _sgcalc_core ${CMAKE_CURRENT_LIST_DIR}/sgcalc/src/core/*.c)
file(GLOB _sgcalc_app ${CMAKE_CURRENT_LIST_DIR}/sgcalc/src/app/*.c)
sgx_add_program(sgcalc NAME "SGCALC" FLAGS 25 STACK 131072
    SOURCES ${_sgcalc_core} ${_sgcalc_app}
    INCLUDES ${CMAKE_CURRENT_LIST_DIR}/sgcalc/src ${CMAKE_CURRENT_LIST_DIR}/sgcalc/src/core ${CMAKE_CURRENT_LIST_DIR}/sgcalc/src/app
    OPTIONS -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -fno-builtin-malloc -Wno-format-truncation)

# 音のライブラリ sgnano-audio（BSD-3。2026-11-07 取り込み、2026-11-17 から本体の src/sgnano-audio）: MP3（minimp3）・Ogg Vorbis（stb_vorbis）の
# デコーダと ymfm（YM2203 / YM2151 / YM2149）。サブプロジェクトの中身は変えず、ソースをそのまま SGX のプログラムに組み込む
set(SGNANO_AUDIO_DIR "${CMAKE_SOURCE_DIR}/src/sgnano-audio")   # 2026-11-17 から本体の中（控えに残さない）
if(EXISTS "${SGNANO_AUDIO_DIR}/include/sgn_codec.h")
    set(_sa ${SGNANO_AUDIO_DIR})
    set(SGN_CODEC_SOURCES ${_sa}/src/common/sgn_common.c ${_sa}/src/codec/sgn_codec.c ${_sa}/src/codec/minimp3_impl.c
        ${_sa}/third_party/stb/stb_vorbis.c)
    set(SGN_INCLUDES ${_sa}/include ${_sa}/third_party/minimp3 ${_sa}/third_party/stb ${_sa}/third_party/ymfm/src)
    set_source_files_properties(${_sa}/third_party/stb/stb_vorbis.c ${_sa}/src/codec/minimp3_impl.c PROPERTIES COMPILE_OPTIONS "-w")
    # MPLAY.SGX: MP3 / Ogg Vorbis / WAV のプレイヤー（FileTypes.cfg の .mp3 .ogg .wav）。minimp3 はデコードの作業場をスタックに置くので 64KB（16KB で溢れた）
    # 2026-11-08: 鳴らすのはファームの音楽の口（ABI 4.4）。デコーダはファームの中なので、ここは画面とキーだけ
    sgx_add_program(mplay NAME "MPLAY" FLAGS 1 STACK 8192 SOURCES ${CMAKE_CURRENT_LIST_DIR}/mplay/mplay.c OPTIONS -O2)
else()
    message(STATUS "sgnano-audio not found at ${SGNANO_AUDIO_DIR}: MPLAY / VGMPLAY are not built")
endif()

# VGMPLAY.SGX: VGM / VGZ のプレイヤー（2026-11-07）。中身は VGM の再生エンジン src/audio/music（ファームの音楽の口と同じもの）:
# YM2203（sgnano-audio の sgn_fm）・YM2151 / YM2149 / YM2612 / YM2610 / YM2608 / OPL（ymfm）・
# SN76489 / NES APU / MSM5205 / OKIM6258 / OKIM6295 / SegaPCM / C140 / C352 / FDS / HuC6280 / K051649 / K054539（自前）。
# .vgz の展開は third_party/miniz の tinfl（MIT）
if(EXISTS "${SGNANO_AUDIO_DIR}/include/sgn_fm.h")
    set(_sa ${SGNANO_AUDIO_DIR})
    set(_ym ${CMAKE_SOURCE_DIR}/third_party/ymfm/src)   # sgnano の版（third_party/ymfm/UPSTREAM.md）
    set(_mu ${CMAKE_SOURCE_DIR}/src/audio/music)
    set(SGN_VGM_SOURCES ${_mu}/vgm_engine.c ${_mu}/vgm_pcm.c ${_mu}/vgm_extra.c ${_mu}/vgm_extra2.c ${_mu}/vgm_rf5c.c ${_mu}/vgm_ymfm.cpp ${_mu}/vgm_ymfm_opl.cpp ${_mu}/vgm_ymfm_opm.cpp
        ${_sa}/src/common/sgn_common.c
        ${_ym}/ymfm_opl.cpp ${_ym}/ymfm_pcm.cpp ${_ym}/ymfm_opm.cpp ${_ym}/ymfm_ssg.cpp ${_ym}/ymfm_misc.cpp ${_ym}/ymfm_adpcm.cpp
        ${CMAKE_SOURCE_DIR}/third_party/miniz/miniz_tinfl.c)
    set_source_files_properties(${_ym}/ymfm_opl.cpp ${_ym}/ymfm_pcm.cpp ${_ym}/ymfm_opm.cpp ${_ym}/ymfm_ssg.cpp ${_ym}/ymfm_misc.cpp ${_ym}/ymfm_adpcm.cpp
        ${CMAKE_SOURCE_DIR}/third_party/miniz/miniz_tinfl.c PROPERTIES COMPILE_OPTIONS "-w")
    sgx_add_program(vgmplay NAME "VGMPLAY" FLAGS 1 STACK 32768
        SOURCES ${CMAKE_CURRENT_LIST_DIR}/vgmplay/vgmplay.c ${SGN_VGM_SOURCES}
        INCLUDES ${SGN_INCLUDES} ${_mu} ${CMAKE_SOURCE_DIR}/third_party/miniz
        DEFINES MINIZ_NO_STDIO MINIZ_NO_TIME MINIZ_NO_ARCHIVE_APIS MINIZ_NO_ZLIB_COMPATIBLE_NAMES
        OPTIONS -O3 $<$<COMPILE_LANGUAGE:CXX>:-std=c++14 -fno-exceptions -fno-rtti -fno-threadsafe-statics>)
endif()

# SMF + サウンドフォント -> VGM / VGZ（2026-11-14、scripts/smf2vgm.py の C 版。中身 s2v.c はホストの試し scripts/test_smf2vgm_c.py と同じ）
sgx_add_program(smf2vgm NAME "SMF2VGM" FLAGS 1 STACK 65536
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/smf2vgm/main_sgx.c ${CMAKE_CURRENT_LIST_DIR}/smf2vgm/s2v.c
            ${CMAKE_CURRENT_LIST_DIR}/smf2vgm/s2v_args.c ${CMAKE_CURRENT_LIST_DIR}/smf2vgm/s2v_gz.c
            ${CMAKE_SOURCE_DIR}/third_party/miniz/miniz_tdef.c
    INCLUDES ${CMAKE_CURRENT_LIST_DIR}/smf2vgm ${CMAKE_SOURCE_DIR}/third_party/miniz
    DEFINES MINIZ_NO_STDIO MINIZ_NO_TIME MINIZ_NO_ARCHIVE_APIS MINIZ_NO_ZLIB_COMPATIBLE_NAMES
    OPTIONS -O2)


# C64 の SID の曲（2026-11-22、SPEC_sidplay.md。α3。6502 は apps/lib/cpu の共通部品）
sgx_add_program(sidplay NAME "SIDPLAY" FLAGS 1 STACK 32768
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/sidplay/sidplay_main.c
            ${CMAKE_CURRENT_LIST_DIR}/sidplay/sidfile.c
            ${CMAKE_CURRENT_LIST_DIR}/sidplay/c64.c
            ${CMAKE_CURRENT_LIST_DIR}/sidplay/sid.c
            ${CMAKE_CURRENT_LIST_DIR}/sidplay/wavout.c
            ${CMAKE_CURRENT_LIST_DIR}/sidplay/songlen.c
            ${CMAKE_CURRENT_LIST_DIR}/lib/cpu/cpu6502.c
    INCLUDES ${CMAKE_CURRENT_LIST_DIR}/sidplay ${CMAKE_CURRENT_LIST_DIR}/lib/cpu
    OPTIONS -O2)

# IBM PC/AT（386SX 仮定）+ 最小自前 BIOS + VGA エミュレータ（2026-12-06、α4）
sgx_add_program(pcemu NAME "PCEMU 386SX" FLAGS 1 STACK 32768
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/pcemu/pcemu.c
            ${CMAKE_CURRENT_LIST_DIR}/pcemu/cfgpc.c
            ${CMAKE_CURRENT_LIST_DIR}/pcemu/netdrv.c
            ${CMAKE_CURRENT_LIST_DIR}/pcemu/pc.c
            ${CMAKE_CURRENT_LIST_DIR}/pcemu/bios.c
            ${CMAKE_CURRENT_LIST_DIR}/pcemu/vga.c
            ${CMAKE_CURRENT_LIST_DIR}/lib/cpu/cpu386.c
    INCLUDES ${CMAKE_CURRENT_LIST_DIR}/pcemu ${CMAKE_CURRENT_LIST_DIR}/lib/cpu
    OPTIONS -O2 -DSGX_APP_ABI_MINOR=40)

# NEC PC-9801SX 互換（386SX / EGC / GDC / バスマウス / 軽量 22.05kHz OPNA+86PCM / FDD・多形式HDD R/W / ネットワークドライブ / .e98、2026-12-06）
sgx_add_program(pc98emu NAME "PC98EMU 386SX" FLAGS 1 STACK 32768
    SOURCES ${CMAKE_CURRENT_LIST_DIR}/pc98emu/pc98emu.c
            ${CMAKE_CURRENT_LIST_DIR}/pc98emu/pc98.c
            ${CMAKE_CURRENT_LIST_DIR}/pc98emu/bios98.c
            ${CMAKE_CURRENT_LIST_DIR}/pc98emu/egc.c
            ${CMAKE_CURRENT_LIST_DIR}/pc98emu/opna.c
            ${CMAKE_CURRENT_LIST_DIR}/pc98emu/opna_synth.c
            ${CMAKE_CURRENT_LIST_DIR}/pc98emu/disk98.c
            ${CMAKE_CURRENT_LIST_DIR}/pc98emu/cfg98.c
            ${CMAKE_CURRENT_LIST_DIR}/pc98emu/netdrv98.c
            ${CMAKE_CURRENT_LIST_DIR}/pc98emu/jis_tbl.c
            ${CMAKE_CURRENT_LIST_DIR}/lib/cpu/cpu386.c
            ${CMAKE_SOURCE_DIR}/src/storage/vimg_fmt.c
    INCLUDES ${CMAKE_CURRENT_LIST_DIR}/pc98emu
             ${CMAKE_CURRENT_LIST_DIR}/lib/cpu
             ${CMAKE_SOURCE_DIR}/src
             ${CMAKE_SOURCE_DIR}/src/audio/music
    OPTIONS -O3)


# ---- 別のリポジトリの SGX（2026-11-17、ユーザー指示で単体のリポジトリに分けた）----
# Doom（GPL-2.0 の doomgeneric）と wav2mp3（LGPL の LAME）は https://github.com/antarcticlion/sgnano_doomgeneric と
# https://github.com/antarcticlion/sgnano_wav2mp3 が元。sgnano とは SGX の API の表だけでつながり、それぞれが SDK の写しを持つ。
# ここでは隣のフォルダ（既定 ../sgnano_doomgeneric・../sgnano_wav2mp3、-DSGNANO_DOOM_DIR= / -DSGNANO_WAV2MP3_DIR= で変えられる）を
# それぞれの手順のまま ExternalProject で組み、できた .sgx を今までどおり build/sgx/ に写す。無ければ知らせて飛ばす。
# 置き場は CMake の控えに残さない（2026-11-17 の教訓: 残ると指定を変えても古い置き場が使われ続けた）
# 写しは build の段で（2026-12-19）。install の段に置くと、BUILD_BYPRODUCTS に挙げた .sgx が build の段で
# 変わらないのを見て ninja が install を省き、組み直しても build/sgx に古い .sgx が残った
include(ExternalProject)
if(NOT DEFINED SGNANO_DOOM_DIR)
    get_filename_component(SGNANO_DOOM_DIR "${CMAKE_SOURCE_DIR}/../sgnano_doomgeneric" ABSOLUTE)
endif()
if(NOT DEFINED SGNANO_WAV2MP3_DIR)
    get_filename_component(SGNANO_WAV2MP3_DIR "${CMAKE_SOURCE_DIR}/../sgnano_wav2mp3" ABSOLUTE)
endif()
if(EXISTS "${SGNANO_DOOM_DIR}/CMakeLists.txt")
    ExternalProject_Add(ext_doom
        SOURCE_DIR "${SGNANO_DOOM_DIR}"
        BINARY_DIR "${CMAKE_BINARY_DIR}/ext/doom"
        CMAKE_GENERATOR Ninja
        CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=${SGNANO_DOOM_DIR}/cmake/toolchain-arm-none-eabi.cmake
        BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target doom
                COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/sgx
                COMMAND ${CMAKE_COMMAND} -E copy_if_different <BINARY_DIR>/sgx/doom.sgx ${CMAKE_BINARY_DIR}/sgx/doom.sgx
        INSTALL_COMMAND ""
        BUILD_ALWAYS ON
        BUILD_BYPRODUCTS ${CMAKE_BINARY_DIR}/sgx/doom.sgx)
    message(STATUS "sgnano: DOOM.SGX from ${SGNANO_DOOM_DIR}")
else()
    message(STATUS "sgnano: ${SGNANO_DOOM_DIR} is not there; doom.sgx is not built (git clone https://github.com/antarcticlion/sgnano_doomgeneric next to sgnano)")
endif()
if(EXISTS "${SGNANO_WAV2MP3_DIR}/CMakeLists.txt")
    ExternalProject_Add(ext_wav2mp3
        SOURCE_DIR "${SGNANO_WAV2MP3_DIR}"
        BINARY_DIR "${CMAKE_BINARY_DIR}/ext/wav2mp3"
        CMAKE_GENERATOR Ninja
        CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=${SGNANO_WAV2MP3_DIR}/cmake/arm-none-eabi.cmake
                   -DWAV2MP3_BUILD_HOST=OFF -DWAV2MP3_BUILD_SGX=ON
        BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target wav2mp3
                COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/sgx
                COMMAND ${CMAKE_COMMAND} -E copy_if_different <BINARY_DIR>/sgx/wav2mp3.sgx ${CMAKE_BINARY_DIR}/sgx/wav2mp3.sgx
        INSTALL_COMMAND ""
        BUILD_ALWAYS ON
        BUILD_BYPRODUCTS ${CMAKE_BINARY_DIR}/sgx/wav2mp3.sgx)
    message(STATUS "sgnano: WAV2MP3.SGX from ${SGNANO_WAV2MP3_DIR}")
else()
    message(STATUS "sgnano: ${SGNANO_WAV2MP3_DIR} is not there; wav2mp3.sgx is not built (git clone https://github.com/antarcticlion/sgnano_wav2mp3 next to sgnano)")
endif()
