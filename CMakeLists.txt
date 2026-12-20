cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD sgnano_rp2350b CACHE STRING "Board type")
set(PICO_BOARD_HEADER_DIRS ${CMAKE_CURRENT_LIST_DIR}/boards)
set(PICO_PLATFORM rp2350-arm-s)

# 静的解析（cppcheck 等）が参照する compile_commands.json を出す（T2・2026-09-27）
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(pico_sdk_import.cmake)

project(sgnano C CXX ASM)
set(CMAKE_C_STANDARD 11)

# 製品版の名前とビルド ID（2026-11-17、α1 の A1/A2）。開発中は -dirty が付く。
set(SGNANO_RELEASE_NAME "Alpha-4 Release Technology Preview 2026.12" CACHE STRING "product display name")
set(SGNANO_RELEASE_ID "alpha4-2026.12" CACHE STRING "release ID")
execute_process(COMMAND git rev-parse --short HEAD
                WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
                OUTPUT_VARIABLE SGNANO_GIT_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT SGNANO_GIT_COMMIT)
    set(SGNANO_GIT_COMMIT "unknown")
endif()
execute_process(COMMAND git status --porcelain --untracked-files=no
                WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
                OUTPUT_VARIABLE SGNANO_GIT_STATUS OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(SGNANO_GIT_STATUS)
    set(SGNANO_GIT_DIRTY "-dirty")
else()
    set(SGNANO_GIT_DIRTY "")
endif()
set(SGNANO_BUILD_ID "${SGNANO_RELEASE_ID}+g${SGNANO_GIT_COMMIT}${SGNANO_GIT_DIRTY}")
configure_file(${CMAKE_CURRENT_LIST_DIR}/src/app/release.h.in
               ${CMAKE_CURRENT_BINARY_DIR}/generated/release.h @ONLY)
include_directories(${CMAKE_CURRENT_BINARY_DIR}/generated)

# USB の列挙がうまくいかないときの診断（TinyUSB のログ。1=要点、2=詳しく）。
# SDK の tinyusb は CMake 変数 LOG から CFG_TUSB_DEBUG を決めるので、
# **pico_sdk_init() より前に**セットしないと効かない
# （SDK が -DCFG_TUSB_DEBUG=0 をコマンドラインで付けてしまい、tusb_config.h の #ifndef では上書きできない）。
# TinyUSB の診断レベル。既定 1 = assert が失敗したときに「関数名 行番号: ASSERT FAILED」を出す
# （+1.8KB だけなので既定で入れておく。2 にすると列挙の経過をすべて出す）
# TinyUSB のログを UART ではなく RAM に貯めるか（列挙の失敗を追うとき用。4KB 使う）
# 【2026-09-25 から既定 ON】4KB 使うが、列挙が黙って失敗したときに原因を一撃で出せる。
# 実際これでハブ記述子のバグ（usbfix.c）にたどり着いた。切るなら -DSGNANO_USB_LOG_RAM=OFF。
option(SGNANO_USB_LOG_RAM "keep TinyUSB log in a RAM ring buffer" ON)
option(SGNANO_SKIP_UNUSED_INT_OUT "do not open interrupt OUT endpoints we never use" ON)
# ログの日本語を UTF-8 で出す（端末を UTF-8 表示に変更したため）。OFF でエスケープ表記。
option(SGNANO_LOG_UTF8 "print non-ASCII log text as UTF-8" ON)
# 制御転送の生死確認の間隔（ms、0 で無効）。切り分け用に外から変えられるようにした。
set(SGNANO_USB_STUCK_CHECK_MS "1000" CACHE STRING "control-transfer liveness probe interval (ms, 0 = off)")
# 【2026-10-09】4096 -> 2048（USB メモリの裏読みのコードを SRAM に置くため。テスト用アプリのローレゾ面が開けなくなった）
set(SGNANO_USB_LOG_BYTES "2048" CACHE STRING "size of the TinyUSB RAM log ring buffer")
# 光学ドライブ: 音声トラックへ READ(10) を出さない（出すとドライブが固まる）。0 は立て直しを試すときだけ
set(SGNANO_UFI_AUDIO_GUARD "1" CACHE STRING "refuse READ(10) on audio tracks of an optical disc (0 = send it, to test the recovery)")

# DualShock 3 の有効化コマンドをマウント時に自動で送るか。
# 応答しない機器では制御転送が詰まるので既定 OFF（J キーで手動送信できる）
option(SGNANO_PAD_DS3_AUTO "send the DualShock 3 enable command on mount" ON)

# こちらが USB に足した仕掛けを全部止める（素の TinyUSB に近づけて切り分けるため）
option(SGNANO_USB_MINIMAL "disable all of our USB add-ons (diagnostic)" OFF)

# 切り分け用: 映像を起動せず USB だけ動かす
option(SGNANO_DIAG_USB_ONLY "do not start the video path; run USB only (diagnostic)" OFF)

# 切り分け用: マウス以外の HID にレポートを要求しない
option(SGNANO_HID_MOUSE_ONLY "poll only the mouse HID interface (diagnostic)" OFF)

# 入力が完全に途絶えたらホストを作り直すまでの時間（ミリ秒、0 で無効）。
# ハブ2段カスケードで全 HID が同時に黙る現象への対処。無操作と区別できないので既定 0。
set(SGNANO_USB_IDLE_RESTART_MS "0" CACHE STRING "restart USB host after N ms of no HID report (0 = off)")

# ハブ越しロースピードの割り込み EP を張り直す間隔（ミリ秒、0 で無効）

# ハブ越しロースピードのマウスを GET_REPORT(制御転送)で読む。
# 【2026-11-07】既定 ON。Microsoft 045E:0083 はこの道でしか読めない（割り込みの転送が数回で止まる）。GET_REPORT に答えない
# マウス（093A:2510）は 10 回続けて失敗するとこの道をやめるので、ON でも困らない
option(SGNANO_MOUSE_CTRL_POLL "read the mouse with GET_REPORT over control transfers" ON)

set(SGNANO_USB_DEBUG "1" CACHE STRING "TinyUSB debug level (0=off, 1=assert messages, 2=full trace)")
if(SGNANO_USB_DEBUG)
    set(LOG ${SGNANO_USB_DEBUG})
    message(STATUS "sgnano: TinyUSB debug level = ${SGNANO_USB_DEBUG}")
endif()

# TinyUSB は pico-sdk に付いてくる 0.18.0 ではなく、差分を当てたマスターを使う（docs/BUILDING.md）。指定が無いと
# 0.18.0 が選ばれ、midi_usb_host.c などが組めない（2026-12-18 に build/ を構成し直して起きた）。
# 【2026-12-19 ユーザー決定】指定が無ければ、scripts/tinyusb_patch.sh と同じ ~/tinyusb-master を既定にする
if(NOT PICO_TINYUSB_PATH AND NOT DEFINED ENV{PICO_TINYUSB_PATH})
    if(EXISTS "$ENV{HOME}/tinyusb-master/src/tusb.h")
        set(PICO_TINYUSB_PATH "$ENV{HOME}/tinyusb-master" CACHE PATH "TinyUSB checkout with the sgnano patch")
    else()
        message(FATAL_ERROR "PICO_TINYUSB_PATH is not set and ~/tinyusb-master does not exist (docs/BUILDING.md, sections 2 and 3)")
    endif()
endif()
if(PICO_TINYUSB_PATH)
    message(STATUS "sgnano: TinyUSB = ${PICO_TINYUSB_PATH}")
endif()

pico_sdk_init()

add_executable(sgnano
    src/main.c
    src/board/board.c
    src/backpack/backpack.c
    src/midi/midi.c
    src/midi/midi_usb_host.c
    src/gpio/userio.c
    src/gpio/mculink_fw.c
    ${CMAKE_CURRENT_LIST_DIR}/../mculink/src/core/ml_crc32.c
    ${CMAKE_CURRENT_LIST_DIR}/../mculink/src/core/ml_ring.c
    ${CMAKE_CURRENT_LIST_DIR}/../mculink/src/core/ml_frame.c
    ${CMAKE_CURRENT_LIST_DIR}/../mculink/src/core/ml_link.c
    ${CMAKE_CURRENT_LIST_DIR}/../mculink/src/ports/rp2/ml_port_rp2_pio.c
    ${CMAKE_CURRENT_LIST_DIR}/../mculink/src/ports/rp2/ml_port_rp2_native.c
    src/mem/vmem.c
    src/mem/appmem.c
    src/filer/filer.c
    src/filer/ftask.c
    src/filer/fchrome.c
    src/input/uartraw.c
    src/input/uartcon.c
    src/rtos/mb_pico_adapter.c
    src/filer/fio.c
    src/filer/fwork.c
    src/filer/sgremote_work.c
    src/filer/fpng.c
    src/filer/fwallpaper.c
    src/filer/fcopy.c
    src/filer/ftree.c
    src/filer/fjob.c
    src/filer/fdel.c
    src/filer/frender.c
    src/filer/finstall.c
    src/filer/farc.c
    src/filer/fvgm.c
    src/filer/fsmf.c
    src/filer/fshot.c
    src/filer/fsplit.c
    src/filer/fload.c
    src/filer/ftext.c
    src/filer/fdisasm.c
    src/filer/flicense.c
    src/filer/fja.c
    src/filer/fstr.c
    src/sgx/sgx.c
    src/sgx/cpu_guess.c
    src/sgx/sgx_fmt.c
    src/sgx/sgx_heap_fw.c
    src/sgx/sgx_strtod.c
    src/sgx/sgx_file_select.c
    src/sgx/sgx_char_select.c
    src/ipc/ipc.c
    src/sgx/sgx_fft.c
    src/sgx/sgx_store.c
    src/sgx/sgx_ovl_fw.c
    src/dsp/fft_f32.c
    src/dsp/fft_f32.S
    src/dsp/fft_tab.c
    src/dsp/fft_work.c
    src/filer/fata.c
    src/filer/fadc.c
    src/filer/sjis_tbl.c
    src/app/report.c
    src/app/crash.c
    src/app/diag.c
    src/video/vga.c
    src/video/timing.c
    src/video/screen.c
    src/video/vga_pio_gen.c
    src/video/render.c
    src/core0/c0task.c
    src/core0/c0task_m33.S
    src/rtos/mb_kernel.c
    src/rtos/mb_prof.c
    src/rtos/mb_port_m33.c
    src/rtos/mb_port_m33.S
    src/rtos/mb_port_rp2350.c
    src/video/video.c
    src/video/lowres.c
    src/video/lowres_m7.c
    src/video/lowres_m33.S
    src/video/bitmap8.c
    src/storage/sysdisk.c
    src/storage/vimg_fmt.c
    src/storage/vimg.c
    src/video/lowres_ref.c
    src/video/fonts/font128_set_normal.c
    src/video/fonts/font128_set_bold2_alt.c
    src/video/fonts/font128_set_bold_italic.c
    src/video/testpattern.c
    src/video/font.c
    src/video/ddc.c
    src/video/mcursor.c
    src/app/banner.c
    src/app/banner_job.c
    src/app/rtc.c
    src/app/rtcsave.c
    src/filer/fclock.c
    src/filer/fcdviz.c
    src/filer/fcdviz_task.c
    src/filer/fedit.c
    src/filer/fsyntax.c
    src/filer/ime.c
    src/filer/imecand.c
    src/filer/imeheap.c
    src/filer/kbdcfg.c
    src/filer/settings.c
    src/filer/fassoc.c
    src/filer/fmenu.c
    src/filer/fdrvfix.c
    src/filer/fstartup.c
    src/net/ecm_drv.c
    src/net/ecm.c
    src/video/text.c
    src/psram/psram.c
    src/audio/audio.c
    src/audio/audio_poll.c
    src/audio/sndmgr.c
    src/audio/sndseq.c
    src/audio/adcin.c
    src/audio/music/music.c
    src/audio/music/music_cfg.c
    src/audio/music/music_meta.c
    src/audio/music/vgm_engine.c
    src/audio/music/vgm_pcm.c
    src/audio/music/vgm_extra.c
    src/audio/music/vgm_extra2.c
    src/audio/music/vgm_rf5c.c
    src/audio/music/vgm_ymfm.cpp
    src/audio/music/vgm_opn_dispatch.c
    src/audio/music/vgm_ymfm_opl.cpp
    src/audio/music/vgm_opl_dispatch.c
    src/audio/music/vgm_ymfm_opm.cpp
    src/audio/music/vgm_opm_dispatch.c
    src/audio/music/vgm_pcm2_dispatch.c
    src/audio/music/codec_mp3_dispatch.c
    src/mod/sgmod.c
    src/mod/dynload.c
    src/audio/music/vgm_wav.c
    src/audio/music/vgm_unpack.c
    src/audio/music/vgm_cxxstub.c
    third_party/miniz/miniz_tinfl.c
    src/input/usbkbd.c
    src/input/ansikey.c
    src/input/sgremote.c
    src/input/usbhost.c
    src/input/usbwatch.c
    src/input/usbhw.c
    src/input/usbdiag.c
    src/input/usblog.c
    src/input/usbmouse.c
    src/input/usbtablet.c
    src/input/usbpad.c
    src/input/usbmsc.c
    src/input/msc512.c
    src/input/usbata.c
    src/input/usbata_hook.c
    src/input/usbpart.c
    src/input/usbserial.c
    src/fs/fscore.c
    src/fs/exfat.c
    src/fs/ntfs.c
    src/input/usbfat.c
    src/image/png.c
    # FB のプリミティブ描画（2026-11-13、SPEC_gfx.md）
    src/gfx/gfx_core.c src/gfx/gfx_path.c src/gfx/gfx_raster.c src/gfx/gfx_stroke.c src/gfx/gfx_shape.c src/gfx/gfx_blt.c
    src/gfx/gfx_image.c src/gfx/gfx_tiff.c src/gfx/gfx_text.c src/gfx/gfx_font.c src/gfx/gfx_font_rom.c src/gfx/gfx_ttf.c src/gfx/gfx_sys.c
    # 2026-12-05: 画像の EXIF・WebP（libwebp）・書き出し（PNG / JPEG / GIF / TIFF / WebP / BMP）・変形
    src/gfx/gfx_exif.c src/gfx/gfx_webp.c src/gfx/gfx_save.c src/gfx/gfx_xform.c
    src/input/usbufi.c
    src/input/usbapp.c
    src/input/usbiso.c
    src/input/isofs.c
    src/input/usbfix.c
)

pico_generate_pio_header(sgnano ${CMAKE_CURRENT_LIST_DIR}/src/video/vga.pio)
pico_generate_pio_header(sgnano ${CMAKE_CURRENT_LIST_DIR}/src/audio/pt8211.pio)

target_include_directories(sgnano PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src)
target_include_directories(sgnano PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../mculink/include)
target_include_directories(sgnano PRIVATE ${CMAKE_CURRENT_LIST_DIR}/third_party)   # stb/stb_image.h（gfx）
# libwebp（2026-12-05、BSD 3 条項、third_party/libwebp/UPSTREAM.md）: C の版だけ。確保は gfx の口（PSRAM）へ。
# コードと表は third_party の決まりでフラッシュ（ld/placement.cmake）
file(GLOB SGNANO_WEBP_SRC
    ${CMAKE_CURRENT_LIST_DIR}/third_party/libwebp/src/dec/*.c
    ${CMAKE_CURRENT_LIST_DIR}/third_party/libwebp/src/enc/*.c
    ${CMAKE_CURRENT_LIST_DIR}/third_party/libwebp/src/dsp/*.c
    ${CMAKE_CURRENT_LIST_DIR}/third_party/libwebp/src/utils/*.c
    ${CMAKE_CURRENT_LIST_DIR}/third_party/libwebp/src/demux/demux.c
    ${CMAKE_CURRENT_LIST_DIR}/third_party/libwebp/sharpyuv/*.c)
target_sources(sgnano PRIVATE ${SGNANO_WEBP_SRC})
set_source_files_properties(${SGNANO_WEBP_SRC} PROPERTIES
    COMPILE_DEFINITIONS "WEBP_SGNANO_ALLOC;WEBP_DISABLE_STATS"
    COMPILE_OPTIONS "-w;-Os")
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/src/gfx/gfx_webp.c PROPERTIES
    INCLUDE_DIRECTORIES ${CMAKE_CURRENT_LIST_DIR}/third_party/libwebp)
target_include_directories(sgnano PRIVATE ${CMAKE_CURRENT_LIST_DIR}/third_party/libwebp)
# M33BEATOS（core1 の RTOS、2026-10-17）。アイドルのタスクのスタックは 512 バイト（SRAM が少ないので。割り込みは core1 の MSP で動く）
target_include_directories(sgnano PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/rtos)
target_compile_definitions(sgnano PRIVATE MB_IDLE_STACK=128u)
# panic の文を再起動をまたいで残す（src/app/crash.c、2026-10-24）。SDK の panic() が呼ぶ
target_compile_definitions(sgnano PRIVATE PICO_PANIC_FUNCTION=sgnano_panic)

# IP の処理（2026-10-10）: lwIP（既定）か、小さな自前の処理（DHCP・ARP・ping だけ、src/net/net.c）。
# lwIP は NO_SYS で、処理はアプリ時間だけ・ヒープは PSRAM（src/net/lwipopts.h）。コードはフラッシュ（下のリンカの並び）
option(SGNANO_NET_LWIP "use lwIP for the LAN adapter (TCP); OFF = the small DHCP/ARP/ping stack" ON)
if (SGNANO_NET_LWIP)
    target_sources(sgnano PRIVATE src/net/netstack_lwip.c ${PICO_LWIP_PATH}/src/netif/ethernet.c ${PICO_LWIP_PATH}/src/apps/sntp/sntp.c)
    target_include_directories(sgnano PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/net)   # lwipopts.h
    target_link_libraries(sgnano pico_lwip_core pico_lwip_core4 pico_lwip_arch)
else()
    target_sources(sgnano PRIVATE src/net/net.c)
endif()

target_compile_options(sgnano PRIVATE -Wall -Wextra)

# mruby/c とバイトコードコンパイラ（2026-10-11、SPEC_mruby.md）。third_party/ の版は third_party/VERSIONS.md。
# コードと定数はフラッシュ（下のリンカの並び）、ヒープ・スタック・ソースは PSRAM。設定は src/ruby/defines.txt（ホスト試験と共通）。
# ほかのファイルとヘッダの名前がぶつからないよう（mruby/c の value.h・error.h など）、インクルードの道はこのソースだけに付ける
option(SGNANO_RUBY "mruby/c and the bytecode compiler (run .rb / .mrb from the filer)" ON)
# 【試作 2026-10-16】VM を mruby 4.0.0 に差し替える構成。mruby は tools/mruby/build.sh で build_mruby/ に組む（設定は tools/mruby/rp2350.rb）。
# ファイル操作（File / Dir / IO）はまだ入れていない。既定は mruby/c
# 2026-10-16 から mruby が既定（mrubyc は以前の mruby/c 4.0.0 + mruby-compiler2。比べ・戻すとき用に残す。SPEC_mruby.md）
set(SGNANO_RUBY_VM "mruby" CACHE STRING "Ruby VM: mruby (default) or mrubyc")
set(SGNANO_MRUBY_DIR "${CMAKE_CURRENT_LIST_DIR}/build_mruby" CACHE PATH "mruby build (source in mruby-4.0.0/, output in out/rp2350/)")
set(SGNANO_MRUBY_OUT "${SGNANO_MRUBY_DIR}/out" CACHE PATH "mruby build output (out/ = -Os, out_o2/ = -O2)")
# mbedTLS（TLS 1.2 クライアント、2026-10-30）。SDK の pico_mbedtls は全ソースを利用側へ足すので、
# 使うソースだけの静的ライブラリにして、リンカが必要な物だけ引き込むようにする。
set(SGNANO_MBEDTLS_DIR "${PICO_MBEDTLS_PATH}/library")
add_library(sgnano_mbedtls STATIC
    ${SGNANO_MBEDTLS_DIR}/ssl_tls.c
    ${SGNANO_MBEDTLS_DIR}/ssl_msg.c
    ${SGNANO_MBEDTLS_DIR}/ssl_client.c
    ${SGNANO_MBEDTLS_DIR}/ssl_tls12_client.c
    ${SGNANO_MBEDTLS_DIR}/ssl_ciphersuites.c
    ${SGNANO_MBEDTLS_DIR}/aes.c
    ${SGNANO_MBEDTLS_DIR}/gcm.c
    ${SGNANO_MBEDTLS_DIR}/cipher.c
    ${SGNANO_MBEDTLS_DIR}/cipher_wrap.c
    ${SGNANO_MBEDTLS_DIR}/sha1.c
    ${SGNANO_MBEDTLS_DIR}/sha256.c
    ${SGNANO_MBEDTLS_DIR}/sha512.c
    ${SGNANO_MBEDTLS_DIR}/md.c
    ${SGNANO_MBEDTLS_DIR}/bignum.c
    ${SGNANO_MBEDTLS_DIR}/bignum_core.c
    ${SGNANO_MBEDTLS_DIR}/ecp.c
    ${SGNANO_MBEDTLS_DIR}/ecp_curves.c
    ${SGNANO_MBEDTLS_DIR}/ecdh.c
    ${SGNANO_MBEDTLS_DIR}/ecdsa.c
    ${SGNANO_MBEDTLS_DIR}/rsa.c
    ${SGNANO_MBEDTLS_DIR}/rsa_alt_helpers.c
    ${SGNANO_MBEDTLS_DIR}/pk.c
    ${SGNANO_MBEDTLS_DIR}/pk_wrap.c
    ${SGNANO_MBEDTLS_DIR}/pk_ecc.c
    ${SGNANO_MBEDTLS_DIR}/pkparse.c
    ${SGNANO_MBEDTLS_DIR}/asn1parse.c
    ${SGNANO_MBEDTLS_DIR}/asn1write.c
    ${SGNANO_MBEDTLS_DIR}/oid.c
    ${SGNANO_MBEDTLS_DIR}/x509.c
    ${SGNANO_MBEDTLS_DIR}/x509_crt.c
    ${SGNANO_MBEDTLS_DIR}/pem.c
    ${SGNANO_MBEDTLS_DIR}/base64.c
    ${SGNANO_MBEDTLS_DIR}/entropy.c
    ${SGNANO_MBEDTLS_DIR}/ctr_drbg.c
    ${SGNANO_MBEDTLS_DIR}/platform.c
    ${SGNANO_MBEDTLS_DIR}/platform_util.c
    ${SGNANO_MBEDTLS_DIR}/constant_time.c
    ${SGNANO_MBEDTLS_DIR}/error.c
    ${CMAKE_CURRENT_LIST_DIR}/src/net/mbedtls_platform.c
)
target_include_directories(sgnano_mbedtls PUBLIC ${PICO_MBEDTLS_PATH}/include PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src)
target_compile_definitions(sgnano_mbedtls PRIVATE MBEDTLS_CONFIG_FILE="${CMAKE_CURRENT_LIST_DIR}/src/net/mbedtls_sgnano_config.h")
target_link_libraries(sgnano_mbedtls PRIVATE pico_stdlib)
target_link_libraries(sgnano sgnano_mbedtls)

# sgnanoime（2026-11-03）: サブプロジェクトのカナ漢字変換。辞書は USB の SgnanoIME に置く。
# 音のライブラリ sgnano-audio（サブプロジェクト、BSD-3。2026-11-07）: 音楽の口（src/audio/music）の MP3 / Ogg Vorbis のデコーダと
# YM2203（sgn_fm）・ymfm（YM2151 / YM2149）。中身は変えず、ソースをそのまま組み込む（コードと表はフラッシュ。ld/placement.cmake）
set(SGNANO_AUDIO_DIR "${CMAKE_CURRENT_LIST_DIR}/src/sgnano-audio")   # 2026-11-17 から本体の中（控えに残さない: 古い ../sgnano-audio が残って使われた）
if(NOT EXISTS "${SGNANO_AUDIO_DIR}/include/sgn_codec.h")
    message(FATAL_ERROR "sgnano-audio is not found: ${SGNANO_AUDIO_DIR}")
endif()
set(_sa "${SGNANO_AUDIO_DIR}")
set(_ym "${CMAKE_CURRENT_LIST_DIR}/third_party/ymfm/src")   # sgnano の版（2026-11-08 にサブプロジェクトから写して手を入れる。third_party/ymfm/UPSTREAM.md）
set(_sa_srcs ${_sa}/src/common/sgn_common.c ${_sa}/src/codec/sgn_codec.c ${_sa}/src/codec/minimp3_impl.c ${_sa}/third_party/stb/stb_vorbis.c
    ${_ym}/ymfm_opl.cpp ${_ym}/ymfm_pcm.cpp ${_ym}/ymfm_opm.cpp ${_ym}/ymfm_ssg.cpp ${_ym}/ymfm_misc.cpp ${_ym}/ymfm_adpcm.cpp)
target_sources(sgnano PRIVATE ${_sa_srcs})
set_source_files_properties(${_sa_srcs} ${CMAKE_CURRENT_LIST_DIR}/third_party/miniz/miniz_tinfl.c PROPERTIES COMPILE_OPTIONS "-w")
set_source_files_properties(${_sa_srcs} ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_ymfm.cpp ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_ymfm_opl.cpp ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_ymfm_opm.cpp PROPERTIES COMPILE_OPTIONS "-w;$<$<COMPILE_LANGUAGE:CXX>:-std=c++14;-fno-exceptions;-fno-rtti;-fno-threadsafe-statics>")
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_ymfm.cpp PROPERTIES COMPILE_DEFINITIONS "SGNANO_OPN_FLASH_FALLBACK=1")
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_ymfm_opl.cpp PROPERTIES COMPILE_DEFINITIONS "SGNANO_OPL_FLASH_FALLBACK=1")
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_ymfm_opm.cpp PROPERTIES COMPILE_DEFINITIONS "SGNANO_OPM_FLASH_FALLBACK=1")
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_extra2.c PROPERTIES COMPILE_DEFINITIONS "SGNANO_PCM2_FLASH_FALLBACK=1")
set_source_files_properties(${_sa}/src/codec/minimp3_impl.c PROPERTIES COMPILE_DEFINITIONS "SGNANO_MP3_FLASH_FALLBACK=1")

# 動的 SRAM ローダブルドライバー第 1 号: "ymfm.opl"（YM3526 / YM3812 / YMF262、2026-11-27）
# 番地 0 ベースで再配置可能 ELF を組み、sgmod_pack.py で CRC32 付き C 配列化してフラッシュへ埋め込む
set(_sgmod_opl_elf "${CMAKE_BINARY_DIR}/generated/sgmod_ymfm_opl.elf")
set(_sgmod_opl_c   "${CMAKE_BINARY_DIR}/generated/sgmod_ymfm_opl.c")
add_custom_command(
    OUTPUT "${_sgmod_opl_elf}" "${_sgmod_opl_c}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/generated"
    COMMAND ${CMAKE_CXX_COMPILER}
        -mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp
        -O2 -DNDEBUG -std=c++14 -fno-exceptions -fno-rtti -fno-threadsafe-statics
        -fno-pic -mword-relocations -ffunction-sections -fdata-sections -w
        -I${CMAKE_CURRENT_LIST_DIR}/src -I${CMAKE_CURRENT_LIST_DIR}/src/audio/music -I${_ym}
        -nostdlib -Wl,-q,-T,${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.ld,--gc-sections
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_ymfm_opl_mod.cpp
        ${_ym}/ymfm_opl.cpp
        -o "${_sgmod_opl_elf}"
    COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/scripts/sgmod_pack.py "${_sgmod_opl_elf}" "${_sgmod_opl_c}" sgmod_ymfm_opl_blob
    DEPENDS
        ${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.ld
        ${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.h
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_opl_mod.h
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_ymfm_opl_mod.cpp
        ${_ym}/ymfm_opl.cpp
        ${CMAKE_CURRENT_LIST_DIR}/scripts/sgmod_pack.py
    COMMENT "Building relocatable SRAM driver ymfm.opl"
    VERBATIM
)
target_sources(sgnano PRIVATE "${_sgmod_opl_c}")

# 動的 SRAM ローダブルドライバー第 2 号: "ymfm.opm"（YM2151、2026-11-27）
set(_sgmod_opm_elf "${CMAKE_BINARY_DIR}/generated/sgmod_ymfm_opm.elf")
set(_sgmod_opm_c   "${CMAKE_BINARY_DIR}/generated/sgmod_ymfm_opm.c")
add_custom_command(
    OUTPUT "${_sgmod_opm_elf}" "${_sgmod_opm_c}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/generated"
    COMMAND ${CMAKE_CXX_COMPILER}
        -mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp
        -O2 -DNDEBUG -std=c++14 -fno-exceptions -fno-rtti -fno-threadsafe-statics
        -fno-pic -mword-relocations -ffunction-sections -fdata-sections -w
        -I${CMAKE_CURRENT_LIST_DIR}/src -I${CMAKE_CURRENT_LIST_DIR}/src/audio/music -I${_ym}
        -nostdlib -Wl,-q,-T,${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.ld,--gc-sections
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_ymfm_opm_mod.cpp
        ${_ym}/ymfm_opm.cpp
        -o "${_sgmod_opm_elf}"
    COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/scripts/sgmod_pack.py "${_sgmod_opm_elf}" "${_sgmod_opm_c}" sgmod_ymfm_opm_blob
    DEPENDS
        ${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.ld
        ${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.h
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_opm_mod.h
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_ymfm_opm_mod.cpp
        ${_ym}/ymfm_opm.cpp
        ${CMAKE_CURRENT_LIST_DIR}/scripts/sgmod_pack.py
    COMMENT "Building relocatable SRAM driver ymfm.opm"
    VERBATIM
)
target_sources(sgnano PRIVATE "${_sgmod_opm_c}")

# 動的 SRAM ローダブルドライバー第 3 号: "ymfm.opn"（YM2203 / YM2608 / YM2610 / YM2612 / YM2149 / AY-3-8910、2026-11-27）
set(_sgmod_opn_elf "${CMAKE_BINARY_DIR}/generated/sgmod_ymfm_opn.elf")
set(_sgmod_opn_c   "${CMAKE_BINARY_DIR}/generated/sgmod_ymfm_opn.c")
add_custom_command(
    OUTPUT "${_sgmod_opn_elf}" "${_sgmod_opn_c}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/generated"
    COMMAND ${CMAKE_CXX_COMPILER}
        -mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp
        -O2 -DNDEBUG -std=c++14 -fno-exceptions -fno-rtti -fno-threadsafe-statics
        -fno-pic -mword-relocations -ffunction-sections -fdata-sections -w
        -I${CMAKE_CURRENT_LIST_DIR}/src -I${CMAKE_CURRENT_LIST_DIR}/src/audio/music -I${_ym}
        -nostdlib -Wl,-q,-T,${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.ld,--gc-sections
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_ymfm_opn_mod.cpp
        ${_ym}/ymfm_ssg.cpp
        ${_ym}/ymfm_adpcm.cpp
        ${_ym}/ymfm_misc.cpp
        -o "${_sgmod_opn_elf}"
    COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/scripts/sgmod_pack.py "${_sgmod_opn_elf}" "${_sgmod_opn_c}" sgmod_ymfm_opn_blob
    DEPENDS
        ${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.ld
        ${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.h
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_opn_mod.h
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_ymfm_opn_mod.cpp
        ${_ym}/ymfm_opn.cpp
        ${_ym}/ymfm_ssg.cpp
        ${_ym}/ymfm_adpcm.cpp
        ${_ym}/ymfm_misc.cpp
        ${CMAKE_CURRENT_LIST_DIR}/scripts/sgmod_pack.py
    COMMENT "Building relocatable SRAM driver ymfm.opn"
    VERBATIM
)
target_sources(sgnano PRIVATE "${_sgmod_opn_c}")

# 動的 SRAM ローダブルドライバー第 4 号: "codec.mp3"（minimp3 デコーダ、2026-11-27）
set(_sgmod_mp3_elf "${CMAKE_BINARY_DIR}/generated/sgmod_codec_mp3.elf")
set(_sgmod_mp3_c   "${CMAKE_BINARY_DIR}/generated/sgmod_codec_mp3.c")
add_custom_command(
    OUTPUT "${_sgmod_mp3_elf}" "${_sgmod_mp3_c}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/generated"
    COMMAND ${CMAKE_C_COMPILER}
        -mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp
        -O2 -DNDEBUG -fno-pic -mword-relocations -ffunction-sections -fdata-sections -w
        -I${CMAKE_CURRENT_LIST_DIR}/src -I${CMAKE_CURRENT_LIST_DIR}/src/audio/music -I${_sa}/third_party/minimp3
        -nostdlib -Wl,-q,-T,${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.ld,--gc-sections
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/codec_mp3_mod.c
        -o "${_sgmod_mp3_elf}"
    COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/scripts/sgmod_pack.py "${_sgmod_mp3_elf}" "${_sgmod_mp3_c}" sgmod_codec_mp3_blob
    DEPENDS
        ${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.ld
        ${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.h
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/codec_mp3_mod.h
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/codec_mp3_mod.c
        ${_sa}/third_party/minimp3/minimp3.h
        ${CMAKE_CURRENT_LIST_DIR}/scripts/sgmod_pack.py
    COMMENT "Building relocatable SRAM driver codec.mp3"
    VERBATIM
)
target_sources(sgnano PRIVATE "${_sgmod_mp3_c}")

# 動的 SRAM ローダブルドライバー第 5 号: "vgm.pcm2"（OKIM6295 / K054539 / C352、2026-11-27）
set(_sgmod_pcm2_elf "${CMAKE_BINARY_DIR}/generated/sgmod_vgm_pcm2.elf")
set(_sgmod_pcm2_c   "${CMAKE_BINARY_DIR}/generated/sgmod_vgm_pcm2.c")
add_custom_command(
    OUTPUT "${_sgmod_pcm2_elf}" "${_sgmod_pcm2_c}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/generated"
    COMMAND ${CMAKE_C_COMPILER}
        -mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp
        -O2 -DNDEBUG -fno-pic -mword-relocations -ffunction-sections -fdata-sections -w
        -I${CMAKE_CURRENT_LIST_DIR}/src -I${CMAKE_CURRENT_LIST_DIR}/src/audio/music
        -nostartfiles -nodefaultlibs -Wl,-q,-T,${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.ld,--gc-sections
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_pcm2_mod.c
        -lgcc
        -o "${_sgmod_pcm2_elf}"
    COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/scripts/sgmod_pack.py "${_sgmod_pcm2_elf}" "${_sgmod_pcm2_c}" sgmod_vgm_pcm2_blob
    DEPENDS
        ${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.ld
        ${CMAKE_CURRENT_LIST_DIR}/src/mod/sgmod.h
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_pcm2_mod.h
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_pcm2_mod.c
        ${CMAKE_CURRENT_LIST_DIR}/src/audio/music/vgm_extra2.c
        ${CMAKE_CURRENT_LIST_DIR}/scripts/sgmod_pack.py
    COMMENT "Building relocatable SRAM driver vgm.pcm2"
    VERBATIM
)
target_sources(sgnano PRIVATE "${_sgmod_pcm2_c}")
target_include_directories(sgnano PRIVATE ${_sa}/include ${_sa}/third_party/minimp3 ${_sa}/third_party/stb ${_ym}
    ${CMAKE_CURRENT_LIST_DIR}/third_party/miniz ${CMAKE_CURRENT_LIST_DIR}/src/audio/music)
# stb_vorbis の FILE の口は使わない（newlib の stdio 一式が SRAM に入った）。qsort は libc のものを使うのでフラッシュへ（ld/placement.cmake）
target_compile_definitions(sgnano PRIVATE MINIZ_NO_STDIO MINIZ_NO_TIME MINIZ_NO_ARCHIVE_APIS MINIZ_NO_ZLIB_COMPATIBLE_NAMES STB_VORBIS_NO_STDIO)

# 圧縮と書庫（2026-11-17、src/archive/arc.h）: deflate = miniz（MIT）、bzip2 = libbzip2 1.0.8（BSD 系）、LZMA / LZMA2 / xz / 7z =
# LZMA SDK 26.06（パブリックドメイン）。コピーレフトの部品は使わない（2026-11-16 ユーザー指示）。コードはフラッシュ（ld/placement.cmake）。
# LZMA SDK の CRC は src/archive/arc_crc.c（表をフラッシュに。7zCrc.c・XzCrc64.c は組まない: 起動のとき表を SRAM に 36KB 作る）
set(_lz ${CMAKE_CURRENT_LIST_DIR}/third_party/lzma/C)
set(_bz ${CMAKE_CURRENT_LIST_DIR}/third_party/bzip2)
set(_arc_srcs
    src/archive/arc_codec.c src/archive/arc_crc.c src/archive/arc_util.c src/archive/arc_tar.c src/archive/arc_zip.c
    src/archive/arc_7z.c src/archive/arc_xz.c src/archive/arc_any.c src/archive/arcfw.c
    third_party/miniz/miniz_tdef.c)
set(_arc3_srcs
    ${_lz}/LzmaDec.c ${_lz}/LzmaEnc.c ${_lz}/LzFind.c ${_lz}/LzFindOpt.c ${_lz}/Lzma2Dec.c ${_lz}/Lzma2Enc.c ${_lz}/Xz.c ${_lz}/XzDec.c
    ${_lz}/XzEnc.c ${_lz}/XzIn.c ${_lz}/CpuArch.c ${_lz}/Sha256.c ${_lz}/Bra.c ${_lz}/Bra86.c ${_lz}/BraIA64.c
    ${_lz}/Delta.c ${_lz}/7zArcIn.c ${_lz}/7zDec.c ${_lz}/7zBuf.c ${_lz}/7zStream.c ${_lz}/Bcj2.c
    ${_bz}/blocksort.c ${_bz}/huffman.c ${_bz}/crctable.c ${_bz}/randtable.c ${_bz}/compress.c ${_bz}/decompress.c ${_bz}/bzlib.c)
target_sources(sgnano PRIVATE ${_arc_srcs} ${_arc3_srcs})
set_source_files_properties(${_arc3_srcs} ${CMAKE_CURRENT_LIST_DIR}/third_party/miniz/miniz_tdef.c PROPERTIES COMPILE_OPTIONS "-w")
# SHA-256 はハードの道（ARM の暗号の拡張）を使わない: Sha256Opt.c は M33 の -mcmse と組めない。Sha256.c は __ARM_FP があると
# ハードの道を呼ぶので、その 1 つだけ __ARM_FP を消して組む（xz の確かめの SHA-256 に使うだけ）
set_source_files_properties(${_lz}/Sha256.c PROPERTIES COMPILE_OPTIONS "-w;-U__ARM_FP")
target_include_directories(sgnano PRIVATE ${_lz} ${_bz})
target_compile_definitions(sgnano PRIVATE Z7_ST "LZMA2_UNPACK_SIZE_MAX=(1<<18)" BZ_NO_STDIO)

# sgnanoime（2026-11-17 から本体の src/sgnanoime。src/sgnanoime/UPSTREAM.md）: 以前は外の置き場で組んだ libsgnanoime.a を
# リンクしていた。ソースから組む（以前の scripts/build_arm.sh 1 と同じ: 本体の S: の口つき、malloc なし）。コードと表はフラッシュ
# （ld/placement.cmake。IME はアプリ時間だけで動く）
set(SGNANOIME_DIR "${CMAKE_CURRENT_LIST_DIR}/src/sgnanoime")
set(_ime_srcs)
foreach(f kana romaji memory dict learn learnlog user lattice lang en ko zh zh_cn cangjie sgime dic_blob io_host io_sgnano dict_sgnano)
    list(APPEND _ime_srcs ${SGNANOIME_DIR}/src/${f}.c)
endforeach()
# 本体の組み立てに直接加える（別のライブラリにして pico_stdlib をつなぐと、SDK のソースまで中にもう一度コンパイルされた）
target_sources(sgnano PRIVATE ${_ime_srcs})
set_source_files_properties(${_ime_srcs} PROPERTIES
    COMPILE_DEFINITIONS "SGIME_HOST=0;SGIME_HAVE_MALLOC=0;SGIME_WITH_SGNANO=1"
    INCLUDE_DIRECTORIES "${SGNANOIME_DIR}/src;${CMAKE_CURRENT_LIST_DIR}/src/ruby;${CMAKE_CURRENT_LIST_DIR}/src/input;${CMAKE_CURRENT_LIST_DIR}/src/fs"
    COMPILE_OPTIONS "-O2;-fno-common;-Wno-unused-parameter")
target_include_directories(sgnano PRIVATE ${SGNANOIME_DIR}/include)
target_compile_definitions(sgnano PRIVATE SGNANOIME_SGNANO=1)

if (SGNANO_RUBY AND SGNANO_RUBY_VM STREQUAL "mruby")
    if (NOT EXISTS ${SGNANO_MRUBY_OUT}/rp2350/lib/libmruby.a)   # リポジトリに入れていない（scripts/build.sh は無ければ組む）
        message(FATAL_ERROR "mruby is not built: run tools/mruby/build.sh (15-20 min), or configure with -DSGNANO_RUBY_VM=mrubyc")
    endif()
    # ファイル操作は自前の IO・File・Dir（mrb/rbfile_mrb.c。mruby-io は使わない、2026-10-16 の比べ）。下回りは rbfh.c・rbfs.c
    set(_rb_own src/ruby/mrb/rbcore_mrb.c src/ruby/mrb/rbmachine_mrb.c src/ruby/rbrun.c src/ruby/rbterm.c src/ruby/rbtick.c
                src/ruby/rbfh.c src/ruby/rbfs.c src/ruby/rbfsio.c src/ruby/rbpath.c)
    set(_mrb_src src/ruby/mrb/rbcore_mrb.c src/ruby/mrb/rbmachine_mrb.c src/ruby/mrb/rbmachine_fb_mrb.c
                 src/ruby/mrb/rbmachine_bitmap_mrb.c src/ruby/mrb/rbmachine_lowres_mrb.c src/ruby/mrb/rbmachine_gfx_mrb.c
                 src/ruby/mrb/rbkernel_mrb.c src/ruby/mrb/rbfile_mrb.c
                 src/ruby/mrb/rbtime_mrb.c src/ruby/mrb/rbsound_mrb.c src/ruby/mrb/rbarchive_mrb.c src/ruby/mrb/rbipc_mrb.c src/ruby/mrb/rbsocket_mrb.c
                 src/ruby/mrb/rbsysdisk_mrb.c src/ruby/mrb/rbmachine_io_mrb.c src/ruby/mrb/rbsheet_mrb.c)
    set(_mrb_defs MRB_USE_TASK_SCHEDULER MRB_UTF8_STRING MRB_NO_BOXING MRB_NO_STDIO MRB_INT32 MRB_USE_BIGINT MRB_USE_RATIONAL MRB_USE_COMPLEX)
    set(_rb_alloc ${CMAKE_CURRENT_LIST_DIR}/third_party/mrubyc/src/alloc.c)   # 割り当て器だけ mruby/c のものを使う（TLSF。PSRAM の 1MB を配る）
    target_sources(sgnano PRIVATE ${_rb_own} ${_mrb_src} ${_rb_alloc})
    set(_mrb_inc
        ${SGNANO_MRUBY_OUT}/rp2350/include
        ${SGNANO_MRUBY_DIR}/mruby-4.0.0/include
        ${SGNANO_MRUBY_DIR}/mruby-4.0.0/mrbgems/mruby-task/include)
    set(_rb_inc ${CMAKE_CURRENT_LIST_DIR}/src/ruby/hal ${CMAKE_CURRENT_LIST_DIR}/src/ruby ${CMAKE_CURRENT_LIST_DIR}/third_party/mrubyc/src)
    set_source_files_properties(${_mrb_src} PROPERTIES
        COMPILE_DEFINITIONS "${_mrb_defs}"
        INCLUDE_DIRECTORIES "${_mrb_inc};${CMAKE_CURRENT_LIST_DIR}/src/ruby;${CMAKE_CURRENT_LIST_DIR}/src;${CMAKE_CURRENT_LIST_DIR}/third_party/mrubyc/src;${CMAKE_CURRENT_LIST_DIR}/src/ruby/hal"
        COMPILE_OPTIONS "-Wno-unused-parameter")
    set_source_files_properties(src/ruby/rbrun.c src/ruby/rbterm.c src/ruby/rbtick.c src/ruby/rbfh.c src/ruby/rbfs.c src/ruby/rbfsio.c src/ruby/rbpath.c ${_rb_alloc} PROPERTIES
        INCLUDE_DIRECTORIES "${_rb_inc}")
    set_source_files_properties(${_rb_alloc} PROPERTIES COMPILE_OPTIONS "-w;-Os")
    target_link_libraries(sgnano ${SGNANO_MRUBY_OUT}/rp2350/lib/libmruby.a)
    target_compile_definitions(sgnano PRIVATE SGNANO_RUBY=1 SGNANO_RUBY_MRUBY=1)
    target_sources(sgnano PRIVATE src/filer/fzm.c src/filer/zmodem.c)   # ZMODEM（2026-10-16。ファイルは rbfs で読み書きする）
    target_sources(sgnano PRIVATE src/net/netsock.c src/net/tlsclient.c)
    target_link_libraries(sgnano pico_rand)
elseif (SGNANO_RUBY)
    file(GLOB _rb_tp
        ${CMAKE_CURRENT_LIST_DIR}/third_party/mrubyc/src/*.c
        ${CMAKE_CURRENT_LIST_DIR}/third_party/mruby-compiler2/src/*.c
        ${CMAKE_CURRENT_LIST_DIR}/third_party/prism/src/*.c
        ${CMAKE_CURRENT_LIST_DIR}/third_party/prism/src/util/*.c)
    set(_rb_own src/ruby/rbcore.c src/ruby/rbrun.c src/ruby/rbterm.c src/ruby/rbtick.c src/ruby/rblibc.c
                src/ruby/rbfile.c src/ruby/rbfs.c src/ruby/rbpath.c src/ruby/rbfsio.c src/ruby/rbmachine.c)
    target_sources(sgnano PRIVATE ${_rb_tp} ${_rb_own})
    # file(STRINGS) は ASCII の列しか拾わず、日本語のコメントの行が切れて残ったので、READ して行に分ける
    file(READ ${CMAKE_CURRENT_LIST_DIR}/src/ruby/defines.txt _rb_text)
    string(REPLACE ";" "," _rb_text "${_rb_text}")
    string(REPLACE "\n" ";" _rb_lines "${_rb_text}")
    set(_rb_defs NDEBUG)
    foreach(_l ${_rb_lines})
        string(REGEX REPLACE "#.*$" "" _l "${_l}")
        string(STRIP "${_l}" _l)
        if (_l)
            list(APPEND _rb_defs ${_l})
        endif()
    endforeach()
    set(_rb_inc
        ${CMAKE_CURRENT_LIST_DIR}/src/ruby/hal
        ${CMAKE_CURRENT_LIST_DIR}/src/ruby
        ${CMAKE_CURRENT_LIST_DIR}/third_party/mrubyc/src
        ${CMAKE_CURRENT_LIST_DIR}/third_party/mruby-compiler2/include
        ${CMAKE_CURRENT_LIST_DIR}/third_party/prism/include)
    set_source_files_properties(${_rb_tp} ${_rb_own} PROPERTIES
        COMPILE_DEFINITIONS "${_rb_defs}"
        INCLUDE_DIRECTORIES "${_rb_inc}")
    # 取り込んだものが使う libc の関数を src/ruby/rblibc.c へ向ける（src/ruby/defines_tp.txt。ホスト試験と共通）
    file(READ ${CMAKE_CURRENT_LIST_DIR}/src/ruby/defines_tp.txt _rb_text)
    string(REPLACE ";" "," _rb_text "${_rb_text}")
    string(REPLACE "\n" ";" _rb_lines "${_rb_text}")
    set(_rb_tp_defs ${_rb_defs})
    foreach(_l ${_rb_lines})
        string(REGEX REPLACE "#.*$" "" _l "${_l}")
        string(STRIP "${_l}" _l)
        if (_l)
            list(APPEND _rb_tp_defs ${_l})
        endif()
    endforeach()
    set_source_files_properties(${_rb_tp} PROPERTIES COMPILE_DEFINITIONS "${_rb_tp_defs}")
    set_source_files_properties(${_rb_tp} PROPERTIES COMPILE_OPTIONS "-w;-Os")
    set_source_files_properties(${_rb_own} PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter")   # mruby/c のヘッダの inline 関数の分   # 取り込んだものの警告は見ない。大きいので -Os
    target_compile_definitions(sgnano PRIVATE SGNANO_RUBY=1)
    target_sources(sgnano PRIVATE src/filer/fzm.c src/filer/zmodem.c)
endif()

# SG BASIC（2026-10-31、ユーザー指示で sgbasic をファームに組み込み。src/basic/UPSTREAM.md）。sgbasic は SGX のプログラムとして書かれているので、
# libc の口と関数の表の名前を src/basic/fw/sgb_fw.h で読み替えて組み、ファームの中から SGX と同じ関数の表を渡して走らせる（src/sgx/sgx.c の
# sgx_session_start_builtin）。コードはフラッシュ（ld/placement.cmake）。ホストの試しは `make -C src/basic test`
set(_sgb ${CMAKE_CURRENT_LIST_DIR}/src/basic)
file(GLOB _sgb_src ${_sgb}/src/vm/*.c ${_sgb}/src/compiler/*.c)
# R03（2026-11-01）: 字句は flex、構文は bison で書いた（src/basic/src/compiler/lexer.l・parser.y）。組み立てのときに作る
find_package(BISON 3.0 REQUIRED)
find_package(FLEX 2.6 REQUIRED)
set(_sgb_gen ${CMAKE_CURRENT_BINARY_DIR}/sgbasic_gen)
file(MAKE_DIRECTORY ${_sgb_gen})
bison_target(sgb_parser ${_sgb}/src/compiler/parser.y ${_sgb_gen}/parser.c
             DEFINES_FILE ${_sgb_gen}/parser.h COMPILE_FLAGS "-Wall -Werror")
flex_target(sgb_lexer ${_sgb}/src/compiler/lexer.l ${_sgb_gen}/lexer.c)
add_flex_bison_dependency(sgb_lexer sgb_parser)
add_library(sgbasic_fw STATIC ${_sgb_src} ${BISON_sgb_parser_OUTPUTS} ${FLEX_sgb_lexer_OUTPUTS} ${_sgb}/src/main.c ${_sgb}/src/target/sgnano/target_sgnano.c ${_sgb}/src/target/sgnano/sgx_heap.c
            ${_sgb}/fw/sgb_fw.c)
target_include_directories(sgbasic_fw PRIVATE ${_sgb}/include ${_sgb}/src/compiler ${_sgb_gen} ${_sgb}/src/target/sgnano ${CMAKE_CURRENT_LIST_DIR}/sdk/sgx/include)
target_compile_definitions(sgbasic_fw PRIVATE SG_TARGET_SGNANO SGX_TARGET_SGNANO _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE)
target_compile_options(sgbasic_fw PRIVATE -include ${_sgb}/fw/sgb_fw.h -O2 -std=c11 -w -ffunction-sections -fdata-sections)
target_link_libraries(sgnano sgbasic_fw)

# sgsh（2026-11-01）: ファイラーの x で呼ぶシェル（csh のサブセット、端末は VT220 の上位互換）。SG BASIC と同じく SGX のプログラムの段取りで走る
# （src/sgx/sgx.c の sgx_session_start_builtin）。コードはフラッシュ（ld/placement.cmake）、メモリは PSRAM
add_library(sgsh STATIC src/shell/sh_main.c src/shell/sh_cmds.c src/shell/sh_posix.c src/shell/sh_arc.c src/shell/sh_ipc.c src/shell/sh_edit.c src/shell/sh_term.c src/shell/sh_mem.c src/shell/sh_spill.c src/shell/sh_child.c src/shell/sh_lang.c)
target_include_directories(sgsh PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/shell ${CMAKE_CURRENT_LIST_DIR}/src ${CMAKE_CURRENT_LIST_DIR}/sdk/sgx/include)
target_compile_options(sgsh PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter -ffunction-sections -fdata-sections)
target_link_libraries(sgnano sgsh)

# MicroPython（2026-10-30）。コアは src/python/Makefile が作る libmicropython.a。
# ホスト試験は `make -C src/python`、RP2350 は CROSS=1。
set(SGNANO_MICROPYTHON_BUILD ${CMAKE_CURRENT_LIST_DIR}/build_micropython/rp2350)
add_custom_target(micropython_lib ALL
    COMMAND make -C ${CMAKE_CURRENT_LIST_DIR}/src/python CROSS=1
    BYPRODUCTS ${SGNANO_MICROPYTHON_BUILD}/libmicropython.a
    COMMENT "MicroPython: libmicropython.a")
add_dependencies(sgnano micropython_lib)
target_sources(sgnano PRIVATE src/python/pyrun.c)
# 前置き prelude.py -> prelude.h（C の文字列）。直したのに作り直さず古い前置きが入ったことがあった（2026-11-01）ので組み立てで作る
add_custom_command(OUTPUT ${CMAKE_CURRENT_LIST_DIR}/src/python/prelude.h
    COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/scripts/make_py_prelude.py
    DEPENDS ${CMAKE_CURRENT_LIST_DIR}/src/python/prelude.py ${CMAKE_CURRENT_LIST_DIR}/scripts/make_py_prelude.py
    COMMENT "MicroPython: prelude.h")
add_custom_target(py_prelude DEPENDS ${CMAKE_CURRENT_LIST_DIR}/src/python/prelude.h)
add_dependencies(sgnano py_prelude)
target_include_directories(sgnano PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src/python
    ${CMAKE_CURRENT_LIST_DIR}/third_party/micropython
    ${SGNANO_MICROPYTHON_BUILD}
    ${SGNANO_MICROPYTHON_BUILD}/genhdr)
target_link_libraries(sgnano ${SGNANO_MICROPYTHON_BUILD}/libmicropython.a)

# core0 のスタックを 4KB に（既定 2KB）。USB ホスト（TinyUSB）は core0 で動き、
# ハブ経由の列挙は呼び出しが深くなるため。SCRATCH_Y（4KB）を使い切る。
# core1 は描画専用で浅いので既定（2KB、SCRATCH_X）のまま。
target_compile_definitions(sgnano PRIVATE PICO_STACK_SIZE=4096)

# 診断用ビルド（切り分け用。通常は指定しない）
#   -DSGNANO_DIAG_NO_VGA=ON        VGA を起動せず LED 点滅 + USB-CDC 出力のみ
#   -DSGNANO_DIAG_NO_OVERCLOCK=ON  電圧・クロックを変更しない
option(SGNANO_DIAG_NO_VGA "diag: do not start VGA" OFF)
option(SGNANO_DIAG_PSRAM "diag: PSRAM init/selftest/bench only (no VGA)" OFF)
if(SGNANO_DIAG_PSRAM)
    target_compile_definitions(sgnano PRIVATE SGNANO_DIAG_PSRAM=1)
endif()
option(SGNANO_DIAG_NO_OVERCLOCK "diag: keep default clocks" OFF)
if(SGNANO_DIAG_NO_VGA)
    target_compile_definitions(sgnano PRIVATE SGNANO_DIAG_NO_VGA=1)
endif()
if(SGNANO_DIAG_NO_OVERCLOCK)
    target_compile_definitions(sgnano PRIVATE SGNANO_DIAG_NO_OVERCLOCK=1)
endif()

# 【訂正 2026-12-04】TinyUSB の回避の --wrap は src/input/usbfix.c の側の並び
# （0.18.0 のときの epx の最大パケットサイズの使い回しの回避は、マスターで要らなくなった）。
# --wrap=_sbrk: malloc がアリーナを食わないよう sbrk を常に失敗させる（src/mem/vmem.c）
target_link_options(sgnano PRIVATE -Wl,--wrap=_sbrk)
# pico-sdk のロック（stdio の printf の排他など）を M33BEATOS のタスクに合わせる（2026-10-23、src/rtos/pico_rtos_adapter.h）
target_compile_definitions(sgnano PRIVATE PICO_CONFIG_RTOS_ADAPTER_HEADER=${CMAKE_CURRENT_SOURCE_DIR}/src/rtos/pico_rtos_adapter.h)
target_link_options(sgnano PRIVATE -Wl,--wrap=hcd_setup_send -Wl,--wrap=hcd_edpt_open
                                     -Wl,--wrap=tuh_control_xfer -Wl,--wrap=hcd_event_handler)
# ATA パススルーで機器が STALL したとき、MSC の転送完了に口を出して停止を解く（src/input/usbata.c、2026-10-09）
target_link_options(sgnano PRIVATE -Wl,--wrap=msch_xfer_cb -Wl,--wrap=msch_open)
# 止まった場所の印（usbfix.c の末尾、2026-10-04）
target_link_options(sgnano PRIVATE -Wl,--wrap=hcd_device_close)
# tuh_task() が知らせの積み直しで抜けない回り方を断つ（src/input/usbfix.c、2026-10-23）
# → TinyUSB 0.21.0 では tuh_task_ext の blocking が無くなり不要（知らせの列も tu_fifo_read_n に変更）

target_link_libraries(sgnano
    pico_stdlib
    m # x87（apps/lib/cpu/cpu386.c）の sqrtl / sinl / cosl など
    pico_rand
    pico_multicore
    hardware_pio
    hardware_spi
    hardware_i2c
    hardware_adc
    hardware_dma
    hardware_irq
    hardware_vreg
    hardware_clocks
    hardware_gpio
    hardware_sync
    hardware_watchdog
    hardware_xip_cache
    tinyusb_host
)

# ---- シリアルコンソール ----
#   -DSGNANO_CONSOLE=uart  FT232RL 等の USB シリアル（既定）。USB は将来 HID ホストに使う
#   -DSGNANO_CONSOLE=usb   USB-CDC（第4段階までの方式）
#   -DSGNANO_CONSOLE=both  両方に出す
# UART のピンは GP42〜47 が空いている（GP0=PSRAM CS、GP1-17=映像、GP18-41=PT8211 x8）。
#   GP44=UART0 TX / GP45=UART0 RX（既定）、GP42=UART1 TX / GP43=UART1 RX（代替）
set(SGNANO_CONSOLE "uart" CACHE STRING "console: uart / usb / both")
set(SGNANO_UART_INST "0"  CACHE STRING "UART instance (0 for GP44/45, 1 for GP42/43)")
set(SGNANO_UART_TX   "44" CACHE STRING "UART TX GPIO")
set(SGNANO_UART_RX   "45" CACHE STRING "UART RX GPIO")
set(SGNANO_UART_BAUD "921600" CACHE STRING "UART baud rate")   # 115200 だと毎秒のログで 1〜2 フレーム止まる

target_compile_definitions(sgnano PRIVATE
    PICO_DEFAULT_UART=${SGNANO_UART_INST}
    PICO_DEFAULT_UART_TX_PIN=${SGNANO_UART_TX}
    PICO_DEFAULT_UART_RX_PIN=${SGNANO_UART_RX}
    PICO_DEFAULT_UART_BAUD_RATE=${SGNANO_UART_BAUD})

if(SGNANO_CONSOLE STREQUAL "usb")
    pico_enable_stdio_usb(sgnano 1)
    pico_enable_stdio_uart(sgnano 0)
elseif(SGNANO_CONSOLE STREQUAL "both")
    pico_enable_stdio_usb(sgnano 1)
    pico_enable_stdio_uart(sgnano 1)
else()
    pico_enable_stdio_usb(sgnano 0)
    pico_enable_stdio_uart(sgnano 1)
endif()
message(STATUS "sgnano console: ${SGNANO_CONSOLE} (uart${SGNANO_UART_INST} TX=GP${SGNANO_UART_TX} RX=GP${SGNANO_UART_RX} @${SGNANO_UART_BAUD})")
# C ボードの MIDI は UART1 GP42/43。コンソールも UART1 にすると衝突する（2026-11-11）
if((SGNANO_CONSOLE STREQUAL "uart" OR SGNANO_CONSOLE STREQUAL "both") AND SGNANO_UART_INST STREQUAL "1")
    message(WARNING "C board MIDI uses UART1 GP42/43: the console on UART1 will conflict (SGNANO_UART_INST=1)")
endif()

set(SGNANO_CORE_VOLTAGE "" CACHE STRING "diag: override core voltage (e.g. VREG_VOLTAGE_1_20)")
if(SGNANO_CORE_VOLTAGE)
    target_compile_definitions(sgnano PRIVATE SGNANO_CORE_VOLTAGE=${SGNANO_CORE_VOLTAGE})
endif()

# アプリのループが止まったときにリセットするウォッチドッグ（ミリ秒。0 で無効）
set(SGNANO_WATCHDOG_MS "500" CACHE STRING "watchdog timeout in ms (0 = disabled)")
target_compile_definitions(sgnano PRIVATE SGNANO_WATCHDOG_MS=${SGNANO_WATCHDOG_MS})
target_compile_definitions(sgnano PRIVATE SGNANO_USB_LOG_RAM=$<BOOL:${SGNANO_USB_LOG_RAM}>)
target_compile_definitions(sgnano PRIVATE SGNANO_SKIP_UNUSED_INT_OUT=$<BOOL:${SGNANO_SKIP_UNUSED_INT_OUT}>)
target_compile_definitions(sgnano PRIVATE SGNANO_LOG_UTF8=$<BOOL:${SGNANO_LOG_UTF8}>)
target_compile_definitions(sgnano PRIVATE SGNANO_USB_STUCK_CHECK_MS=${SGNANO_USB_STUCK_CHECK_MS})
target_compile_definitions(sgnano PRIVATE SGNANO_USB_LOG_BYTES=${SGNANO_USB_LOG_BYTES})
target_compile_definitions(sgnano PRIVATE SGNANO_UFI_AUDIO_GUARD=${SGNANO_UFI_AUDIO_GUARD})
# 切り分け用: ホストのイベントを printf なしで RAM に記録する（usbfix.c）
option(SGNANO_USB_EVTRACE "record USB host events into a RAM ring without printf (for debugging)" OFF)
if (SGNANO_USB_EVTRACE)
    target_compile_definitions(sgnano PRIVATE SGNANO_USB_EVTRACE=1)
    target_link_options(sgnano PRIVATE -Wl,--wrap=usbh_edpt_xfer_with_callback)   # hcd_event_handler は常に包む（usbfix.c、2026-10-24）
endif()
target_compile_definitions(sgnano PRIVATE SGNANO_PAD_DS3_AUTO=$<BOOL:${SGNANO_PAD_DS3_AUTO}>)
target_compile_definitions(sgnano PRIVATE SGNANO_USB_MINIMAL=$<BOOL:${SGNANO_USB_MINIMAL}>)
target_compile_definitions(sgnano PRIVATE SGNANO_DIAG_USB_ONLY=$<BOOL:${SGNANO_DIAG_USB_ONLY}>)
target_compile_definitions(sgnano PRIVATE SGNANO_HID_MOUSE_ONLY=$<BOOL:${SGNANO_HID_MOUSE_ONLY}>)
target_compile_definitions(sgnano PRIVATE SGNANO_MOUSE_CTRL_POLL=$<BOOL:${SGNANO_MOUSE_CTRL_POLL}>)
target_compile_definitions(sgnano PRIVATE SGNANO_USB_IDLE_RESTART_MS=${SGNANO_USB_IDLE_RESTART_MS})

# ---- PSRAM フレームバッファを組み込むか（T1・2026-09-27）----
# OFF にすると RGB555 / CLUT8 / CLUT4 が消え、VGA_MODE_NONE（背景色 + ローレゾ + テキスト）だけになる。
# 取得DMA 2本・CLUT展開・パレット表が不要になる。**PSRAM 自体は CD の先読みで使い続ける。**
# ローレゾ面を中核に据える構成（申し送り 2.1）ではこちらが本命。
option(SGNANO_PSRAM_FB "build the PSRAM framebuffer path (RGB555/CLUT8/CLUT4)" ON)
target_compile_definitions(sgnano PRIVATE SGNANO_PSRAM_FB=$<BOOL:${SGNANO_PSRAM_FB}>)
# 15kHz 系で HSYNC ピンへ複合同期（AND 型）を出す（T6）。既定 OFF = H/V 分離のまま。
# 実行中は Ctrl-D で切り替えられる
# 旧ボードの RGB DAC の向き（GP1=R0(MSB)）で色を作る。新しい基板（2026-10-03、GP1=R4(LSB)）は OFF
option(SGNANO_RGB_MSB_FIRST "RGB DAC bit order of the old board (GP1 = R0 = MSB)" OFF)
target_compile_definitions(sgnano PRIVATE SGNANO_RGB_MSB_FIRST=$<BOOL:${SGNANO_RGB_MSB_FIRST}>)
option(SGNANO_CSYNC "output composite sync on the HSYNC pin for 15kHz timings" OFF)
option(SGNANO_VTRACE "time-stamped trace of the display for finding fifo_stall (src/video/vtrace.h, scripts/vtrace.py)" OFF)
target_compile_definitions(sgnano PRIVATE SGNANO_VTRACE=$<BOOL:${SGNANO_VTRACE}>)
option(SGNANO_RING_SPLIT "split the VGA line ring between SRAM0-3 and SRAM4-7, alternating every pair (src/video/vga.c, 2026-10-31)" ON)
target_compile_definitions(sgnano PRIVATE SGNANO_RING_SPLIT=$<BOOL:${SGNANO_RING_SPLIT}>)
target_compile_definitions(sgnano PRIVATE SGNANO_CSYNC=$<BOOL:${SGNANO_CSYNC}>)

# ---- 診断専用バッファ（SRAM を食うので切れるようにしてある。T1・2026-09-27）----
# 【方針】SRAM の残りは常に薄い。普段は要らない診断用の確保は、すべて CMake で外せること。
# 既定は ON（いまの動作を変えない）。切ると下の表のぶんが戻る。
#   SGNANO_DIAG_AUDIO ... test_tone_buf 8KB（A キーの試験音）+ cap_buf 8KB（C キーのピン捕捉）
#   SGNANO_USB_LOG_RAM ... TinyUSB のログ 4KB（u キー）
# 3つ全部で約 20KB。
option(SGNANO_DIAG_AUDIO "keep the audio diagnostic buffers (test tone / pin capture)" ON)
target_compile_definitions(sgnano PRIVATE SGNANO_DIAG_AUDIO=$<BOOL:${SGNANO_DIAG_AUDIO}>)

# 音源（PT8211）を鳴らすか。映像の作業中に一時的に切りたいときは -DSGNANO_AUDIO=OFF
option(SGNANO_AUDIO "enable PT8211 audio" ON)
target_compile_definitions(sgnano PRIVATE SGNANO_AUDIO_ENABLE=$<BOOL:${SGNANO_AUDIO}>)

# 接続している PT8211 の数（1..8）。2026-11-02 ユーザー判断: しばらく 4CH のまま（DDC を PIO2 から外しても 6CH にしない）
set(SGNANO_AUDIO_VOICES "4" CACHE STRING "number of PT8211 voices (1..6, the 2026-10-03 board has 6; 4 by the 2026-11-02 request)")
target_compile_definitions(sgnano PRIVATE SGNANO_AUDIO_VOICES=${SGNANO_AUDIO_VOICES})

# 音のホットパス（snd_tick_isr と audio_poll_fifo）を M33 のアセンブラで組む（2026-11-19、fix/audioasm）。
# OFF にすると C 版（sndmgr.c / audio.c）がそのまま動く。ホストの試しは C 版を使う。
option(SGNANO_AUDIO_ASM "use the M33 assembly snd_tick_isr and audio_poll_fifo" ON)
if(SGNANO_AUDIO_ASM)
    target_sources(sgnano PRIVATE src/audio/sndmgr_tick.S src/audio/audio_poll.S)
    target_compile_definitions(sgnano PRIVATE SGNANO_AUDIO_ASM=1)
else()
    target_compile_definitions(sgnano PRIVATE SGNANO_AUDIO_ASM=0)
endif()

# 基板の種類（2026-11-10、2026-12-01 に P を F へ）。AUTO = GP30/31 の KEY 判定、
# F/C = 自動判定を上書き（診断用）。F は C でない側（GP30/31 が直結していない）。
set(SGNANO_BOARD_FORCE "AUTO" CACHE STRING "board type: AUTO, F or C")
if(SGNANO_BOARD_FORCE STREQUAL "F")
    target_compile_definitions(sgnano PRIVATE SGNANO_BOARD_FORCE_TYPE=0)
elseif(SGNANO_BOARD_FORCE STREQUAL "C")
    target_compile_definitions(sgnano PRIVATE SGNANO_BOARD_FORCE_TYPE=1)
elseif(NOT SGNANO_BOARD_FORCE STREQUAL "AUTO")
    message(FATAL_ERROR "SGNANO_BOARD_FORCE must be AUTO, F or C (got ${SGNANO_BOARD_FORCE})")
endif()

# PSRAM のクロック分周 / RXDELAY（空 = psram.h の既定 = 分周2/RXDELAY4。分周2は 151.2MHz で PSRAM 定格 133MHz 超）
set(SGNANO_PSRAM_CLKDIV "" CACHE STRING "PSRAM QMI clock divisor (empty = default in psram.h)")
set(SGNANO_PSRAM_RXDELAY "" CACHE STRING "PSRAM QMI RXDELAY (empty = default in psram.h)")
if(SGNANO_PSRAM_CLKDIV)
    target_compile_definitions(sgnano PRIVATE SGNANO_PSRAM_CLKDIV=${SGNANO_PSRAM_CLKDIV}u)
endif()
if(SGNANO_PSRAM_RXDELAY)
    target_compile_definitions(sgnano PRIVATE SGNANO_PSRAM_RXDELAY=${SGNANO_PSRAM_RXDELAY}u)
endif()

# 診断用: フラッシュ分周 / RXDELAY の上書き（boot2 は別ターゲットのため個別に渡す）
set(SGNANO_FLASH_CLKDIV "" CACHE STRING "diag: override PICO_FLASH_SPI_CLKDIV")
set(SGNANO_FLASH_RXDELAY "" CACHE STRING "diag: override PICO_FLASH_SPI_RXDELAY")
if(SGNANO_FLASH_CLKDIV)
    target_compile_definitions(bs2_default PRIVATE PICO_FLASH_SPI_CLKDIV=${SGNANO_FLASH_CLKDIV})
endif()
if(SGNANO_FLASH_RXDELAY)
    target_compile_definitions(bs2_default PRIVATE PICO_FLASH_SPI_RXDELAY=${SGNANO_FLASH_RXDELAY})
endif()

# プログラム全体を起動時に SRAM へコピーして実行する。
# フラッシュ(XIP)アクセスが PSRAM のDMAコピーと QMI を奪い合い、表示用DMAが遅れてグリッチになるのを避ける。
#
# 【T7・2026-10-02】`-DSGNANO_XIP=ON` ではコピーせず、フラッシュから直接実行する（SRAM を空けるため）。
# 熱い経路（描画・割り込み）は `__not_in_flash_func` で SRAM に置き、それ以外はフラッシュに残る。
# 奪い合いの相手（PSRAM からの表示用の取得）が無い **フレームバッファなしのビルド専用**。
# ---- Doom（2026-10-24）: ファームからは外した（GPL がファームにかからない）。外部実行ファイル DOOM.SGX（apps/doom、docs/sgx_abi.md）----

option(SGNANO_XIP "execute from flash (XIP) except the hot paths; needs -DSGNANO_PSRAM_FB=OFF" OFF)
if(SGNANO_XIP)
    if(SGNANO_PSRAM_FB)
        message(FATAL_ERROR "SGNANO_XIP=ON needs SGNANO_PSRAM_FB=OFF (the framebuffer fetch would fight with XIP for the QMI)")
    endif()
    target_compile_definitions(sgnano PRIVATE SGNANO_XIP=1)
else()
    pico_set_binary_type(sgnano copy_to_ram)
    # 【2026-10-04】ログの文字列（*.str1.*）だけはフラッシュに残す（SRAM を約30KB 空ける）。
    # copy_to_ram のリンカスクリプトは .rodata を丸ごと RAM へ写すが、文字列のほとんどは printf でしか読まない。
    # SDK のスクリプトを読み、フラッシュに残す .rodata の節に1行足した写しを作る（リンカは最初に当てはまった節に置く）。
    # 配置のルール（関数・ファイル・除く文字列）は ld/placement.cmake にまとめてある。
    # 熱い経路（割り込み・描画）が文字列を読まないことは check_sram_funcs.py が見張る（フラッシュを指す定数）。
    option(SGNANO_STR_IN_FLASH "keep string literals in flash in the copy_to_ram build (saves ~30KB of SRAM)" ON)
    # 常駐コードの動的ロード（SPEC_dynload.md、2026-11-28）。区画の置き場の行（SGNANO_DYN_LD）を placement.cmake が差し込む
    include(${CMAKE_CURRENT_LIST_DIR}/ld/dynmod.cmake)
    if(SGNANO_STR_IN_FLASH)
        include(${CMAKE_CURRENT_LIST_DIR}/ld/placement.cmake)
        sgnano_apply_linker_placement(sgnano)
    endif()
endif()

# 区画の後処理（dyn_pack.py）は UF2 などを作る前に走らせるので、pico_add_extra_outputs より先に登録する
# 区画の置き場は copy_to_ram と SGNANO_STR_IN_FLASH の構成だけ（placement.cmake が差し込む）。ほかの構成では動的ロードを切る
if(COMMAND sgnano_apply_dynmods AND SGNANO_STR_IN_FLASH)
    sgnano_apply_dynmods(sgnano)
else()
    target_compile_definitions(sgnano PRIVATE SGNANO_DYNLOAD=0)
endif()
pico_add_extra_outputs(sgnano)

# ---- スタック使用量の計測（T2・2026-09-27）----
# GCC が関数ごとの使用量を .su ファイルに出す。コンパイル速度への影響はほぼ無い。
# 集計は scripts/stack_report.py。core1 のスタックは 2KB しかないので、
# 描画経路が深くなっていないかの見張りになる。
option(SGNANO_STACK_USAGE "emit per-function stack usage (.su files)" ON)
if(SGNANO_STACK_USAGE)
    target_compile_options(sgnano PRIVATE -fstack-usage)
endif()

# ---- GCC の静的解析（T2・2026-09-27）----
# **GCC 13 以降が要る**（`-fdiagnostics-format=sarif-file` がそれ以降の機能）。
# SDK 付属のツールチェーンは 10.3.1 なので、別に入れたものを
# `-DPICO_TOOLCHAIN_PATH=~/toolchains/arm-gnu-toolchain-14.2.../bin` で指す。
# 自前のソースにだけ付ける（SDK と TinyUSB は別ターゲットなので元から対象外）。
# 通常のビルドには入れない。解析は別のビルドディレクトリで行うこと。
option(SGNANO_ANALYZE "run GCC's static analyzer on our own sources (needs GCC 13+)" OFF)
if(SGNANO_ANALYZE)
    if(CMAKE_C_COMPILER_VERSION VERSION_LESS 13)
        message(WARNING "SGNANO_ANALYZE: GCC ${CMAKE_C_COMPILER_VERSION} では SARIF を出せない"
                        "（13 以降が要る）。テキストの診断だけになる。")
        target_compile_options(sgnano PRIVATE -fanalyzer)
    else()
        target_compile_options(sgnano PRIVATE -fanalyzer -fdiagnostics-format=sarif-file)
    endif()
    # 解析の指摘でビルドを止めない（数が多いと先へ進めないため）
    target_compile_options(sgnano PRIVATE -Wno-error)
endif()

# ---- 文書・解析のまとめ役（T2・2026-09-27）----
# `ninja reports` で build/reports/ に docx を揃える。道具が無いものは飛ばす。
add_custom_target(reports
    COMMAND ${CMAKE_COMMAND} -E env SGNANO_BUILD_DIR=${CMAKE_BINARY_DIR}
            bash ${CMAKE_CURRENT_LIST_DIR}/scripts/make_docs.sh
    WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
    VERBATIM USES_TERMINAL COMMENT "レポート一式を作る")

# ---- SRAM の可視化と残量チェック（T1・2026-09-27）----
# リンカの .map を機能別に集計して build/reports/sram.md に出し、要約を1行出す。
# 残量が目安を下回ると警告、下限を割るとビルドを失敗させる。
#（残量がマイナスならリンク自体が先に失敗するので、下限は「余裕をどこまで許すか」の設定）
set(SGNANO_SRAM_WARN_BYTES "16384" CACHE STRING "warn when free SRAM drops below this (bytes, 0 = off)")
set(SGNANO_SRAM_FAIL_BYTES "0"     CACHE STRING "fail the build when free SRAM drops below this (bytes)")
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_custom_command(TARGET sgnano POST_BUILD
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/scripts/sram_report.py
                $<TARGET_FILE:sgnano>.map -o ${CMAKE_BINARY_DIR}/reports/sram.md
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/scripts/sram_report.py
                $<TARGET_FILE:sgnano>.map --quiet
                --warn-bytes ${SGNANO_SRAM_WARN_BYTES}
                --fail-bytes ${SGNANO_SRAM_FAIL_BYTES}
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/scripts/check_sram_funcs.py
                $<TARGET_FILE:sgnano> --src ${CMAKE_CURRENT_LIST_DIR}/src
        # VGM の合成のオーバーレイ（2026-11-13）へ、曲を鳴らしていないときに走る所から入っていないこと
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/scripts/check_music_ovl.py $<TARGET_FILE:sgnano>
        VERBATIM COMMENT "SRAM 使用量を集計し、SRAM配置の関数を検査")
else()
    message(WARNING "python3 が見つからないので SRAM の集計を行いません")
endif()

# 外部実行ファイル（SGX、2026-10-24、apps/・sdk/sgx/、docs/sgx_abi.md）。ファームは ABI の見出し（sdk/sgx/include）だけを使う
target_include_directories(sgnano PRIVATE ${CMAKE_CURRENT_LIST_DIR}/sdk/sgx/include)
add_subdirectory(apps)
add_subdirectory(apps/abitest)   # ABI 1.7 の Socket / TLS・FFT の試し（2026-10-30）
add_subdirectory(apps/ovltest)   # オーバーレイの見本と試し（SDK の部品、2026-11-06）

# SGCALC の像をビルドしてファームに埋め込む（2026-11-04、ビルトイン）。
# ファイラーの F12・.ods/.fods/.csv の Enter・シェルの sgcalc から起動する。
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/generated/sgcalc_image.c
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/generated
    COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/scripts/embed_sgx.py ${CMAKE_BINARY_DIR}/sgx/sgcalc.sgx
            ${CMAKE_BINARY_DIR}/generated/sgcalc_image.c sgcalc_image
    DEPENDS sgcalc ${CMAKE_BINARY_DIR}/sgx/sgcalc.sgx
    COMMENT "embed sgcalc.sgx into the firmware")
target_sources(sgnano PRIVATE ${CMAKE_BINARY_DIR}/generated/sgcalc_image.c)
add_dependencies(sgnano sgcalc)

# SGNO TRACKER の像をビルドしてファームに埋め込む（2026-11-04、ビルトイン）。
# ファイラーの Shift+F11 から起動する。
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/generated/tracker_image.c
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/generated
    COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/scripts/embed_sgx.py ${CMAKE_BINARY_DIR}/sgx/tracker.sgx
            ${CMAKE_BINARY_DIR}/generated/tracker_image.c tracker_image
    DEPENDS tracker ${CMAKE_BINARY_DIR}/sgx/tracker.sgx
    COMMENT "embed tracker.sgx into the firmware")
target_sources(sgnano PRIVATE ${CMAKE_BINARY_DIR}/generated/tracker_image.c)
add_dependencies(sgnano tracker)

# comrun の像をビルドしてファームに埋め込む（2026-12-15）。
# .com を S:/bin/comrun.sgx が無くても走らせる（シェルの .com・run、ファイラーの Enter）。
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/generated/comrun_image.c
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/generated
    COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/scripts/embed_sgx.py ${CMAKE_BINARY_DIR}/sgx/comrun.sgx
            ${CMAKE_BINARY_DIR}/generated/comrun_image.c comrun_image
    DEPENDS comrun ${CMAKE_BINARY_DIR}/sgx/comrun.sgx
    COMMENT "embed comrun.sgx into the firmware")
target_sources(sgnano PRIVATE ${CMAKE_BINARY_DIR}/generated/comrun_image.c)
add_dependencies(sgnano comrun)
