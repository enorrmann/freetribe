@-----------------------------------------------------------------------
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
@-----------------------------------------------------------------------
@
@ rtos_port.S - Change from one task to another.
@
@ Tasks run in system mode. What is saved is at the top of their stack, and the
@ first word tells which of these two it is:
@
@   0       Task called a function which waits. That function can change r0-r3
@           and r12, so only the others are saved: r4-r11, return address.
@
@   CPSR    Task was interrupted. Everything is saved: r0-r14, address.
@
@-----------------------------------------------------------------------

        .equ MODE_SYS_NO_IRQ, 0x9F
        .equ MODE_IRQ_NO_IRQ, 0x92

        .global rtos_context_switch
        .global rtos_irq_switch
        .global rtos_restore

        .code 32

@
@ void rtos_context_switch(t_task *from, t_task *to)
@
@ From a task, with interrupts masked. Returns when `from` runs again.
@
        .section .text.rtos_context_switch, "ax", %progbits
        .type rtos_context_switch, %function
rtos_context_switch:
        STMFD    sp!, {r4-r11, lr}
        MOV      r2, #0
        STR      r2, [sp, #-4]!
        STR      sp, [r0]

@ Continue with the task in r1. System mode, interrupts masked.
rtos_restore:
        LDR      r0, [r1]
        LDR      r2, [r0], #4
        CMP      r2, #0
        MOVEQ    sp, r0
        LDMEQFD  sp!, {r4-r11, pc}

        MSR      cpsr_c, #MODE_IRQ_NO_IRQ
        MOV      lr, r0
        MSR      spsr_cxsf, r2
        LDMIA    lr, {r0-r14}^            @ Registers of the task.
        NOP                               @ Required after using ^.
        LDR      lr, [lr, #60]
        MOVS     pc, lr                   @ Also restores CPSR.

@
@ Jump here from IRQHandler after the ISR, instead of returning. IRQ stack has
@ r0-r3, r12 and the return address plus 4.
@
        .section .text.rtos_irq_switch, "ax", %progbits
        .type rtos_irq_switch, %function
rtos_irq_switch:
        LDR      r0, =g_rtos_switch
        MOV      r1, #0
        STR      r1, [r0]

        LDMFD    sp!, {r0-r3, r12, lr}
        SUB      lr, lr, #4

        @ Nothing else uses this stack now, memory below it is free.
        STR      lr, [sp, #-4]
        STR      r0, [sp, #-8]
        SUB      r0, sp, #12
        STMIA    r0, {sp}^                @ Stack pointer of the task.
        NOP
        LDR      lr, [sp, #-12]

        LDR      r0, [sp, #-4]
        STR      r0, [lr, #-4]!           @ Address where it was.
        LDR      r0, [sp, #-8]
        STMDB    lr, {r0-r14}^            @ Registers of the task.
        NOP
        SUB      lr, lr, #60
        MRS      r0, spsr
        STR      r0, [lr, #-4]!

        LDR      r0, =g_rtos_current
        LDR      r0, [r0]
        STR      lr, [r0]

        BL       rtos_select_irq          @ Returns the next one.

        MOV      r1, r0
        MSR      cpsr_c, #MODE_SYS_NO_IRQ
        B        rtos_restore

@
@ End of the file
@
        .end
