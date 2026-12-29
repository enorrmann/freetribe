/*
 * Linker script for Freetribe.
 *
 * Program runs from external DDR.
 *
 * Hacktribe SysEx loader executes from on-chip RAM, initialises DDR,
 * copies the program to 0xC0000000 and branches to it.
 */

OUTPUT_FORMAT("elf32-littlearm", "elf32-littlearm", "elf32-littlearm")
OUTPUT_ARCH(arm)
ENTRY(start)

HEAP_SIZE = 0x200000;
STACK_SIZE = 0x200000;
VECTOR_TABLE_SIZE = 0x80;

MEMORY
{
    OC_RAM (rwx)    : ORIGIN = 0x80000000, LENGTH = 0x20000
    EXT_RAM (rwx)   : ORIGIN = 0xC0000000, LENGTH = 0x4000000
    ARM_RAM (rwx)   : ORIGIN = 0xFFFF0000, LENGTH = 0x2000
}

SECTIONS
{
    .rsthand :
    {
        *init.S.o(.text .text.*)
    } > EXT_RAM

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
    } > EXT_RAM

    .ARM.exidx :
    {
        __exidx_start = .;
        *(.ARM.exidx* .gnu.linkonce.armexidx.*)
        __exidx_end = .;
    } > EXT_RAM

    .preinit_array : { KEEP(*(.preinit_array*)) } > EXT_RAM
    .init_array :
    {
        __init_array_start = .;
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        __init_array_end = .;
    } > EXT_RAM
    .fini_array : { KEEP(*(.fini_array*)) } > EXT_RAM

    .data : ALIGN(32)
    {
        *(.data .data.*)
        . = ALIGN(4);
    } > EXT_RAM

    .bss (NOLOAD) : ALIGN(32)
    {
        _bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(32);
        _bss_end = .;
    } > EXT_RAM

    . = ALIGN(8);
    end = .;

    .heap (NOLOAD) : ALIGN(32)
    {
        _heap_start = .;
        . += HEAP_SIZE;
        _heap_end = .;
    } > EXT_RAM

    .stack (NOLOAD) : ALIGN(32)
    {
        _stack_low = .;
        . += STACK_SIZE;
        _stack = .;
    } > EXT_RAM

    /*
     * Vector table is moved to ARM RAM by startup code.
     * Last word is the pointer to system calls, see knl_syscalls.h.
     */
    .vector_table (NOLOAD) :
    {
        _vector_table = .;
        . += VECTOR_TABLE_SIZE;
    } > ARM_RAM
}
