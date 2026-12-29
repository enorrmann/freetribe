/*----------------------------------------------------------------------

                     This file is part of Freetribe

                https://github.com/bangcorrupt/freetribe

                                License

                   GNU AFFERO GENERAL PUBLIC LICENSE
                      Version 3, 19 November 2007

                           AGPL-3.0-or-later

 Freetribe is free software: you can redistribute it and/or modify it
under the terms of the GNU Affero General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
                  (at your option) any later version.

     Freetribe is distributed in the hope that it will be useful,
      but WITHOUT ANY WARRANTY; without even the implied warranty
        of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
          See the GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
 along with this program. If not, see <https://www.gnu.org/licenses/>.

                       Copyright bangcorrupt 2023

----------------------------------------------------------------------*/

/**
 * @file    ft_arm.h
 *
 * @brief   Intrinsics for ARM926EJ-S (ARMv5TE).
 *
 * GCC has no intrinsics for the v5TE DSP extension when targeting this
 * core, and never emits the saturating instructions from plain C.
 *
 * Everything here is a single instruction (or a short fixed sequence)
 * and requires ARM state, which is how the whole firmware is built.
 */

#ifndef FT_ARM_H
#define FT_ARM_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stddef.h>
#include <stdint.h>

/*----- Macros -------------------------------------------------------*/

#define ARM_INLINE static inline __attribute__((always_inline))

#define ARM_CACHE_LINE 32

#define ARM_CPSR_I 0x80
#define ARM_CPSR_F 0x40

// CP15 c1 control register.
#define ARM_CR_MMU (1 << 0)
#define ARM_CR_DCACHE (1 << 2)
#define ARM_CR_ICACHE (1 << 12)
#define ARM_CR_HIVECS (1 << 13)
#define ARM_CR_ROUND_ROBIN (1 << 14)

/*----- Extern function implementations ------------------------------*/

/* ---- Saturating arithmetic ---- */

/// Saturated a + b.
ARM_INLINE int32_t arm_qadd(int32_t a, int32_t b) {
    int32_t r;
    asm("qadd %0, %1, %2" : "=r"(r) : "r"(a), "r"(b) : "cc");
    return r;
}

/// Saturated a - b.
ARM_INLINE int32_t arm_qsub(int32_t a, int32_t b) {
    int32_t r;
    asm("qsub %0, %1, %2" : "=r"(r) : "r"(a), "r"(b) : "cc");
    return r;
}

/// Saturated a + sat(2 * b).
ARM_INLINE int32_t arm_qdadd(int32_t a, int32_t b) {
    int32_t r;
    asm("qdadd %0, %1, %2" : "=r"(r) : "r"(a), "r"(b) : "cc");
    return r;
}

/* ---- 16 bit multiply, single cycle issue ---- */

/// a[15:0] * b[15:0].
ARM_INLINE int32_t arm_smulbb(int32_t a, int32_t b) {
    int32_t r;
    asm("smulbb %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
}

/// a[31:16] * b[31:16].
ARM_INLINE int32_t arm_smultt(int32_t a, int32_t b) {
    int32_t r;
    asm("smultt %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
}

/// acc + a[15:0] * b[15:0].
ARM_INLINE int32_t arm_smlabb(int32_t acc, int32_t a, int32_t b) {
    int32_t r;
    asm("smlabb %0, %1, %2, %3" : "=r"(r) : "r"(a), "r"(b), "r"(acc) : "cc");
    return r;
}

/// (a * b[15:0]) >> 16.
ARM_INLINE int32_t arm_smulwb(int32_t a, int32_t b) {
    int32_t r;
    asm("smulwb %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
}

/// acc + ((a * b[15:0]) >> 16).
ARM_INLINE int32_t arm_smlawb(int32_t acc, int32_t a, int32_t b) {
    int32_t r;
    asm("smlawb %0, %1, %2, %3" : "=r"(r) : "r"(a), "r"(b), "r"(acc) : "cc");
    return r;
}

/* ---- Fractional, same formats as the DSP ---- */

/// 1.31 * 1.31 -> 1.31, saturated.
ARM_INLINE int32_t arm_mul_q31(int32_t a, int32_t b) {
    uint32_t lo;
    int32_t hi;
    asm("smull %0, %1, %2, %3" : "=&r"(lo), "=&r"(hi) : "r"(a), "r"(b));
    (void)lo;
    // Doubling with saturation only loses the last bit.
    return arm_qadd(hi, hi);
}

/// 16.16 * 16.16 -> 16.16, truncated. Does not saturate.
ARM_INLINE int32_t arm_mul_q16(int32_t a, int32_t b) {
    uint32_t lo;
    int32_t hi;
    asm("smull %0, %1, %2, %3" : "=&r"(lo), "=&r"(hi) : "r"(a), "r"(b));
    return (int32_t)((lo >> 16) | ((uint32_t)hi << 16));
}

/// Leading zeros, 32 if x is 0.
ARM_INLINE uint32_t arm_clz(uint32_t x) {
    uint32_t r;
    asm("clz %0, %1" : "=r"(r) : "r"(x));
    return r;
}

/* ---- Interrupts ---- */

/// Mask IRQ and return previous CPSR.
ARM_INLINE uint32_t arm_irq_save(void) {
    uint32_t cpsr;
    uint32_t tmp;
    asm volatile("mrs %0, cpsr\n\t"
                 "orr %1, %0, #0x80\n\t"
                 "msr cpsr_c, %1"
                 : "=r"(cpsr), "=&r"(tmp)
                 :
                 : "memory", "cc");
    return cpsr;
}

/// Restore IRQ mask from value returned by `arm_irq_save`.
ARM_INLINE void arm_irq_restore(uint32_t cpsr) {
    asm volatile("msr cpsr_c, %0" : : "r"(cpsr) : "memory", "cc");
}

/* ---- Memory system ---- */

/// Drain write buffer.
ARM_INLINE void arm_dwb(void) {
    asm volatile("mcr p15, 0, %0, c7, c10, 4" : : "r"(0) : "memory");
}

/// Drain write buffer and stop the core clock until an interrupt.
ARM_INLINE void arm_wfi(void) {
    asm volatile("mcr p15, 0, %0, c7, c0, 4" : : "r"(0) : "memory");
}

/// Write dirty lines back to memory and drop them, use before DMA.
ARM_INLINE void arm_dcache_clean_inv(const void *address, size_t length) {

    uintptr_t p = (uintptr_t)address & ~(uintptr_t)(ARM_CACHE_LINE - 1);
    uintptr_t end = (uintptr_t)address + length;

    for (; p < end; p += ARM_CACHE_LINE) {
        asm volatile("mcr p15, 0, %0, c7, c14, 1" : : "r"(p) : "memory");
    }
    arm_dwb();
}

/// Write dirty lines back to memory and keep them, use before DMA reads.
ARM_INLINE void arm_dcache_clean(const void *address, size_t length) {

    uintptr_t p = (uintptr_t)address & ~(uintptr_t)(ARM_CACHE_LINE - 1);
    uintptr_t end = (uintptr_t)address + length;

    for (; p < end; p += ARM_CACHE_LINE) {
        asm volatile("mcr p15, 0, %0, c7, c10, 1" : : "r"(p) : "memory");
    }
    arm_dwb();
}

/// Drop lines without writing them back. Address and length must be aligned
/// to cache lines, or changes to neighbouring variables are lost.
ARM_INLINE void arm_dcache_inv(const void *address, size_t length) {

    uintptr_t p = (uintptr_t)address;
    uintptr_t end = p + length;

    for (; p < end; p += ARM_CACHE_LINE) {
        asm volatile("mcr p15, 0, %0, c7, c6, 1" : : "r"(p) : "memory");
    }
}

/* ---- CP15 identification ---- */

ARM_INLINE uint32_t arm_cp15_main_id(void) {
    uint32_t r;
    asm volatile("mrc p15, 0, %0, c0, c0, 0" : "=r"(r));
    return r;
}

ARM_INLINE uint32_t arm_cp15_cache_type(void) {
    uint32_t r;
    asm volatile("mrc p15, 0, %0, c0, c0, 1" : "=r"(r));
    return r;
}

ARM_INLINE uint32_t arm_cp15_control(void) {
    uint32_t r;
    asm volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(r));
    return r;
}

/// Translation table base.
ARM_INLINE uint32_t arm_cp15_ttb(void) {
    uint32_t r;
    asm volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(r));
    return r & 0xffffc000;
}

/* ---- Block operations ---- */

/**
 * @brief   Copy whole 32 byte blocks using load/store multiple.
 *
 * The library `memcpy` in newlib-nano moves a single byte at a time.
 *
 * @param[out]  dest    Word aligned destination.
 * @param[in]   src     Word aligned source.
 * @param[in]   blocks  Number of 32 byte blocks, not zero.
 */
ARM_INLINE void arm_copy_blocks(void *dest, const void *src, uint32_t blocks) {
    asm volatile("1:\n\t"
                 "ldmia %1!, {r3-r6}\n\t"
                 "stmia %0!, {r3-r6}\n\t"
                 "ldmia %1!, {r3-r6}\n\t"
                 "subs %2, %2, #1\n\t"
                 "stmia %0!, {r3-r6}\n\t"
                 "bne 1b"
                 : "+r"(dest), "+r"(src), "+r"(blocks)
                 :
                 : "r3", "r4", "r5", "r6", "cc", "memory");
}

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
