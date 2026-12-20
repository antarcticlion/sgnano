# sgnano のリンカ配置（copy_to_ram ビルドでフラッシュに残すもの）。2026-10-29 に CMakeLists.txt から移した。
# SGNANO_STR_IN_FLASH=ON のとき、CMakeLists.txt が include して sgnano_apply_linker_placement(sgnano) を呼ぶ。
# ここを変えたら、ninja reports の build/reports/sram.md と実機の fifo_stall / underrun を確かめること。
function(sgnano_apply_linker_placement target)
    set(_sdk_ld ${PICO_SDK_PATH}/src/rp2_common/pico_crt0/rp2350/memmap_copy_to_ram.ld)
    file(READ ${_sdk_ld} _ld)
    # VGA のリング前半（vga_ring_lo、20KB）を .text の直前（SRAM0〜3 の先頭側）へ置く。
    # .bss は 4KB 境界へそろえるため 0x2003f000 から始まり、そこへ置くと SRAM4〜7 まで
    # はみ出して後半のリングと同じ銀行に落ちる（FB の取得と描画が取り合って mode2〜4 が乱れる）。
    string(REPLACE
        "    .text : {\n        __ram_text_start__ = .;"
        "    .vga_ring_lo (NOLOAD): {\n        . = ALIGN(4096);\n        KEEP(*(.bss.vga_ring_lo))\n        . = ALIGN(4);\n    } > RAM\n\n    .text : {\n        __ram_text_start__ = .;"
        _ld "${_ld}")
    set(_anchor "*(SORT_BY_ALIGNMENT(SORT_BY_NAME(.flashdata*)))")
    string(FIND "${_ld}" "${_anchor}" _pos)
    if(_pos EQUAL -1)
        message(FATAL_ERROR "SGNANO_STR_IN_FLASH: the SDK linker script changed (anchor not found): ${_sdk_ld}")
    endif()

    # 起動時だけ・アプリ時間だけに動く関数。関数単位で .text と、その関数の文字列をフラッシュへ。
    # scripts/find_sram_movable.py で、呼び手がすべてフラッシュか同じく移せる関数で、番地を取られていないと
    # 確かめたもの（2026-10-17）。-ffunction-sections なので関数ごとのセクションで選べる。
    set(SGNANO_COLD_FUNCS
        main vga_init text_init set_sys_clock_pll clock_configure uart_init psram_init usbkbd_init watchdog_enable
        stdio_uart_init stdio_init_all vmem_init_default vreg_set_voltage usblog_boot pmem_init_default text_refresh font_init
        app_boot_reason_capture app_boot_crumb_print kbd_init app_boot_reason_text stack_paint gpio_set_drive_strength gpio_set_slew_rate
        video_set_idle_hook screen_set_fb_prepare
        app_time video_start_frame text_refresh_until app_psram_write_test app_delay_before_start
        # 道具では拾えないが手で確かめたもの: 起動直後のバナー（コンソールがつながった最初の 1 回 = UART なら起動直後の
        # バナーの間で FB は出ていない。loop_once -> console_check から）と、そこからだけ・テスト用アプリのキーからだけ呼ぶ表示
        app_banner vga_print_info render_print_info vga_timing_print_table vga_timing_print app_report_start
        # 2026-11-10: 表示の作り直し・診断（モード切替のアプリ時間だけ。表示は止めてから走る）。
        # core0 の vga_core0_service から呼ぶ display_start_c0 / display_stop_c0 は SRAM のまま
        load_pio_programs vga_set_timing vga_set_mode vga_set_blank vga_recover vga_print_state vga_stop vga_start
        vga_timing_check_pio vga_timing_find vga_timing_check_render vga_timing_freq_name
        video_reset video_print_state
        # ビットマップ面の開け閉め・パレット（モード切替と色の設定だけ。bm8_line / bm8_flush / bm8_wrap_set は SRAM）
        bm8_open bm8_close bm8_palette_default bm8_set_palette bm8_get_palette bm8_enable
        # 2026-11-13: タスク（SGX・言語・シーケンサー・書き出し）からだけ呼ぶもの。割り込み・USB のタスクから呼ぶ
        # midi_irq・midi_usb_rx_byte・midih_*・tx_pump_locked・rx_put_locked・vgm_wav の pull・adcin_irq は SRAM のまま
        vgm_wav_render vgm_cmd_pcm_ram_copy midi_write midi_usb_write midi_usb_host_write host_write_locked din_write midi_read midi_init
        adcin_capture adcin_read adcin_temperature_mc adcin_stats adcin_pair_ok adcin_pin_list adcin_pin_ok
        # 2026-11-13: gfx（フラッシュ）だけが使う浮動小数点の関数
        lroundf sqrtf __wrap_acosf
        # 2026-11-19: 列挙・切断・TOC・FAT の走査だけで呼ぶ冷たい関数（LAN の 10KB を先に確保するため）。
        # USB のデータ経路（io_done・usbhw_epx_*・msc512）と表示・音の熱い経路は SRAM のまま。
        usbpad_mount w_dir_scanned inquiry_done usbmouse_mount done_read_format_cap done_read_toc hcd_device_close
        # 2026-11-24: Core 0 サブタスクの初期化・管理関数（ホット経路の c0task_run_idle / ISR / c0_svc / c0_pendsv は SRAM のまま）
        c0task_init c0task_core0_init c0task_core1_bell_init c0task_create c0task_destroy c0task_snapshot)
    set(_cold_sections "")
    foreach(_fn ${SGNANO_COLD_FUNCS})
        string(APPEND _cold_sections "*(.text.${_fn} .text.${_fn}.* .text.startup.${_fn} .rodata.${_fn}.str1.*) ")
    endforeach()

    # キー・診断・ファイラー・FAT など、アプリ時間か起動時にしか動かないファイル。.text ごとフラッシュへ。
    # filer/filer*.c と ruby/rbrun*.c.o は、ファイルを分割しても新しい .o が同じ扱いになるようにしている。
    set(SGNANO_FLASH_FILES
        usbdiag.c usbiso.c keys.c keys_usb.c app/diag.c testpattern.c filer/filer*.c filer/ftask.c filer/fchrome.c filer/ftext.c filer/fdisasm.c
        filer/flicense.c filer/fja.c filer/fstr.c sgx/sgx.c sgx/sgx_fmt.c sgx/sgx_strtod.c sgx/sgx_heap_fw.c sgx/sgx_file_select.c sgx/sgx_char_select.c ipc/ipc.c sgx/sgx_fft.c sgx/sgx_store.c sgx/sgx_ovl_fw.c filer/fata.c filer/fadc.c filer/fclock.c filer/fedit.c filer/fsyntax.c
        filer/ime.c filer/imecand.c filer/imeheap.c filer/fcopy.c filer/ftree.c filer/fjob.c filer/fsmf.c filer/fshot.c filer/fsplit.c filer/fassoc.c filer/fmenu.c filer/fdrvfix.c filer/fstartup.c filer/fzm.c
        filer/zmodem.c filer/sgremote_work.c video/ddc.c video/mcursor.c app/banner.c app/banner_job.c audio/music/vgm_unpack.c app/rtc.c app/rtcsave.c net/ecm.c net/net.c
        net/netstack_lwip.c net/netsock.c net/tlsclient.c net/mbedtls_platform.c python/pyrun.c fs/fscore.c fs/exfat.c fs/ntfs.c hardware_adc/adc.c usbata.c usbpart.c input/usbserial.c
        filer/settings.c filer/fwallpaper.c input/usbwatch.c
        app/report.c video/screen.c rtos/mb_prof.c pico_printf/printf.c
        strtod mprec gdtoa-gethex gdtoa-hexnan dtoa mallocr freer
        csqrt casin catan cacos cacosh casinh catanh ccos ccosh csin csinh ctan ctanh cexp clog _muldc3 _divdc3
        storage/sysdisk.c storage/vimg_fmt.c storage/vimg.c mem/vmem.c board/board.c
        # 2026-11-13: FB のプリミティブ描画（言語・SGX のタスクからだけ。表示の取得の間は関所で待たされる）
        gfx/gfx_core.c gfx/gfx_path.c gfx/gfx_raster.c gfx/gfx_stroke.c gfx/gfx_shape.c gfx/gfx_blt.c gfx/gfx_image.c gfx/gfx_tiff.c
        gfx/gfx_text.c gfx/gfx_font.c gfx/gfx_font_rom.c gfx/gfx_sys.c
        # 2026-11-07: シーケンサー（約 20KB）と PNG の解読（約 8KB）。どちらも FB を出したままアプリ時間の外で走るのは関所の中だけ
        # （曲のデータ・解読の作業場がもとから PSRAM）なので、フラッシュのコードを取りに行っても取得の間は待たされるだけ
        audio/sndseq.c image/png.c
        # 2026-11-10: ファイラーの冷たい窓。fvgm は再生中 FB を隠し、frender・fdel・kbdcfg は
        # ファイラー（テキスト面）のアプリ時間だけ。fdel の USB 完了の受け口は __not_in_flash_func で SRAM のまま
        filer/fvgm.c filer/frender.c filer/farc.c filer/fdel.c filer/kbdcfg.c
        # 2026-11-13: ユーザーの GPIO / PIO2 の口（SGX・言語のタスクからだけ呼ぶ。割り込み・USB の完了からは呼ばない）
        gpio/userio.c
        # 2026-11-27: 動的 SRAM ローダブルモジュール基盤（目録・ローダー・埋込バイナリ・OPL フラッシュフォールバック）はフラッシュへ
        mod/sgmod.c
        # VGA の PIO プログラム生成（モード切替のときだけ。表示は止めてから）
        video/vga_pio_gen.c
        # 2026-12-18（ユーザー指示: SRAM のホットパス以外をフラッシュへ）: SRAM の関数から直接呼ばれず（呼び手が
        # すべてフラッシュのコード）、割り込み・USB の完了・関数の表からも呼ばれないもの。CPU 判別（SGX・ファイラー・
        # シェル）、MP3 / OGG の長さとタグ（曲を開くとき）、フォントのインストール、libc / libm の文字列・数の読み・
        # 暦・複素数の下回り
        sgx/cpu_guess.c audio/music/music_meta.c filer/finstall.c
        # ローレゾの自己検証の素朴な描画（遠隔コマンド LRCHECK だけ。表示を止めて走る）
        video/lowres_ref.c
        strstr cephes_subr gmtime_r strtoimax strtoll)
    foreach(_flash_file ${SGNANO_FLASH_FILES})
        string(APPEND _cold_sections "*${_flash_file}.o(.text*) ")
    endforeach()
    # VGM の再生（ymfm と src/audio/music、2026-11-08）: 合成の熱い関数（ym2151::generate・output_4op・compute_volume・エンジンの
    # vgm_render_multi・SegaPCM・OKI・補間）と正弦・指数の表は SRAM に残す。フラッシュに置くと XIP キャッシュが外れ続け、
    # Power Drift の 4 曲目で SGX（PSRAM のコード）の 106% に対して 616% になった。ここに並べる冷たい関数（開く・書く・作り直す・
    # 閉じる・GD3 の読み）と文字列だけフラッシュへ（音程の表 s_phase_step と compute_phase_step は SRAM: LFO で音程を揺らす曲では
    # 演算子ごと・標本ごとに引く。Power Drift の 4 曲目。フラッシュに置いていた）。漏れても SRAM に残るだけ。
    # read は CPU の読み返し（ymfm の read / read_data / read_status）だけを冷たくする（2026-11-13: `.text*read*` が
    # 標本ごとに ROM を引く ymfm_external_read（YM2608 / YM2610 の ADPCM）・vgm_rom_read（C140 / K054539 / C352 /
    # OKIM6295）・oki6295_mem_read までフラッシュへ送り、Misty Blue（YM2608）の load が 95% で音が切れた）
    set(_music_cold_pats
        .text*C1E* .text*C2E* .text*D1E* .text*D2E* .text*reset* .text*write* .text*save_restore* .text*4readE* .text*read_data* .text*status*
        .text*timer* .text*log_keyon* .text*prescale* .text*assign_operators*
        .text*invalidate_caches* .text.vgm_open .text.vgm_*_open .text*close* .text.vgm_set_* .text.vgm_info .text.vgm_outputs .text.vgm_mixed_sram_buf
        .text.parse_gd3 .text.gunzip .text.chips_open .text.chips_open_* .text.ds_start .text.data_block .text.vgm_spcm_rom .text.utf16* .text*make*
        .rodata*.str1.* .rodata*ym2608_rhythm_rom*
        # 【2026-11-13】オーバーレイの外（起動時の music_cfg_init・書き出しのあとの music_render_error）から呼ぶ小さい関数
        .text*_pct .text.vgm_wav_error
        # 【2026-11-16】PSRAM に入らない曲の書き出し（ページで引く道。開くのと、曲の外の作業）
        .text.vgm_open_src .text.render_paged .text.vgm_read_error .text.data_block_paged .text.copy_block
        # 【2026-11-24】C352 のノイズ声時など稀な低速フォールバック（中で毎標本 PSRAM ROM を読むためフラッシュで十分）
        .text.c352_render_slow)
    # 【2026-11-13】YM2608 のリズムの ROM（8KB）もフラッシュへ（SRAM 不足 #78）。読むのは鳴っているリズムの音だけで、1 バイトで 2 標本
    # 進むので XIP キャッシュの外れは少ない。読む関数（ymfm_external_read）は SRAM のまま
    string(REPLACE ";" " " _music_cold_list "${_music_cold_pats}")
    # music.c（曲の開け閉めと 512 フレームごとの呼び出し）・vgm_wav.c（非実時間の WAV 書き出し専用）・
    # OPL / OPM / OPN / PCM2 / MP3 フラッシュフォールバックおよび埋込モジュールバイナリは丸ごとフラッシュ
    set(_music_cold "*audio/music/music.c.o(.text* .rodata*) *audio/music/vgm_wav.c.o(.text* .rodata*) *third_party/ymfm/src/*.o(.text* .rodata*) *audio/music/vgm_ymfm.cpp.o(.text* .rodata*) *audio/music/vgm_ymfm_opl.cpp.o(.text* .rodata*) *audio/music/vgm_ymfm_opm.cpp.o(.text* .rodata*) *audio/music/vgm_extra2.c.o(.text.vgm_pcm2_fb_* .text.c352_* .text.oki6295_* .text.k054539_* .rodata*) *sgmod_*.c.o(.text* .rodata*) *audio/music/*.o(${_music_cold_list})")

    # PNG の行を受け取る・入力を渡す関数（解読の中からだけ、関所の中で呼ばれる）。名前がありふれているので fpng.c.o に限る。
    # 読み出しの完了の受け口（s_start / s_data / s_end）と、関所を立てる前に走る fpng_work・setup は SRAM のまま（2026-11-07）
    string(APPEND _cold_sections "*fpng.c.o(.text.rd .text.on_row .text.put_row) ")
    # 2026-12-18: SRAM に置かれていた冷たい定数（読むのはフラッシュのコードだけ）。曲の設定の既定値（起動のとき
    # Music.cfg が無ければ書く）・設定の見本・言語の表・EDID の表示の文字列（ddc.c はフラッシュ。video/*.o の文字列を
    # RAM に残す決まりから外す）
    string(APPEND _cold_sections "*music_cfg.c.o(.rodata.DEFAULT_CFG) *settings.c.o(.rodata.sample.0) *fstr.c.o(.rodata.K.0) *video/ddc.c.o(.rodata*) ")

    # 文字列だけフラッシュに残すが、この .o は除く（毎フレーム読むもの）。
    set(SGNANO_STR_IN_RAM_OBJS "*src/video/*.o *status.c.o *usbfat.c.o *isofs.c.o *fio.c.o *fpng.c.o *fload.c.o *png.c.o *usbmsc.c.o *report.c.o *ansikey.c.o")

    # MicroPython のよく使う関数（2026-10-31）。VM はフラッシュから走り、XIP キャッシュ（16KB・2 ウェイ・1 ウェイ 8KB）を
    # PSRAM のヒープ・スタックと分け合う。並びがなりゆきだと、コードが少し変わっただけでよく使う関数どうしがキャッシュの同じ場所を
    # 取り合い、速さが ±20% 揺れた（m640.py 100 秒 <-> 121 秒）。上から熱い順に、8KB の境目から 1 つながりに並べる
    # （前の約 8KB は互いに追い出さない）。順番は core1 の PC を数えた結果（docs/notes/micropython.md）
    set(SGNANO_PY_HOT
        "vm.o:.text.mp_execute_bytecode" "vm.o:.rodata.entry_table.*"
        mp_map_lookup mp_obj_float_binary_op float_binary_op mp_load_global mp_load_name mp_store_name mp_store_global
        mp_obj_get_float_maybe mp_obj_get_type mp_obj_dict_store nlr_push nlr_push_tail nlr_pop mp_obj_is_true
        mp_call_function_n_kw fun_builtin_3_call fun_builtin_var_call mp_arg_check_num_sig mp_obj_get_int mp_obj_get_int_maybe
        mp_handle_pending mp_getiter mp_iternext range_it_iternext find_qstr qstr_hash mp_load_method mp_load_method_maybe mp_load_attr
        # ここから 2 段目（1 段目と同じ場所を使うが、2 ウェイなので残りやすい）
        mp_binary_op fun_bc_call mp_setup_code_state mp_unary_op mp_obj_subscr list_subscr mp_get_index math_generic_1
        mp_obj_new_int_from_float mp_obj_int_make_new mp_obj_new_int mp_obj_instance_attr mp_obj_get_float mp_obj_float_get
        mp_call_function_1 mp_obj_equal mp_obj_is_callable)
    set(_py_hot "        . = ALIGN(8192);   /* sgnano: MicroPython hot code, contiguous (2026-10-31) */\n")
    foreach(_h ${SGNANO_PY_HOT})
        if(_h MATCHES "^([^:]+):(.+)$")
            string(APPEND _py_hot "        *libmicropython.a:${CMAKE_MATCH_1}(${CMAKE_MATCH_2})\n")
        else()
            string(APPEND _py_hot "        *libmicropython.a:*(.text.${_h})\n")
        endif()
    endforeach()

    # mruby のよく使う関数（2026-10-31、MicroPython と同じ考え）。VM（mrb_vm_exec、-O2 で 35KB）はキャッシュより大きいので、
    # VM のすぐ後ろに、VM から呼ぶ小さい関数を熱い順に 1 つながりに並べる（順番は HAT.RB・M640.RB の core1 の PC を数えた結果）。
    # 「mrb:」で始まるものはファームの側の Machine（src/ruby/mrb/*.c）
    set(SGNANO_RB_HOT
        mrb_vm_exec "iv_get*" "flo_to_i" math_cos mrb_vm_find_method mrb_gc_protect mrb_ensure_float_type
        "mrb:rbm_nums" mrb_get_arg1 check_argument_count math_sqrt "mrb:f_pset" "mrb:m_rgb" mrb_vm_const_get
        mrb_task_run_once "mrb:rbm_fb_bits" mrb_obj_alloc mrb_float_value mrb_to_flo mrb_as_float mrb_get_args
        math_sin mrb_hash_get mrb_ary_ref mrb_ary_set mrb_int_value cipush cipop)
    set(_rb_hot "        . = ALIGN(8192);   /* sgnano: mruby hot code, contiguous (2026-10-31) */\n")
    foreach(_h ${SGNANO_RB_HOT})
        if(_h MATCHES "^mrb:(.+)$")
            string(APPEND _rb_hot "        *mrb/*.c.o(.text.${CMAKE_MATCH_1})\n")
        else()
            string(APPEND _rb_hot "        *libmruby.a:*(.text.${_h})\n")
        endif()
    endforeach()

    # SG BASIC のよく使う関数を 1 か所に（2026-11-01）。BASIC のコードはフラッシュで、PSRAM のデータと 16KB の XIP キャッシュを
    # 取り合う。散らばっていると並び一つで外れ方が変わった（同じ中身で hatc.bas が 5.7 秒と 7.4 秒）
    set(SGNANO_SGB_HOT
        exec_loop vm_symbol_var symc_check vm_symbol_type symbol_type_uncached vm_symbol_write vm_symbol_array assign_value
        binary_op mknum mknum_typed value_num value_int value_double value_truth value_to_int16 num_round check_range
        vm_lvalue_offset vm_lvalue_read vm_lvalue_write do_for do_next do_gosub do_return vm_builtin do_platform sg_str_new)
    set(_sgb_hot "        . = ALIGN(8192);   /* sgnano: SG BASIC hot code, contiguous (2026-11-01) */\n")
    foreach(_h ${SGNANO_SGB_HOT})
        string(APPEND _sgb_hot "        *libsgbasic_fw.a:*(.text.${_h})\n")
    endforeach()

    # フラッシュに残す節（SDK のリンカスクリプトのアンカーの直後へ入れる）。
    # _cold_sections は上の 2 つのリストから作る。
    string(CONCAT SGNANO_PLACEMENT_LD
        "${SGNANO_DYN_LD}"
        "        *(EXCLUDE_FILE(${SGNANO_STR_IN_RAM_OBJS}) .rodata*.str1.*)   /* sgnano: string literals stay in flash */\n"
        "        *pngview.c.o(.text* .rodata*)   /* sgnano: image code stays in flash */\n"
        "        *banner_job.c.o(.text* .rodata*) *banner.c.o(.rodata*)   /* sgnano: boot banner stars, 64 KB of patterns (app time only; 2026-11-16) */\n"
        "        *lrdemo.c.o(.text* .rodata*) *audiotest.c.o(.text* .rodata*)   /* sgnano: test application only */\n"
        "        *mcursor.c.o(.rodata*) *fata.c.o(.rodata*) *fclock.c.o(.rodata*) *fedit.c.o(.rodata*) *fsyntax.c.o(.rodata*) *ime.c.o(.rodata*) *imecand.c.o(.rodata*)   /* sgnano: drive info tables (filer, app time only; 2026-10-10) */\n"
        "        *net/ecm.c.o(.rodata*) *net/net.c.o(.rodata*) *net/netstack_lwip.c.o(.rodata*)   /* sgnano: LAN (CDC-ECM), app time only (2026-10-10) */\n"
        "        *lib/lwip/src/*.o(.text* .rodata*)   /* sgnano: lwIP runs in app time only (2026-10-10) */\n"
        "        *src/gfx/*.c.o(.text* .rodata*)   /* sgnano: primitive drawing (tasks only; stb_image tables too, 2026-11-13) */\n"
        "        *lib/mbedtls/library/*.o(.text* .rodata*)   /* sgnano: mbedTLS for Ruby sockets (app time; 2026-10-30) */\n"
        "        *libsgnano_mbedtls.a:*(.text* .rodata*)   /* sgnano: the mbedTLS archive members (2026-10-30) */\n"
        "        *src/archive/*.c.o(.text* .rodata*) *third_party/lzma/C/*.o(.text* .rodata*) *third_party/bzip2/*.o(.text* .rodata* .data*) *miniz_tdef.c.o(.text* .rodata*)   /* sgnano: compression and archives (tasks only; the bzip2 tables are .data but never written; 2026-11-17) */\n"
        "        *sgnanoime/src/*.o(.text* .rodata*)   /* sgnano: the kana-kanji IME (app time only; 2026-11-03. src/sgnanoime since 2026-11-17) */\n"
        "        *sgnano-audio/src/*.o(.text* .rodata*) *sgnano-audio/third_party/stb/*.o(.text* .rodata*) *miniz_tinfl.c.o(.text* .rodata*) *libc.a:lib_a-qsort.o(.text*) *libg.a:lib_a-qsort.o(.text*)   /* sgnano: OGG/MP3 flash fallback and codec glue (codec.mp3 is a dynamic SRAM module; 2026-11-27) */\n"
        "        ${_music_cold}   /* sgnano: the cold half of ymfm and the VGM engine (open, write, reset ...). The synthesis stays in SRAM (2026-11-08) */\n"
        "${_py_hot}"
        "        *libmicropython.a:*(.text* .rodata*)   /* sgnano: MicroPython (2026-10-30) */\n"
        "${_sgb_hot}"
        "        *libsgbasic_fw.a:*(.text* .rodata*)   /* sgnano: SG BASIC (built in; runs like an SGX program, 2026-10-31) */\n"
        "        *libsgsh.a:*(.text* .rodata*)   /* sgnano: the shell (built in; runs like an SGX program, 2026-11-01) */\n"
        "        *libc.a:lib_a-strtol.o(.text*) *libc.a:lib_a-strtoul.o(.text*) *libg.a:lib_a-strtol.o(.text*) *libg.a:lib_a-strtoul.o(.text*)   /* sgnano: libc used only by SG BASIC (2026-10-31) */\n"
        "        *python/pyrun.c.o(.text* .rodata*)   /* sgnano: MicroPython runner (2026-10-30) */\n"
        "        *filer/filer*.c.o(.rodata*)   /* sgnano: filer screen tables (flash code, app time only; 2026-10-10, about 0.5 KB) */\n"
        "        *filer/fzm.c.o(.rodata*) *filer/zmodem.c.o(.rodata*)   /* sgnano: ZMODEM (the FB is hidden while it runs; 2026-10-16) */\n"
        "        *filer/ftext.c.o(.rodata*) *filer/fchrome.c.o(.rodata*) *filer/fdisasm.c.o(.rodata*)   /* sgnano: viewer and screen frame tables (app time only; 2026-10-17, disasm 2026-12-15) */\n"
        "${_rb_hot}"
        "        EXCLUDE_FILE(*sgnano-audio/* *third_party/ymfm/*) *third_party/*.o(.text* .rodata*)   /* sgnano: (not sgnano-audio / ymfm: the ymfm synthesis stays in SRAM, 2026-11-08) mruby/c, the compiler and Prism (SPEC_mruby.md; mode 1, no FB; 2026-10-11) */\n"
        "        *ruby/rbcore.c.o(.text* .rodata*) *ruby/rbrun*.c.o(.text* .rodata*) *ruby/rbterm.c.o(.text* .rodata*) *ruby/rblibc.c.o(.text* .rodata*) *ruby/rbfile.c.o(.text* .rodata*) *ruby/rbfs.c.o(.text* .rodata*) *ruby/rbpath.c.o(.text* .rodata*) *ruby/rbmachine.c.o(.text* .rodata*) *mrb/*.c.o(.text* .rodata*) *ruby/rbfh.c.o(.text* .rodata*) *libmruby.a:*(.text* .rodata*)   /* sgnano: Ruby runner, file I/O and Machine (and the mruby prototype) (rbtick.c and rbfsio.c stay in RAM) */\n"
        "        *pico_double/double_math.c.o(.text*) *pico_double/double_sci_m33.S.o(.text*) *libm.a:lib_a-s_erf.o(.text*) *libm.a:lib_a-e_exp.o(.text*) *libm.a:lib_a-s_fabs.o(.text*)   /* sgnano: math used only by Ruby (Math module). Checked: a build without Ruby keeps none of them in RAM */\n"
        "        *libm.a:lib_a-sf_sin.o(.text* .rodata*) *libm.a:lib_a-sf_cos.o(.text* .rodata*) *libm.a:lib_a-sf_tan.o(.text* .rodata*) *libm.a:lib_a-ef_rem_pio2.o(.text* .rodata*) *libm.a:lib_a-kf_rem_pio2.o(.text* .rodata*) *libm.a:lib_a-kf_sin.o(.text* .rodata*) *libm.a:lib_a-kf_cos.o(.text* .rodata*) *libm.a:lib_a-kf_tan.o(.text* .rodata*) *libm.a:lib_a-sf_scalbn.o(.text* .rodata*) *libm.a:lib_a-sf_fabs.o(.text* .rodata*)   /* sgnano: newlib sinf/cosf/tanf, only handed to SGX programs (ABI 5.49, 2026-12-19) */\n"
        "        *libc.a:lib_a-memchr-stub.o(.text*) *libc.a:lib_a-strpbrk.o(.text*) *libc.a:lib_a-setjmp.o(.text*) *libg.a:lib_a-memchr-stub.o(.text*) *libg.a:lib_a-strpbrk.o(.text*) *libg.a:lib_a-setjmp.o(.text*)   /* sgnano: libc used only by Ruby */\n"
        "        *(.text.flashcold*)   /* sgnano: functions marked cold (usbfat / usbmsc / usbufi) */\n"
        "        *(.rodata.flashcold.*)   /* sgnano: strings of the cold functions (only they use them; 2026-10-09, about 4 KB of SRAM) */\n"
        "        *sgcalc_image.c.o(.rodata*)   /* sgnano: the built-in SGCALC image stays in flash (2026-11-04) */\n"
        "        *tracker_image.c.o(.rodata*)   /* sgnano: the built-in SGNO TRACKER image stays in flash (2026-11-04) */\n"
        "        *comrun_image.c.o(.rodata*)   /* sgnano: the built-in comrun image stays in flash (2026-12-15) */\n"
        "        *(.rodata.app_banner.str1.4) *(.rodata.edid_lines.str1.4) *(.rodata.edid_name.str1.4) *(.rodata.ddc_report.str1.4) *(.rodata.ddc_init.str1.4) *(.rodata.read_at.constprop.0.str1.4) *keys_usb.c.o(.rodata.storage_keys .rodata.usb_keys)   /* sgnano: boot banner, DDC and test-app key tables (2026-10-10, about 2.4 KB of SRAM) */\n"
        "        *timing.c.o(.rodata*.str1.*) *screen.c.o(.rodata*.str1.*)   /* sgnano: video strings used only at boot / by keys */\n"
        "        ${_cold_sections}  /* sgnano: cold code (keys, diagnostics, FAT) stays in flash */")
    string(REPLACE "${_anchor}" "${_anchor}\n${SGNANO_PLACEMENT_LD}" _ld "${_ld}")

    # 【2026-11-13】VGM の合成（ymfm と VGM エンジンの熱い半分、約 61KB）をオーバーレイにする（SRAM 不足 #78、ユーザー判断）。
    # 番地は SRAM（.bss のすぐ後ろ = アリーナの先頭）に結び、中身はフラッシュに置く（起動時には写さない）。番地の範囲はふだん
    # アリーナに「貸せる区画」として入り、ほかに空きが無いときだけ貸す。曲を鳴らす・WAV に書き出す間だけ music.c が取り戻して
    # 写す（vmem_lend_*）。冷たい半分（開く・書く・閉じる…）は上の _music_cold でフラッシュのまま。.data・.bss はふつうの RAM
    # 【2026-11-13】OPL 系（ymfm_opl と vgm_ymfm_opl.cpp、約 10.7KB）は別の区画 .music_ovl_opl（本体のすぐ後ろ）。OPL の曲のときだけ写す。
    # 本体の区画が先、OPL が後ろ: テキスト面を上の端から取るので、OPL の区画はふだんの空き（ファイラーの一覧の跡）と隣り合い、
    # 足りないときはまず OPL の区画を貸す（モード 3〜6 と OPL 以外の VGM を同時に使える）
    # 【2026-11-27】ymfm 全チップ（"ymfm.opl" / "ymfm.opm" / "ymfm.opn"）、PCM2（"vgm.pcm2": OKIM6295/K054539/C352）、
    # および MP3 デコーダ（"codec.mp3"）を 動的 SRAM ローダブルモジュールへ移行済み。
    set(_music_ovl_core "*audio/music/vgm_engine.c.o *audio/music/vgm_extra.c.o *audio/music/vgm_extra2.c.o *audio/music/vgm_pcm.c.o *audio/music/vgm_rf5c.c.o")
    set(_music_ovl_objs "${_music_ovl_core}")
    string(REPLACE "        *(.text*)\n        *(.fini)" "        *(EXCLUDE_FILE(${_music_ovl_objs}) .text*)\n        *(.fini)" _ld "${_ld}")
    string(REPLACE "        *(.rodata*)\n" "        *(EXCLUDE_FILE(${_music_ovl_objs}) .rodata*)\n" _ld "${_ld}")
    set(_music_ovl_in "")
    string(REPLACE " " ";" _music_ovl_list "${_music_ovl_core}")
    foreach(_o ${_music_ovl_list})
        string(APPEND _music_ovl_in "        ${_o}(.text* .rodata*)\n")
    endforeach()
    string(REPLACE "    .heap (NOLOAD):"
        "    .music_ovl ALIGN(32) : {\n        __music_ovl_start__ = .;   /* sgnano: the VGM synthesis overlay (2026-11-13) */\n${_music_ovl_in}        . = ALIGN(32);\n        __music_ovl_end__ = .;\n        . += 32;   /* the arena's guard word of the lendable block */\n    } > RAM AT> FLASH\n    __music_ovl_source__ = LOADADDR(.music_ovl);\n    ASSERT((__music_ovl_start__ & 31) == 0, \".music_ovl must be 32-byte aligned\")\n\n    .heap (NOLOAD):"
        _ld "${_ld}")
    foreach(_must "__music_ovl_start__" "EXCLUDE_FILE(${_music_ovl_objs}) .text*" "EXCLUDE_FILE(${_music_ovl_objs}) .rodata*")
        string(FIND "${_ld}" "${_must}" _p)
        if(_p EQUAL -1)
            message(FATAL_ERROR "sgnano: the music overlay could not be placed (${_must}); the SDK linker script changed")
        endif()
    endforeach()
    file(WRITE ${CMAKE_BINARY_DIR}/memmap_sgnano.ld "${_ld}")
    pico_set_linker_script(${target} ${CMAKE_BINARY_DIR}/memmap_sgnano.ld)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_sdk_ld})
endfunction()
