/*
 * Bare-metal AArch64 startup for K26 QSPI Flasher (Cortex-A53 #0)
 *
 * Follows the ARMv8 Architecture Reference Manual cache-disable sequence:
 * 1. Mask all interrupts (DAIF).
 * 2. Clean & invalidate D-cache (flush any dirty FSBL lines).
 * 3. Disable MMU (M), D-cache (C), and I-cache (I) in SCTLR_ELx.
 * 4. Clean & invalidate D-cache again (remove any speculative allocations) + IC IALLU.
 */
.section .text.boot, "ax"
.global _start
.extern main
.extern __bss_start
.extern __bss_end
.extern __stack_top

_start:
    /* Mask all interrupts (D, A, I, F) */
    msr     daifset, #0xf
    isb

    /* Flush any dirty lines left by previous bootloader before disabling MMU/C */
    bl      dcache_clean_inv_all

    /* Detect current exception level and disable MMU (bit 0), D-cache (bit 2), I-cache (bit 12) */
    mrs     x0, CurrentEL
    lsr     x0, x0, #2
    and     x0, x0, #3
    cmp     x0, #3
    b.eq    .L_el3
    cmp     x0, #2
    b.eq    .L_el2

.L_el1:
    mrs     x1, sctlr_el1
    bic     x1, x1, #(1 << 0)      /* M: MMU off */
    bic     x1, x1, #(1 << 2)      /* C: D-cache off */
    bic     x1, x1, #(1 << 12)     /* I: I-cache off */
    msr     sctlr_el1, x1
    b       .L_cache_off

.L_el2:
    mrs     x1, sctlr_el2
    bic     x1, x1, #(1 << 0)
    bic     x1, x1, #(1 << 2)
    bic     x1, x1, #(1 << 12)
    msr     sctlr_el2, x1
    b       .L_cache_off

.L_el3:
    mrs     x1, sctlr_el3
    bic     x1, x1, #(1 << 0)
    bic     x1, x1, #(1 << 2)
    bic     x1, x1, #(1 << 12)
    msr     sctlr_el3, x1

.L_cache_off:
    dsb     sy
    isb

    /* Second pass after C=0 ensures no speculative cache lines remain */
    bl      dcache_clean_inv_all
    ic      iallu
    dsb     sy
    isb

    /* Set stack pointer */
    ldr     x0, =__stack_top
    mov     sp, x0

    /* Clear BSS */
    ldr     x0, =__bss_start
    ldr     x1, =__bss_end
.L_bss_loop:
    cmp     x0, x1
    b.hs    .L_bss_done
    str     xzr, [x0], #8
    b       .L_bss_loop

.L_bss_done:
    bl      main

.L_hang:
    wfe
    b       .L_hang

/*
 * Standard ARMv8 clean & invalidate entire D-cache by set/way (L1 + L2)
 */
dcache_clean_inv_all:
    dsb     sy
    mrs     x0, clidr_el1
    and     x3, x0, #0x07000000
    lsr     x3, x3, #23            /* x3 = LoC * 2 */
    cbz     x3, .L_dcache_fin
    mov     x10, #0                /* x10 = level * 2 */

.L_level_loop:
    add     x2, x10, x10, lsr #1
    lsr     x1, x0, x2
    and     x1, x1, #7
    cmp     x1, #2
    b.lt    .L_skip_level

    msr     csselr_el1, x10
    isb
    mrs     x1, ccsidr_el1
    and     x2, x1, #7
    add     x2, x2, #4             /* x2 = line size log2 */
    mov     x4, #0x3ff
    and     x4, x4, x1, lsr #3     /* x4 = max way */
    clz     w5, w4                 /* w5 = bit pos of way */
    mov     x7, #0x7fff
    and     x7, x7, x1, lsr #13    /* x7 = max set */

.L_set_loop:
    mov     x9, x4
.L_way_loop:
    lsl     x6, x9, x5
    orr     x11, x10, x6
    lsl     x6, x7, x2
    orr     x11, x11, x6
    dc      cisw, x11
    subs    x9, x9, #1
    b.ge    .L_way_loop
    subs    x7, x7, #1
    b.ge    .L_set_loop

.L_skip_level:
    add     x10, x10, #2
    cmp     x3, x10
    b.gt    .L_level_loop

.L_dcache_fin:
    mov     x10, #0
    msr     csselr_el1, x10
    dsb     sy
    isb
    ret
