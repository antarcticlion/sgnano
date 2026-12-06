/* 動的 SRAM ローダブルモジュールのリンカスクリプト（2026-11-27）。
   番地 0 ベースでリンクし、-Wl,-q で R_ARM_ABS32 再配置を残す。
   scripts/sgmod_pack.py がヘッダ（image_size, bss_size, reloc_count, entry_off, crc32）と再配置表を埋めて C 配列化する。 */
MEMORY
{
    MOD (rwx) : ORIGIN = 0x00000000, LENGTH = 256K
}
ENTRY(sgmod_header)

SECTIONS
{
    .sgmod_header : {
        KEEP(*(.sgmod_header))
    } > MOD
    .text : {
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > MOD
    .data : {
        *(.data .data.*)
        . = ALIGN(8);
    } > MOD
    __sgmod_image_end = .;
    .bss (NOLOAD) : {
        __sgmod_bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(8);
        __sgmod_bss_end = .;
    } > MOD
    __sgmod_image_size = __sgmod_image_end - ORIGIN(MOD);
    __sgmod_bss_size = __sgmod_bss_end - __sgmod_bss_start;
    /DISCARD/ : {
        *(.comment) *(.ARM.attributes) *(.note*) *(.ARM.exidx*) *(.ARM.extab*)
        *(.init_array*) *(.fini_array*)
    }
}
