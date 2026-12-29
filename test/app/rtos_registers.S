@ uint32_t rtos_registers(uint32_t seed, uint32_t loops)
@
@ Each register has its own value while others tasks run. 0 if none changed.

        .global rtos_registers
        .type rtos_registers, %function
        .text
        .code 32
rtos_registers:
        STMFD   sp!, {r4-r11, lr}
        SUB     sp, sp, #12
        STR     r0, [sp]
        STR     r1, [sp, #4]
        .irp    r, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14
        ADD     r\r, r0, #\r
        .endr
1:
        TST     r0, #1
        MSRNE   cpsr_f, #0x90000000     @ N, V.
        MSREQ   cpsr_f, #0x60000000     @ Z, C.
        BVS     2f
        .rept   24
        NOP
        .endr
        BNE     9f
        BCC     9f
        BMI     9f
        BVS     9f
        B       3f
2:
        .rept   24
        NOP
        .endr
        BEQ     9f
        BCS     9f
        BPL     9f
        BVC     9f
3:
        .irp    r, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14
        SUB     r\r, r\r, #\r
        CMP     r\r, r0
        BNE     9f
        ADD     r\r, r\r, #\r
        .endr
        LDR     r1, [sp]
        CMP     r1, r0
        BNE     9f
        LDR     r1, [sp, #4]
        SUBS    r1, r1, #1
        STR     r1, [sp, #4]
        ADD     r1, r0, #1
        BNE     1b
        MOV     r0, #0
        B       8f
9:
        MOV     r0, #1
8:
        ADD     sp, sp, #12
        LDMFD   sp!, {r4-r11, pc}
        .end
