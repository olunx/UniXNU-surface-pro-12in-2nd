// SPDX-License-Identifier: MIT
//
// Entry of a secondary core on the Surface Pro 12-inch 2nd Edition. PSCI CPU_ON starts the core at EL2 on this firmware,
// with the MMU off, at the address given to the call and with the call's context id in x0. This code gives EL2 the same
// state that tools/patch-darwinboot-el2.py gives it on the boot core, then returns to EL1 at the address in x0, which is
// the kernel's physical reset vector. A core that is already at EL1 goes there directly.
//
// It is position independent and uses x0, x4 and x5 only. tools/gen-surface-el2-entry.py assembles it and writes the words
// into patches/armcpu/surface-el2-secondary.patch; the kernel runs those words from the physical address of the array.
    .text
    .globl surface_el2_entry
surface_el2_entry:
    msr     daifset, #15
    mrs     x4, CurrentEL
    cmp     x4, #8
    b.ne    9f

    // RW, API, APK and ATA, as on the boot core (the third Surface boot trapped on a pointer authentication key under RW alone).
    movz    x4, #0x8000, lsl #16
    movk    x4, #0x0300, lsl #32
    movk    x4, #0x0100, lsl #48
    msr     hcr_el2, x4
    isb
    msr     hstr_el2, xzr
    msr     cntvoff_el2, xzr
    msr     vttbr_el2, xzr
    mrs     x5, hcr_el2             // kept: bit 34 (E2H) decides the register layouts below
    tbnz    x5, #34, 1f
    mrs     x4, cnthctl_el2
    orr     x4, x4, #3
    msr     cnthctl_el2, x4
    mov     x4, #0x33ff
    msr     cptr_el2, x4
    b       2f
1:
    // E2H reads back set: CNTHCTL_EL2 and CPTR_EL2 have their EL1-style layout.
    mrs     x4, cnthctl_el2
    orr     x4, x4, #0xc00
    msr     cnthctl_el2, x4
    mov     x4, #0x300000
    msr     cptr_el2, x4
2:
    // No debug or PMU traps to EL2, all counters to EL1.
    mrs     x4, id_aa64dfr0_el1
    ubfx    x4, x4, #8, #4
    cbz     x4, 3f
    cmp     x4, #0xf
    b.eq    3f
    mrs     x4, pmcr_el0
    ubfx    x4, x4, #11, #5
    b       4f
3:
    mov     x4, #0
4:
    msr     mdcr_el2, x4
    isb
    mrs     x4, midr_el1
    msr     vpidr_el2, x4
    mrs     x4, mpidr_el1
    msr     vmpidr_el2, x4

    // Fine-grained traps, when the core has them: these registers are not reset to a known value on a core that was
    // just powered on. Nothing is trapped: the positive bits are zero and the negative ("n") bits, 63..52 and 50, are one.
    mrs     x4, id_aa64mmfr0_el1
    ubfx    x4, x4, #56, #4
    cbz     x4, 5f
    movz    x4, #0xfff4, lsl #48
    msr     s3_4_c1_c1_4, x4        // HFGRTR_EL2
    msr     s3_4_c1_c1_5, x4        // HFGWTR_EL2
    msr     s3_4_c1_c1_6, xzr       // HFGITR_EL2
    msr     s3_4_c3_c1_4, xzr       // HDFGRTR_EL2
    msr     s3_4_c3_c1_5, xzr       // HDFGWTR_EL2
5:
    // GIC system registers for EL1, no virtual interface, and Group 1 off until the CPU driver turns it on.
    mrs     x4, id_aa64pfr0_el1
    ubfx    x4, x4, #24, #4
    cbz     x4, 6f
    mrs     x4, s3_4_c12_c9_5       // ICC_SRE_EL2
    orr     x4, x4, #0xf
    msr     s3_4_c12_c9_5, x4
    isb
    msr     s3_4_c12_c11_0, xzr     // ICH_HCR_EL2
    msr     s3_0_c12_c12_7, xzr     // ICC_IGRPEN1_EL1
    isb
6:
    msr     cnthp_ctl_el2, xzr
    msr     cntp_ctl_el0, xzr
    msr     cntv_ctl_el0, xzr
    // EL1 starts with its MMU and caches off: SCTLR_EL1 is not reset to a known value either. RES1 bits only.
    movz    x4, #0x0800
    movk    x4, #0x30d0, lsl #16
    tbnz    x5, #34, 7f
    msr     sctlr_el1, x4
    b       8f
7:
    // With E2H set, the name SCTLR_EL1 reaches SCTLR_EL2 from here; EL1's own register is SCTLR_EL12.
    msr     s3_5_c1_c0_0, x4
8:
    isb
    msr     elr_el2, x0
    mov     x4, #0x3c5              // EL1h, D, A, I and F masked
    msr     spsr_el2, x4
    eret
9:
    br      x0
