#!/usr/bin/env bash
# ホスト試験を全部回す（2026-10-03）。終了コードで判定し、失敗したものを最後に並べる。
# 【なぜ】C7 でタイミング表に __in_flash を付けたとき、test_timing.py / test_pio_gen.py を回し忘れて
# コンパイルできなくなっていたのに気づかなかった。変更のたびにこれを回すこと。
cd "$(dirname "$0")/.."
fail=()
for t in test_vmem test_sgx_heap test_ipc test_hid test_fs_util test_ime test_fumit test_edit test_png test_fat_write test_sysdisk test_rtcsave test_drvfix test_fsplit test_part test_fs test_isofs test_lr_overlay test_lowres test_lowres_c test_m7_c test_obj_xform test_raster test_pairs test_frame \
         test_timing test_pio_gen test_vga_sync test_expand test_text test_text_attr test_help_layout test_ruby test_mruby test_mrbpool test_micropython test_zmodem test_msc2048 test_tablet test_rtos test_pairs_rtos test_fetch_pipe test_sound test_vgm test_smf2vgm test_smf2vgm_c test_wav2mp3 test_music_meta test_music_seek test_gfx test_syntax test_sh_term test_sh test_sed_awk test_sgx_fmt test_shell_utils test_shutils_54 test_fuzz_cmds test_curses test_btop_bat test_vdiff test_iconv test_sgcc test_sgcc_link test_sgcc_x86 test_sgcc_6502 test_sgcc_z80 test_sgcc_68000 test_comrun test_crossbench test_cpu_guess test_disasm test_make test_check_style test_doomopl test_dsp_asm test_overlay test_sgnanoime test_sgnano_audio test_sidplay test_archive test_audioasm test_locale_ui test_modes test_sgmod test_dynload test_cpu8086_unit test_cpu386_unit test_cpu_z80_unit test_cpu68000_unit test_pcemu test_vimg_fmt test_pc98emu test_pegc; do
    [ -f "scripts/$t.py" ] || continue
    if python3 "scripts/$t.py" > /dev/null 2>&1; then printf "  OK  %s\n" "$t"
    else printf "  NG  %s\n" "$t"; fail+=("$t"); fi
done
if [ ${#fail[@]} -eq 0 ]; then echo "すべて OK"; else echo "失敗: ${fail[*]}"; exit 1; fi
