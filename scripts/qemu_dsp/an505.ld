/* QEMU mps2-an505 で DSP のアセンブラを試す（2026-10-31、scripts/qemu_rtos/an505.ld に .time_critical を足したもの） */
MEMORY { RAM (rwx) : ORIGIN = 0x10000000, LENGTH = 4M }
ENTRY(reset_handler)
SECTIONS {
    .text : { KEEP(*(.vectors)) *(.text*) *(.time_critical*) *(.rodata*) . = ALIGN(8); } > RAM
    .data : { *(.data*) . = ALIGN(8); } > RAM
    .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(8); __bss_end = .; } > RAM
    .stack (NOLOAD) : { . = ALIGN(8); . += 16K; __stack_top = .; } > RAM
}
