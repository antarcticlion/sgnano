/* QEMU mps2-an505 でオーバーレイを試す（2026-11-06、scripts/qemu_rtos/an505.ld に newlib の end（_sbrk）を足したもの） */
MEMORY { RAM (rwx) : ORIGIN = 0x10000000, LENGTH = 4M }
ENTRY(reset_handler)
SECTIONS {
    .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) . = ALIGN(8); } > RAM
    .data : { *(.data*) . = ALIGN(8); } > RAM
    .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(8); __bss_end = .; } > RAM
    .stack (NOLOAD) : { . = ALIGN(8); . += 32K; __stack_top = .; } > RAM
    end = .;
}
