# 常駐コードの動的ロード（SPEC_dynload.md、2026-11-28 ユーザー決定の方式 C）。
# 区画（dynmod）ごとに:
#   - ファイルを -mlong-calls -mword-relocations -fno-optimize-sibling-calls で組む（区画の外への呼び出し・番地の読み込みを 32 ビットの絶対番地にする）
#   - .text をフラッシュの印つきの範囲（__dyn_<名前>_start__ .. __dyn_<名前>_end__）に置く（SGNANO_DYN_LD を placement.cmake が差し込む）。
#     フラッシュのまま呼べば「SRAM に入らないときの版」（遅いが動く）
#   - 公開の関数ごとに --wrap を付け、外からの呼び出しを SRAM の跳び台（__wrap_関数）へ向ける。跳び台の飛び先は載せていなければ
#     フラッシュの元（__real_関数）、載せたら SRAM の写し（src/mod/dynload.c が書き替える）
#   - リンクのあと scripts/dyn_pack.py が、区画の中を指す ABS32 の置き場の一覧を作り、ELF のフラッシュの表（dyn_<名前>_rel）へ書き込む
# 区画を足すときは SGNANO_DYNMODS に名前を足し、FILES・OBJ（ファイルの並び。同じ順で）・SYMS を書く。SYMS は区画の .o の公開の関数（nm で T）全部
# （dyn_pack.py が .o の公開の関数と、ELF の __wrap_ の跳び台を照らし合わせ、抜けがあれば組み立てを止める）

set(SGNANO_DYNMODS pad mouse tablet ufi iso filer)

# ゲームパッド（usbpad.c、2026-11-28）
set(SGNANO_DYN_pad_FILES src/input/usbpad.c)
set(SGNANO_DYN_pad_OBJ   usbpad.c.o)
set(SGNANO_DYN_pad_SYMS
    usbpad_axis_name usbpad_count usbpad_ctrl_in_len usbpad_ds3_demo_what usbpad_ds3_init usbpad_ds3_leds
    usbpad_ds3_present usbpad_ds3_rumble usbpad_ds3_rumble_demo usbpad_ds3_rumble_get usbpad_get
    usbpad_get_configuration usbpad_get_report_done usbpad_get_report_once usbpad_has_reports usbpad_is_ds3
    usbpad_is_pad usbpad_mount usbpad_needs_setup usbpad_port_status usbpad_print_info
    usbpad_reopen_ep0 usbpad_report usbpad_report_len usbpad_reports_of usbpad_reset usbpad_reset_port
    usbpad_rumble usbpad_set_configuration usbpad_set_idle usbpad_set_protocol_report usbpad_set_report_done
    usbpad_task usbpad_toggle_int_out usbpad_umount usbpad_waiting_for_enable
    tuh_hid_report_sent_cb)

# マウス（usbmouse.c、2026-11-28）
set(SGNANO_DYN_mouse_FILES src/input/usbmouse.c)
set(SGNANO_DYN_mouse_OBJ   usbmouse.c.o)
set(SGNANO_DYN_mouse_SYMS
    usbmouse_addr usbmouse_clear_travel usbmouse_connected usbmouse_get_report_done usbmouse_get_report_once usbmouse_mount
    usbmouse_print_info usbmouse_probe usbmouse_raw_dump usbmouse_rebind usbmouse_report usbmouse_report_len usbmouse_reset
    usbmouse_state usbmouse_task usbmouse_umount tuh_hid_set_protocol_complete_cb)

# ペンタブレット（usbtablet.c、2026-11-28）
set(SGNANO_DYN_tablet_FILES src/input/usbtablet.c)
set(SGNANO_DYN_tablet_OBJ   usbtablet.c.o)
set(SGNANO_DYN_tablet_SYMS
    usbtab_get_report_done usbtab_is usbtab_match usbtab_mount usbtab_protocol_done usbtab_report usbtab_set_report_done
    usbtab_state usbtab_task usbtab_umount)

# USB の光学・FDD（usbufi.c、2026-11-28）。TinyUSB のクラスドライバの表は区画の外（src/input/usbapp.c）
set(SGNANO_DYN_ufi_FILES src/input/usbufi.c)
set(SGNANO_DYN_ufi_OBJ   usbufi.c.o)
set(SGNANO_DYN_ufi_SYMS
    usbufi_block_io usbufi_block_ready usbufi_cd_io usbufi_cd_ready usbufi_describe usbufi_drive usbufi_eject usbufi_fat_open usbufi_force usbufi_force_1440 usbufi_force_format usbufi_get usbufi_iso_open
    usbufi_mode_sense usbufi_play usbufi_play_app_time usbufi_play_status usbufi_play_stop usbufi_play_tap usbufi_play_track
    usbufi_print_info usbufi_probe usbufi_read_sector usbufi_release usbufi_reprobe usbufi_scsi_in usbufi_scsi_poll
    usbufi_sector usbufi_task usbufi_toc
    usbufi_drv_init usbufi_drv_deinit usbufi_drv_open usbufi_drv_set_config usbufi_drv_xfer_cb usbufi_drv_close)

# ISO9660（isofs.c、2026-11-28）
set(SGNANO_DYN_iso_FILES src/input/isofs.c)
set(SGNANO_DYN_iso_OBJ   isofs.c.o)
set(SGNANO_DYN_iso_SYMS
    isofs_busy isofs_device_gone isofs_list isofs_stream isofs_stream_cancel isofs_stream_resume isofs_use_vimg)

# ファイラーの SRAM 側（fio.c・fpng.c・fload.c、2026-11-28）。長い仕事の振り分け filer_work は区画の外（fwork.c）
set(SGNANO_DYN_filer_FILES src/filer/fio.c src/filer/fpng.c src/filer/fload.c)
set(SGNANO_DYN_filer_OBJ   fio.c.o fpng.c.o fload.c.o)
set(SGNANO_DYN_filer_SYMS
    filer_log_flush fio_list_done fio_log fio_work fio_write_done
    fsrc_busy fsrc_cancel fsrc_resume fsrc_stream fsrc_use_fs fsrc_use_iso
    fpng_abort fpng_active fpng_app_time fpng_open fpng_status fpng_work
    fload_abort fload_active fload_app_time fload_close fload_data fload_failed fload_file_size fload_loaded fload_open
    fload_open_mem fload_size)

# リンクの台本へ差し込む行（placement.cmake の SGNANO_PLACEMENT_LD の頭に入る）
set(SGNANO_DYN_LD "")
# 区画の頭の手前に 8 バイト空ける（2026-12-12）: 手前に置かれた配列の「末尾の次」の番地
# （ループの終わりの印としてリテラルプールに入る）が区画の頭とちょうど同じになると、
# dyn_pack.py が「区画を指すポインタ」と見なして組み立てを止めた（timing.c の表と pad）。
foreach(_m ${SGNANO_DYNMODS})
    string(APPEND SGNANO_DYN_LD "        . = ALIGN(8) + 8; __dyn_${_m}_start__ = .;\n")
    foreach(_o ${SGNANO_DYN_${_m}_OBJ})
        string(APPEND SGNANO_DYN_LD "        *${_o}(.text*)   /* sgnano: dynamic module ${_m} (SPEC_dynload.md, 2026-11-28) */\n")
    endforeach()
    string(APPEND SGNANO_DYN_LD "        . = ALIGN(8); __dyn_${_m}_end__ = .;\n")
endforeach()

function(sgnano_apply_dynmods target)
    set(_gen "${CMAKE_BINARY_DIR}/generated")
    file(MAKE_DIRECTORY "${_gen}")
    set(_args "")
    foreach(_m ${SGNANO_DYNMODS})
        set_source_files_properties(${SGNANO_DYN_${_m}_FILES} TARGET_DIRECTORY ${target}
            PROPERTIES COMPILE_OPTIONS "-mlong-calls;-mword-relocations;-fno-optimize-sibling-calls")
        # -fno-optimize-sibling-calls: 末尾呼び出しを b.w（PC からの相対）にしない。-mlong-calls を付けても末尾の printf が
        # b.w になり、区画の外を相対で指して写すと壊れる所が残った（usbufi.c の toc_print、2026-11-28。dyn_pack.py が見つけた）
        set(_n 0)
        set(_s "/* generated by ld/dynmod.cmake (SPEC_dynload.md). The trampolines of the dynamic module ${_m}. */\n")
        string(APPEND _s "    .syntax unified\n    .thumb\n    .section .time_critical.dyn_${_m}_tramp, \"ax\"\n    .balign 4\n")
        string(APPEND _s "    .global dyn_${_m}_tramp_start\ndyn_${_m}_tramp_start:\n")
        foreach(_f ${SGNANO_DYN_${_m}_SYMS})
            target_link_options(${target} PRIVATE -Wl,--wrap=${_f})
            # ldr.w pc, [pc, #0]: 4 バイト整列の番地の命令は、すぐ後ろの語（飛び先）を読む。語は dynload.c が書き替える
            string(APPEND _s "    .balign 4\n    .global __wrap_${_f}\n    .type __wrap_${_f}, %function\n    .thumb_func\n__wrap_${_f}:\n    ldr.w pc, [pc, #0]\n    .word __real_${_f}\n")
            math(EXPR _n "${_n} + 1")
        endforeach()
        string(APPEND _s "    .global dyn_${_m}_tramp_end\ndyn_${_m}_tramp_end:\n")
        # 跳び台の数と、区画の中を指す番地の置き場の表（中身は dyn_pack.py がリンクのあとで書く。頭の語は印と数）
        string(APPEND _s "    .section .flashdata.dyn_${_m}_rel, \"a\"\n    .balign 4\n    .global dyn_${_m}_rel\ndyn_${_m}_rel:\n    .word 0x4C45524Eu\n    .word 0\n    .space 4 * 4096\n")
        string(APPEND _s "    .global dyn_${_m}_tramp_count\n    .section .rodata.dyn_${_m}_count, \"a\"\n    .balign 4\ndyn_${_m}_tramp_count:\n    .word ${_n}\n")
        file(WRITE "${_gen}/dyn_${_m}_tramp.S" "${_s}")
        target_sources(${target} PRIVATE "${_gen}/dyn_${_m}_tramp.S")
        set(_objs "")
        foreach(_f ${SGNANO_DYN_${_m}_FILES})
            list(APPEND _objs "${CMAKE_BINARY_DIR}/CMakeFiles/${target}.dir/${_f}.o")
        endforeach()
        string(REPLACE ";" "," _objs "${_objs}")
        list(APPEND _args "${_m}=${_objs}")
    endforeach()
    target_link_options(${target} PRIVATE -Wl,-q)     # 再配置の記録を残す（dyn_pack.py が読む。書き込む像は変わらない）
    target_compile_definitions(${target} PRIVATE SGNANO_DYNLOAD=1)
    # リンクのあと、UF2・bin・hex を作る前に（pico_add_extra_outputs より先に登録すること）
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/scripts/dyn_pack.py $<TARGET_FILE:${target}> ${_args}
        COMMENT "dynamic modules: relocation tables (scripts/dyn_pack.py)")
endfunction()
