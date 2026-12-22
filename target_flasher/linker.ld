/*
 * Linker script for K26 SOM Bare-Metal AArch64 QSPI Flasher
 * Runs in OCM (0xFFFC0000 .. 0xFFFDFFFF = 128 KB code/data/stack)
 * Shared Mailbox sits at fixed address 0xFFFE0000 (4 KB)
 * Optional OCM fallback staging buffer at 0xFFFE1000 (64 KB)
 * Primary staging buffer is DDR at 0x02000000 (initialized by FSBL)
 */
ENTRY(_start)

MEMORY
{
    OCM_CODE (rwx) : ORIGIN = 0xFFFC0000, LENGTH = 0x00018000  /* 96 KB */
    OCM_STACK (rw) : ORIGIN = 0xFFFD8000, LENGTH = 0x00008000  /* 32 KB */
}

SECTIONS
{
    . = ORIGIN(OCM_CODE);

    .text.boot : {
        KEEP(*(.text.boot))
    } > OCM_CODE

    .text : {
        *(.text .text.*)
    } > OCM_CODE

    .rodata : ALIGN(8) {
        *(.rodata .rodata.*)
    } > OCM_CODE

    .data : ALIGN(8) {
        *(.data .data.*)
    } > OCM_CODE

    .bss (NOLOAD) : ALIGN(8) {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } > OCM_CODE

    __stack_top = ORIGIN(OCM_STACK) + LENGTH(OCM_STACK) - 16;

    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}
