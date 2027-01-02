/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_crt_early.S - P4 RAM entry and non-nested machine trap frame.
 *
 * CPU0 zeroes .bss, parks the other cores outside the diagnostic and runs main
 * (CPU1 starts at tiku_p4_core1_entry).  Traps check the interrupted SP, save
 * the FPU and PIE state a context dirtied, then dispatch or fault per core.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "tiku_irq_arch.h"
#include "tiku_fault_arch.h"
#if defined(TIKU_BOARD_ESP32_P4X_FUNCTION_EV_BOARD)
    .option arch, +xespv
#define esp_ld_qacc_h_h_128_ip esp.ld.qacc.h.h.128.ip
#define esp_ld_qacc_h_l_128_ip esp.ld.qacc.h.l.128.ip
#define esp_ld_qacc_l_h_128_ip esp.ld.qacc.l.h.128.ip
#define esp_ld_qacc_l_l_128_ip esp.ld.qacc.l.l.128.ip
#define esp_ld_ua_state_ip esp.ld.ua.state.ip
#define esp_ld_xacc_ip esp.ld.xacc.ip
#define esp_movx_r_cfg esp.movx.r.cfg
#define esp_movx_r_fft_bit_width esp.movx.r.fft.bit.width
#define esp_movx_r_sar esp.movx.r.sar
#define esp_movx_r_sar_bytes esp.movx.r.sar.bytes
#define esp_movx_w_cfg esp.movx.w.cfg
#define esp_movx_w_fft_bit_width esp.movx.w.fft.bit.width
#define esp_movx_w_sar esp.movx.w.sar
#define esp_movx_w_sar_bytes esp.movx.w.sar.bytes
#define esp_st_qacc_h_h_128_ip esp.st.qacc.h.h.128.ip
#define esp_st_qacc_h_l_128_ip esp.st.qacc.h.l.128.ip
#define esp_st_qacc_l_h_128_ip esp.st.qacc.l.h.128.ip
#define esp_st_qacc_l_l_128_ip esp.st.qacc.l.l.128.ip
#define esp_st_u_xacc_ip esp.st.u.xacc.ip
#define esp_st_ua_state_ip esp.st.ua.state.ip
#define esp_vld_128_ip esp.vld.128.ip
#define esp_vst_128_ip esp.vst.128.ip
#else
#include "pie/tiku_pie.inc"
#endif

    /* Vector state off; the FPU on, its registers untouched, rounding to
     * nearest; the PIE on, its state initial.  Threads start the same way
     * (tiku_thread_arch_frame_init).  Uses t0 and a1. */
    .macro units_init
    li t0, 0x6600
    csrc mstatus, t0
    li t0, TIKU_P4_MSTATUS_FS_INITIAL
    csrs mstatus, t0
    csrw fcsr, zero
    /* The fcsr write marked the state dirty; back to initial. */
    li t0, TIKU_P4_MSTATUS_FS
    csrc mstatus, t0
    li t0, TIKU_P4_MSTATUS_FS_INITIAL
    csrs mstatus, t0
    li t0, 1
    csrw TIKU_P4_PIE_STATE_CSR, t0
    li a1, 0
    esp_movx_w_cfg a1
    csrw TIKU_P4_PIE_STATE_CSR, t0
#if TIKU_P4_HWLOOP_ENABLE
    csrw TIKU_P4_HWLOOP_STATE_CSR, t0
    csrw TIKU_P4_HWLOOP_COUNT0_CSR, zero
    csrw TIKU_P4_HWLOOP_COUNT1_CSR, zero
    csrw TIKU_P4_HWLOOP_STATE_CSR, t0
#endif
    .endm

    .section .text.entry,"ax",@progbits
    .global tiku_esp32p4_reset_handler
    .type tiku_esp32p4_reset_handler,@function
tiku_esp32p4_reset_handler:
    csrci mstatus, 8
    csrr t0, mhartid
    bnez t0, .Lpark
    .option push
    .option norelax
    la gp, __global_pointer$
    .option pop
#if defined(TIKU_P4_KERNEL_TEST) || defined(TIKU_P4_FIRMWARE)
    la sp, tiku_p4_isr_stack_end
#else
    la sp, __stack
#endif
    la t0, tiku_p4_trap_scratch
    sw zero, 16(t0)
    csrw mscratch, t0
    la t0, tiku_esp32p4_diagnostic_trap
    ori t0, t0, 3
    csrw mtvec, t0
    la t0, __bss_start
    la t1, __bss_end
1:
    bgeu t0, t1, 2f
    sw zero, 0(t0)
    addi t0, t0, 4
    j 1b
2:
#if defined(TIKU_CPU_CORES) && TIKU_CPU_CORES > 1
    /* The scratch area is in .bss: its stack tops follow the zeroing. */
    la t0, tiku_p4_trap_scratch
    la t1, tiku_p4_isr_stack_end
    sw t1, 20(t0)
    la t1, tiku_p4_fault_stack_end
    sw t1, 24(t0)
#endif
    units_init
#if defined(TIKU_P4_KERNEL_TEST) || defined(TIKU_P4_FIRMWARE)
    call tiku_esp32p4_boot_park_cores
    call tiku_p4_cache_boot_init
    bnez a0, .Lpark
    la sp, __stack
#endif
    fence.i
#if defined(TIKU_MINIMAL)
    tail tiku_esp32p4_diagnostic
#else
    tail main
#endif
.Lpark:
    wfi
    j .Lpark
    .size tiku_esp32p4_reset_handler, .-tiku_esp32p4_reset_handler

#if defined(TIKU_CPU_CORES) && TIKU_CPU_CORES > 1
    /* CPU1's entry, which tiku_cpu_core_start() hands the ROM: its own trap
     * scratch, trap and fault stacks, the same units as CPU0, then its idle
     * loop on its own stack. */
    .section .text.core1_entry,"ax",@progbits
    .global tiku_p4_core1_entry
    .type tiku_p4_core1_entry,@function
tiku_p4_core1_entry:
    csrci mstatus, 8
    .option push
    .option norelax
    la gp, __global_pointer$
    .option pop
    la t0, tiku_p4_trap_scratch1
    sw zero, 16(t0)
    la t1, tiku_p4_isr_stack1_end
    sw t1, 20(t0)
    la t1, tiku_p4_fault_stack1_end
    sw t1, 24(t0)
    csrw mscratch, t0
    la t0, tiku_esp32p4_diagnostic_trap
    ori t0, t0, 3
    csrw mtvec, t0
    units_init
    la sp, tiku_p4_core1_stack_end
    fence.i
    tail tiku_p4_core1_main
    .size tiku_p4_core1_entry, .-tiku_p4_core1_entry
#endif

    .section .text.trap,"ax",@progbits
    .balign 64
    .global tiku_esp32p4_diagnostic_trap
    .type tiku_esp32p4_diagnostic_trap,@function
tiku_esp32p4_diagnostic_trap:
    csrci mstatus, 8
    /* mscratch addresses saved t0/t1/t2/SP and phase: foreground, IRQ, fault;
     * with more than one core, then the core's trap and fault stack tops.
     * The interrupted stack is not writable until its range is checked.
     */
    csrrw t0, mscratch, t0
    sw t1, 4(t0)
    sw t2, 8(t0)
    sw sp, 12(t0)
    csrr t1, mscratch
    sw t1, 0(t0)
    csrw mscratch, t0
    lw t1, 16(t0)
    li t2, 2
    bgeu t1, t2, .Lpark
    /* Assembly may leave SP between 16-byte steps: the frame starts at the
     * step below, and the return puts the interrupted SP back. */
    andi sp, sp, -16
#if defined(TIKU_BOARD_ESP32_P4X_FUNCTION_EV_BOARD) && TIKU_THREADS_ENABLE
    /* A foreground worker may run on a stack leased from external RAM. */
    bnez t1, .Linternal_sp
#if defined(TIKU_CPU_CORES) && TIKU_CPU_CORES > 1
    la t1, tiku_p4_worker_sp_bounds
    csrr t2, mhartid
    slli t2, t2, 3
    add t1, t1, t2
    lw t2, 4(t1)
    beqz t2, .Lworker_sp_none
    bltu t2, sp, .Lworker_bad_sp
    lw t2, 0(t1)
    li t1, 0
    bltu sp, t2, .Lbad_sp
    j .Lsp_ok
.Lworker_bad_sp:
    li t1, 0
    j .Lbad_sp
.Lworker_sp_none:
    li t1, 0
#else
    la t2, tiku_p4_worker_sp_bounds
    lw t2, 4(t2)
    beqz t2, .Linternal_sp
    bltu t2, sp, .Lbad_sp
    la t2, tiku_p4_worker_sp_bounds
    lw t2, 0(t2)
    bltu sp, t2, .Lbad_sp
    j .Lsp_ok
#endif
.Linternal_sp:
#endif
    la t2, __bss_start
    addi t2, t2, TIKU_P4_FRAME_SIZE
    bltu sp, t2, .Lbad_sp
    la t2, __bss_end
    bgeu t2, sp, .Lsp_ok
    la t2, __stack_bottom
    addi t2, t2, TIKU_P4_FRAME_SIZE
    bltu sp, t2, .Lbad_sp
    la t2, __stack
    bltu t2, sp, .Lbad_sp
.Lsp_ok:
    csrr t2, mcause
    bgez t2, .Lexception
    bnez t1, .Lexception
    li t1, 1
    sw t1, 16(t0)
    addi sp, sp, -TIKU_P4_FRAME_SIZE
    sw zero, 0(sp)
    .irp reg,1,3,4,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    sw x\reg, (4*\reg)(sp)
    .endr
    lw t1, 0(t0)
    sw t1, 20(sp)
    lw t1, 4(t0)
    sw t1, 24(sp)
    lw t1, 8(t0)
    sw t1, 28(sp)
    lw t1, 12(t0)
    sw t1, 8(sp)
    csrr t0, mepc
    sw t0, TIKU_P4_FRAME_PC(sp)
    csrr t0, mstatus
    sw t0, TIKU_P4_FRAME_STATUS(sp)
    csrr t0, mcause
    sw t0, TIKU_P4_FRAME_CAUSE(sp)
    /* A context that wrote the FPU (FS dirty) keeps its registers and
     * fcsr in the frame; one that never did skips the 33 stores. */
    sw zero, TIKU_P4_FRAME_FPU(sp)
    csrr t0, mstatus
    li t1, TIKU_P4_MSTATUS_FS
    and t0, t0, t1
    bne t0, t1, 4f
    .irp reg,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    fsw f\reg, (TIKU_P4_FRAME_F0+4*\reg)(sp)
    .endr
    csrr t0, fcsr
    sw t0, TIKU_P4_FRAME_FCSR(sp)
    li t0, 1
    sw t0, TIKU_P4_FRAME_FPU(sp)
4:
    /* The PIE's state CSR is kept for the write-back; a context that wrote
     * the vector unit (state dirty) keeps q0-q7, the accumulators, ua_state,
     * xacc, sar, sar_bytes and fft_bit_width in the frame too.  The 128-bit
     * stores need a base register from x8-x15 or x24-x31: t3, saved above. */
    sw zero, TIKU_P4_FRAME_PIE(sp)
    csrr t0, TIKU_P4_PIE_STATE_CSR
    /* CFG is caller-owned; context transfers and C handlers use aligned loads. */
    csrsi TIKU_P4_PIE_STATE_CSR, 1
    esp_movx_r_cfg a1
    sw a1, TIKU_P4_FRAME_PIE_CFG(sp)
    li a1, 0
    esp_movx_w_cfg a1
    csrw TIKU_P4_PIE_STATE_CSR, t0
#if TIKU_P4_HWLOOP_ENABLE
    /* Save the interrupted loops and give the ISR two empty loop slots. */
    csrrw t1, TIKU_P4_HWLOOP_STATE_CSR, zero
    sw t1, TIKU_P4_FRAME_HWLOOP_STATE(sp)
    csrwi TIKU_P4_HWLOOP_STATE_CSR, 2
    .set hwlp_offset, TIKU_P4_FRAME_HWLOOP_REGS
    .irp csr,0x7c6,0x7c7,0x7c8,0x7c9,0x7ca,0x7cb
    csrr t1, \csr
    sw t1, hwlp_offset(sp)
    .set hwlp_offset, hwlp_offset+4
    .endr
    csrwi TIKU_P4_HWLOOP_STATE_CSR, 1
    csrw TIKU_P4_HWLOOP_COUNT0_CSR, zero
    csrw TIKU_P4_HWLOOP_COUNT1_CSR, zero
    csrwi TIKU_P4_HWLOOP_STATE_CSR, 1
#endif
    sw t0, TIKU_P4_FRAME_PIE_STATE(sp)
    andi t0, t0, 3
    addi t0, t0, -3
    bnez t0, 7f
    addi t3, sp, TIKU_P4_FRAME_PIE_REGS
    esp_vst_128_ip q0, t3, 16
    esp_vst_128_ip q1, t3, 16
    esp_vst_128_ip q2, t3, 16
    esp_vst_128_ip q3, t3, 16
    esp_vst_128_ip q4, t3, 16
    esp_vst_128_ip q5, t3, 16
    esp_vst_128_ip q6, t3, 16
    esp_vst_128_ip q7, t3, 16
    esp_st_qacc_l_l_128_ip t3, 16
    esp_st_qacc_l_h_128_ip t3, 16
    esp_st_qacc_h_l_128_ip t3, 16
    esp_st_qacc_h_h_128_ip t3, 16
    esp_st_ua_state_ip t3, 16
    esp_st_u_xacc_ip t3, 0
    esp_movx_r_sar_bytes a1
    slli a2, a1, 4
    esp_movx_r_fft_bit_width a1
    or a2, a2, a1
    sb a2, 5(t3)
    esp_movx_r_sar a1
    sb a1, 6(t3)
    li t0, 1
    sw t0, TIKU_P4_FRAME_PIE(sp)
7:
    csrsi TIKU_P4_PIE_STATE_CSR, 1
    mv a0, sp
    .option push
    .option norelax
    la gp, __global_pointer$
#if defined(TIKU_CPU_CORES) && TIKU_CPU_CORES > 1
    csrr sp, mscratch
    lw sp, 20(sp)
#else
    la sp, tiku_p4_isr_stack_end
#endif
    .option pop
    call tiku_p4_trap_dispatch
    mv sp, a0
    /* The PIE registers come back for a context that had them saved; its
     * state CSR comes back for every context, so one that never wrote the
     * vector unit stays initial and the next entry skips the save. */
    csrsi TIKU_P4_PIE_STATE_CSR, 1
    li a1, 0
    esp_movx_w_cfg a1
    lw t0, TIKU_P4_FRAME_PIE(sp)
    beqz t0, 8f
    addi t3, sp, TIKU_P4_FRAME_PIE_REGS
    esp_vld_128_ip q0, t3, 16
    esp_vld_128_ip q1, t3, 16
    esp_vld_128_ip q2, t3, 16
    esp_vld_128_ip q3, t3, 16
    esp_vld_128_ip q4, t3, 16
    esp_vld_128_ip q5, t3, 16
    esp_vld_128_ip q6, t3, 16
    esp_vld_128_ip q7, t3, 16
    esp_ld_qacc_l_l_128_ip t3, 16
    esp_ld_qacc_l_h_128_ip t3, 16
    esp_ld_qacc_h_l_128_ip t3, 16
    esp_ld_qacc_h_h_128_ip t3, 16
    esp_ld_ua_state_ip t3, 16
    esp_ld_xacc_ip t3, 0
    lbu a1, 5(t3)
    esp_movx_w_fft_bit_width a1
    srli a1, a1, 4
    esp_movx_w_sar_bytes a1
    lbu a1, 6(t3)
    esp_movx_w_sar a1
8:
    lw a1, TIKU_P4_FRAME_PIE_CFG(sp)
    esp_movx_w_cfg a1
    lw t0, TIKU_P4_FRAME_PIE_STATE(sp)
    csrw TIKU_P4_PIE_STATE_CSR, t0
#if TIKU_P4_HWLOOP_ENABLE
    /* Restore both loop slots before restoring their enable/state CSR. */
    csrwi TIKU_P4_HWLOOP_STATE_CSR, 2
    .set hwlp_offset, TIKU_P4_FRAME_HWLOOP_REGS
    .irp csr,0x7c6,0x7c7,0x7c8,0x7c9,0x7ca,0x7cb
    lw t1, hwlp_offset(sp)
    csrw \csr, t1
    .set hwlp_offset, hwlp_offset+4
    .endr
    lw t1, TIKU_P4_FRAME_HWLOOP_STATE(sp)
    /* Enabled contexts with a remaining count resume in dirty state.
     * v1.x does not update the loop state consistently at loop completion. */
    andi t2, t1, 3
    beqz t2, .Lhwlp_state_restored
    lw t0, (TIKU_P4_FRAME_HWLOOP_REGS+8)(sp)
    lw t2, (TIKU_P4_FRAME_HWLOOP_REGS+20)(sp)
    or t2, t2, t0
    beqz t2, .Lhwlp_state_restored
    ori t1, t1, 3
.Lhwlp_state_restored:
    csrw TIKU_P4_HWLOOP_STATE_CSR, t1
#endif
    /* A context with no saved FPU state never set fcsr: the interrupt may
     * have, so it goes back to its reset value.  Either write marks the state
     * dirty; the mstatus restore below puts the context's own FS back. */
    lw t0, TIKU_P4_FRAME_FPU(sp)
    beqz t0, 5f
    lw t0, TIKU_P4_FRAME_FCSR(sp)
    csrw fcsr, t0
    .irp reg,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    flw f\reg, (TIKU_P4_FRAME_F0+4*\reg)(sp)
    .endr
    j 6f
5:
    csrw fcsr, zero
6:
    lw t0, TIKU_P4_FRAME_STATUS(sp)
    csrw mstatus, t0
    lw t0, TIKU_P4_FRAME_CAUSE(sp)
    csrw mcause, t0
    lw t0, TIKU_P4_FRAME_PC(sp)
    csrw mepc, t0
    csrr t0, mscratch
    sw zero, 16(t0)
    .irp reg,1,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    lw x\reg, (4*\reg)(sp)
    .endr
    lw sp, 8(sp)
    mret
.Lbad_sp:
    li a7, TIKU_P4_FAULT_BAD_SP
    j .Lfault
.Lexception:
    /* A store access fault (code 7) inside the durable span is an MPU
     * violation: latched in tiku_p4_mpu_latch (flags, count, address), the
     * store skipped by its length, the context resumed.  Only t0-t2 are
     * free here; the scratch area holds their values. */
    slli t2, t2, 20
    srli t2, t2, 20
    addi t2, t2, -7
    bnez t2, .Lcapture
    csrr t2, mtval
    la t1, tiku_p4_mpu_latch
    lw t0, 0(t1)
    bltu t2, t0, .Lcapture
    lw t0, 4(t1)
    bgeu t2, t0, .Lcapture
    sw t2, 16(t1)
    lw t0, 8(t1)
    ori t0, t0, 1
    sw t0, 8(t1)
    lw t0, 12(t1)
    addi t0, t0, 1
    sw t0, 12(t1)
    csrr t0, mepc
    lhu t2, 0(t0)
    andi t2, t2, 3
    addi t0, t0, 2
    li t1, 3
    bne t2, t1, .Lskipped
    addi t0, t0, 2
.Lskipped:
    csrw mepc, t0
    csrr t0, mscratch
    lw t1, 4(t0)
    lw t2, 8(t0)
    lw sp, 12(t0)
    lw t0, 0(t0)
    mret
.Lcapture:
    csrr t0, mscratch
    lw t1, 16(t0)
    li a7, 0
.Lfault:
    beqz t1, 3f
    ori a7, a7, TIKU_P4_FAULT_IN_IRQ
3:
    li t1, 2
    sw t1, 16(t0)
    csrr a0, mcause
    csrr a1, mepc
    csrr a2, mtval
    lw a3, 12(t0)
    csrr a4, mstatus
    csrr a5, mhartid
    mv a6, ra
    .option push
    .option norelax
    la gp, __global_pointer$
#if defined(TIKU_CPU_CORES) && TIKU_CPU_CORES > 1
    lw sp, 24(t0)
#else
    la sp, tiku_p4_fault_stack_end
#endif
    .option pop
    call tiku_p4_fault_capture
    j .Lpark
    .size tiku_esp32p4_diagnostic_trap, .-tiku_esp32p4_diagnostic_trap

    .section .bss.isr_stack,"aw",@nobits
    .balign 16
    .global tiku_p4_isr_guard
tiku_p4_isr_guard:
    .skip 64
    .global tiku_p4_isr_stack
tiku_p4_isr_stack:
    .skip 2048
    .global tiku_p4_isr_stack_end
tiku_p4_isr_stack_end:

    .section .bss.fault_stack,"aw",@nobits
    .balign 16
    .global tiku_p4_trap_scratch
tiku_p4_trap_scratch:
    .skip 32
    /* Durable-span store faults: span start, end, flags, count, address. */
    .global tiku_p4_mpu_latch
tiku_p4_mpu_latch:
    .skip 20
    .balign 16
    .global tiku_p4_fault_stack
tiku_p4_fault_stack:
    .skip 2048
    .global tiku_p4_fault_stack_end
tiku_p4_fault_stack_end:

#if defined(TIKU_CPU_CORES) && TIKU_CPU_CORES > 1
    /* CPU1: trap scratch (the layout above), trap, fault and idle stacks. */
    .section .bss.core1_stacks,"aw",@nobits
    .balign 16
    .global tiku_p4_trap_scratch1
tiku_p4_trap_scratch1:
    .skip 32
    .balign 16
    .global tiku_p4_isr_stack1
tiku_p4_isr_stack1:
    .skip 2048
    .global tiku_p4_isr_stack1_end
tiku_p4_isr_stack1_end:
    .global tiku_p4_fault_stack1
tiku_p4_fault_stack1:
    .skip 1024
    .global tiku_p4_fault_stack1_end
tiku_p4_fault_stack1_end:
    .global tiku_p4_core1_stack
tiku_p4_core1_stack:
    .skip 2048
    .global tiku_p4_core1_stack_end
tiku_p4_core1_stack_end:
#endif
