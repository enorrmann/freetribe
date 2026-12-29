/*
 * Linker script for Freetribe.
 *
 * Program runs from on-chip RAM and initialises the hardware by itself.
 *
 * For loaders which do not set up DDR, and for the standalone bootloader.
 */

OUTPUT_FORMAT("elf32-littlearm", "elf32-littlearm", "elf32-littlearm")
OUTPUT_ARCH(arm)
ENTRY(start)

HEAP_SIZE = 0x2000;
STACK_SIZE = 0x1f80;
VECTOR_TABLE_SIZE = 0x80;

MEMORY
{
    OC_RAM (rwx)    : ORIGIN = 0x80000000, LENGTH = 0x20000
    ARM_RAM (rwx)   : ORIGIN = 0xFFFF0000, LENGTH = 0x2000
}

SECTIONS
{
    .rsthand :
    {
        *init.S.o(.text .text.*)
    } > OC_RAM

    /* Built with -ffunction-sections and -fdata-sections, so the wildcards
     * are necessary. Without them sections are placed by linker heuristics.
     */
    .text : ALIGN(32)
    {
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
        KEEP(*(.init))
        KEEP(*(.fini))
    } > OC_RAM

    .ARM.exidx :
    {
        __exidx_start = .;
        *(.ARM.exidx* .gnu.linkonce.armexidx.*)
        __exidx_end = .;
    } > OC_RAM

    .preinit_array : { KEEP(*(.preinit_array*)) } > OC_RAM
    .init_array :
    {
        __init_array_start = .;
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        __init_array_end = .;
    } > OC_RAM
    .fini_array : { KEEP(*(.fini_array*)) } > OC_RAM

    .data : ALIGN(32)
    {
        *(.data .data.*)
        . = ALIGN(4);
    } > OC_RAM

    .bss (NOLOAD) : ALIGN(32)
    {
        _bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(32);
        _bss_end = .;
    } > OC_RAM

    . = ALIGN(8);
    end = .;

    .heap (NOLOAD) : ALIGN(8)
    {
        _heap_start = .;
        . += HEAP_SIZE;
        _heap_end = .;
    } > OC_RAM

    /*
     * Vector table is moved to ARM RAM by startup code.
     * Last word is the pointer to system calls, see knl_syscalls.h.
     */
    .vector_table (NOLOAD) :
    {
        _vector_table = .;
        . += VECTOR_TABLE_SIZE;
    } > ARM_RAM

    /* Grows down toward the vector table. */
    .stack (NOLOAD) :
    {
        . = ALIGN(8);
        _stack_low = .;
        . += STACK_SIZE;
        _stack = .;
    } > ARM_RAM
}
