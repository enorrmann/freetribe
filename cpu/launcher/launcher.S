@----------------------------------------------------------------------
@
@                     This file is part of Freetribe
@
@                https://github.com/bangcorrupt/freetribe
@
@                                License
@
@                   GNU AFFERO GENERAL PUBLIC LICENSE
@                      Version 3, 19 November 2007
@
@                           AGPL-3.0-or-later
@
@  Freetribe is free software: you can redistribute it and/or modify it
@ under the terms of the GNU Affero General Public License as published by
@    the Free Software Foundation, either version 3 of the License, or
@                   (at your option) any later version.
@
@     Freetribe is distributed in the hope that it will be useful,
@      but WITHOUT ANY WARRANTY; without even the implied warranty
@        of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
@          See the GNU General Public License for more details.
@
@   You should have received a copy of the GNU General Public License
@ along with this program. If not, see <https://www.gnu.org/licenses/>.
@
@                       Copyright bangcorrupt 2023
@
@----------------------------------------------------------------------

@
@ Replaces a running hacktribe with the program that follows this code.
@
@ Stored in a part of the firmware which hacktribe does not use, and called by
@ its SysEx command 0x57. Nothing here runs when the device starts.
@
@ Until the program is known to be complete nothing is changed, and it returns
@ to hacktribe if it is not. After that there is no return, but turning the
@ device off is enough to go back.
@
@ Also used by our launcher to start a program of the card, see
@ cpu/src/apps/launcher. It works at any address, after those of the program.
@
@ Leaves the hardware as the SysEx loader of hacktribe does, which is what our
@ startup code expects: MMU and caches on, vectors in ARM RAM, page table at
@ 0x80004000 and peripherals with clock.
@

        .set  I_F_BITS, 0xC0

        .set  AINTC, 0xFFFEE000
        .set  SYSCFG0, 0x01C14000
        .set  PSC0, 0x01C10000
        .set  PSC1, 0x01E27000
        .set  EDMA0, 0x01C00000
        .set  EDMA1, 0x01E30000
        .set  USB0, 0x01E00000

        .set  PAGE_TABLE, 0x80004000
        .set  SECTION_UNCACHED, 0xC12
        .set  SECTION_CACHED, 0xC1E

        .set  CONTROL_MMU, 1 << 0
        .set  CONTROL_DCACHE, 1 << 2
        .set  CONTROL_ICACHE, 1 << 12
        .set  CONTROL_HIGH_VECTORS, 1 << 13

        @ Limit of each wait, in turns of its loop.
        .set  TIMEOUT, 0x100000

        .text
        .code 32
        .global start

start:
        B     launch

@ Written by tools/package.py.
header:
        .ascii "FTL1"
size:   .word 0                         @ Bytes of the program, multiple of 32
crc:    .word 0                         @ CRC-32 of the program
dest:   .word 0xC0000000

launch:
        STMFD sp!, {r0-r12, lr}

@
@ Same CRC-32 as zlib, one bit at a time.
@
        ADR   r8, program
        LDR   r9, size
        CMP   r9, #0
        BEQ   refuse

        MOV   r0, r8
        ADD   r1, r8, r9
        MVN   r2, #0
        LDR   r3, =0xEDB88320
crc_byte:
        LDRB  r4, [r0], #1
        EOR   r2, r2, r4
        MOV   r5, #8
crc_bit:
        MOVS  r2, r2, LSR #1
        EORCS r2, r2, r3
        SUBS  r5, r5, #1
        BNE   crc_bit
        CMP   r0, r1
        BNE   crc_byte

        MVN   r2, r2
        LDR   r3, crc
        CMP   r2, r3
        BEQ   replace

refuse:
        LDMFD sp!, {r0-r12, pc}

@
@ No return, and no stack, from here on.
@
replace:
        LDR   r10, dest

        MRS   r0, cpsr
        ORR   r0, r0, #I_F_BITS
        MSR   cpsr_c, r0

@ Everything that hacktribe wrote goes to memory before caches are off.
clean:
        MRC   p15, 0, r15, c7, c14, 3   @ test, clean and invalidate, sets flags
        BNE   clean
        MOV   r0, #0
        MCR   p15, 0, r0, c7, c10, 4    @ drain write buffer

@ This code has the same address with and without MMU.
        MRC   p15, 0, r0, c1, c0, 0
        BIC   r0, r0, #CONTROL_ICACHE
        BIC   r0, r0, #(CONTROL_MMU | CONTROL_DCACHE)
        MCR   p15, 0, r0, c1, c0, 0
        NOP
        NOP
        MOV   r0, #0
        MCR   p15, 0, r0, c7, c7, 0     @ invalidate both caches
        MCR   p15, 0, r0, c8, c7, 0     @ invalidate TLB

@
@ Nothing else may interrupt, or write to memory.
@
        LDR   r0, =AINTC
        MOV   r1, #0
        MVN   r2, #0
        STR   r1, [r0, #0x10]           @ GER
        ADD   r3, r0, #0x380            @ ECR
        STR   r2, [r3], #4
        STR   r2, [r3], #4
        STR   r2, [r3], #4
        STR   r2, [r3], #4

        LDR   r0, =SYSCFG0              @ unlock its registers
        LDR   r1, =0x83E70B13
        STR   r1, [r0, #0x38]
        LDR   r1, =0x95A4F1E0
        STR   r1, [r0, #0x3C]

        LDR   r0, =PSC0
        ADR   r1, modules0
        BL    enable_modules
        LDR   r0, =PSC1
        ADR   r1, modules1
        BL    enable_modules

        LDR   r0, =EDMA0
        BL    stop_edma
        LDR   r0, =EDMA1
        BL    stop_edma

        LDR   r0, =USB0
        MOV   r1, #1
        STR   r1, [r0, #4]              @ CTRLR, resets it with its DMA
        LDR   r2, =TIMEOUT
usb_wait:
        LDR   r1, [r0, #4]
        TST   r1, #1
        SUBNES r2, r2, #1
        BNE   usb_wait

@
@ Program goes to its place. Ends long before the address of this code,
@ tools/package.py makes sure of it.
@
        MOV   r0, r8
        MOV   r1, r10
        ADD   r2, r8, r9
copy:
        LDMIA r0!, {r3-r6}
        STMIA r1!, {r3-r6}
        LDMIA r0!, {r3-r6}
        STMIA r1!, {r3-r6}
        CMP   r0, r2
        BLO   copy

@
@ Sections of 1 MB, with virtual addresses equal to the physical ones. 63 MB
@ of DDR and on-chip RAM with cache, same as the loader.
@
        LDR   r0, =PAGE_TABLE
        MOV   r1, #0
        LDR   r2, =SECTION_UNCACHED
        LDR   r3, =SECTION_CACHED
map:
        SUB   r4, r1, #0xC00
        CMP   r1, #0x800
        CMPNE r4, #62
        ORRLS r5, r3, r1, LSL #20
        ORRHI r5, r2, r1, LSL #20
        STR   r5, [r0, r1, LSL #2]
        ADD   r1, r1, #1
        CMP   r1, #0x1000
        BNE   map

        MOV   r1, #0
        MCR   p15, 0, r1, c7, c10, 4    @ drain write buffer
        MCR   p15, 0, r0, c2, c0, 0     @ translation table
        MOV   r2, #3
        MCR   p15, 0, r2, c3, c0, 0     @ domain 0 without restrictions
        MCR   p15, 0, r1, c7, c7, 0     @ invalidate both caches
        MCR   p15, 0, r1, c8, c7, 0     @ invalidate TLB

        MRC   p15, 0, r0, c1, c0, 0
        ORR   r0, r0, #(CONTROL_MMU | CONTROL_DCACHE)
        ORR   r0, r0, #(CONTROL_ICACHE | CONTROL_HIGH_VECTORS)
        MCR   p15, 0, r0, c1, c0, 0
        NOP
        NOP

        BX    r10

@
@ r0: base of the controller. r1: list of modules, ends with 0xFF.
@
enable_modules:
        LDRB  r2, [r1], #1
        CMP   r2, #0xFF
        BXEQ  lr

        ADD   r3, r0, r2, LSL #2
        LDR   r4, [r3, #0xA00]          @ MDCTL
        BIC   r4, r4, #0x1F
        ORR   r4, r4, #3
        STR   r4, [r3, #0xA00]
        MOV   r4, #1
        STR   r4, [r0, #0x120]          @ PTCMD

        LDR   r5, =TIMEOUT
module_wait:
        LDR   r4, [r0, #0x128]          @ PTSTAT
        TST   r4, #1
        SUBNES r5, r5, #1
        BNE   module_wait
        B     enable_modules

@
@ r0: base of the controller. Ends transfers in progress, starts no more.
@
stop_edma:
        ADD   r1, r0, #0x1000
        MVN   r2, #0
        STR   r2, [r1, #0x28]           @ EECR
        STR   r2, [r1, #0x58]           @ IECR
        STR   r2, [r1, #0x88]           @ QEECR

        LDR   r3, =TIMEOUT
edma_wait:
        LDR   r2, [r0, #0x640]          @ CCSTAT
        TST   r2, #0x10                 @ ACTV
        SUBNES r3, r3, #1
        BNE   edma_wait
        BX    lr

@ Those that our kernel uses. All were on already, except perhaps USB.
modules0:
        .byte 0, 1, 2, 3, 4, 5, 9, 0xFF @ EDMA, EMIFA, SPI0, MMCSD0, UART0
modules1:
        .byte 0, 1, 3, 7, 10, 12, 21, 0xFF @ EDMA, USB0, GPIO, McASP0, SPI1, UART1

        .align 2
        .ltorg

        .balign 32
program:

@ End of the file
        .end
