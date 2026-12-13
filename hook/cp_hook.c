// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * cp_hook.c — Volatile Sparrow2 CP (624 MHz Cortex-M7) offload hook for 4-antenna MRC -> PHASE8.
 *
 * Loaded into free CP ITCM (0x0006e500, 6,912 B) by view/load.c via a 1-word branch patch in CP
 * FreeRTOS Idle (0x00004118). 100% volatile RAM; leaving analog reloads stock firmware.
 */
#include <stdint.h>
#include <stddef.h>
#include "cp_offload.h"
#include "cp_mrc4.h"
#include "cp_lut2k.h"
#include "../view/fastgain.h"

#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))

#define SCB_DCIMVAC   0xe000ef5cu
#define SCB_DCCISW    0xe000ef74u
#define MPU_RNR       0xe000ed98u
#define MPU_RBAR      0xe000ed9cu
#define MPU_RASR      0xe000eda0u
#define COREDEBUG_DEM 0xe000edfcu
#define DWT_CTRL      0xe0001000u
#define DWT_CYCCNT    0xe0001004u
#define DWT_LAR       0xe0001fb0u

static cp_mrc4_t g_mrc __attribute__((aligned(32)));

/* Clean+invalidate entire 8 KiB L1D (64 sets x 4 ways = 256 ops vs 4088 line invalidates) */
static __attribute__((noinline, minsize)) void cp_dcache_flush_all(void)
{
    __asm__ volatile("dsb sy" ::: "memory");
    for (uint32_t w = 0u; w < 4u; w++)
        for (uint32_t s = 0u; s < 64u; s++)
            REG32(SCB_DCCISW) = (w << 30) | (s << 5);
    __asm__ volatile("dsb sy\n\tisb sy" ::: "memory");
}

static __attribute__((noinline, minsize)) void cp_mpu_r10_set(int enable)
{
    REG32(MPU_RNR) = 10u;
    if (enable) {
        REG32(MPU_RBAR) = 0x73200000u | 0x10u | 10u;
        REG32(MPU_RASR) = 0x13028329u;  /* 2 MiB, SRD=0x83 -> caches ONLY 0x73280000..0x733bffff */
    } else {
        REG32(MPU_RASR) = 0u;
    }
    __asm__ volatile("dsb sy\n\tisb sy" ::: "memory");
}

static __attribute__((noinline, minsize)) void cp_init_mpu_dwt(void)
{
    cp_dcache_flush_all();
    cp_mpu_r10_set(0);

    /* R12: 0x61180000..0x611fffff (512 KiB) -> L1 D-Cached Write-Back WA (CP .bss + CP_OUT_ADDR) */
    REG32(MPU_RNR)  = 12u;
    REG32(MPU_RBAR) = 0x61180000u | 0x10u | 12u;
    REG32(MPU_RASR) = 0x030b0025u;

    /* R13 (overrides R12): 0x611ff000..0x611fffff (4 KiB cp_ctrl_t) -> Strictly Non-Cacheable */
    REG32(MPU_RNR)  = 13u;
    REG32(MPU_RBAR) = (CP_CTRL_ADDR & ~0xfffu) | 0x10u | 13u;
    REG32(MPU_RASR) = 0x13080017u;

    __asm__ volatile("dsb sy\n\tisb sy" ::: "memory");

    REG32(COREDEBUG_DEM) |= (1u << 24);
    REG32(DWT_LAR)        = 0xc5acce55u;
    REG32(DWT_CTRL)      |= 1u;
}

__attribute__((section(".text.entry"), noreturn, used))
void cp_hook_idle(void)
{
    extern uint32_t __cp_bss_start, __cp_bss_end;
    for (uint32_t *p = &__cp_bss_start; p < &__cp_bss_end; p++) *p = 0u;

    cp_init_mpu_dwt();
    cp_mrc4_reset(&g_mrc);

    cp_ctrl_t *const c = (cp_ctrl_t *)(uintptr_t)CP_CTRL_ADDR;
    c->done_seq     = 0u;
    c->last_cycles  = 0u;
    c->out_peak     = 0u;
    c->out_full     = 0u;
    c->out_looked   = 0u;
    for (int i = 0; i < 4; i++) c->ant_p[i] = 0u;
    c->cp_heartbeat = 1u;
    __asm__ volatile("dsb sy" ::: "memory");
    c->cp_ready     = CP_READY_MAGIC;

    uint32_t last_done = 0u;
    uint32_t idle_spins = 0u;

    for (;;) {
        if (c->magic == CP_CTRL_MAGIC) {
            const uint32_t req = c->req_seq;
            if (req != last_done) {
                __asm__ volatile("dmb sy" ::: "memory");
                const uint32_t t0 = REG32(DWT_CYCCNT);
                const uint32_t op = c->op;
                if (op == CP_OP_RESET) {
                    cp_mrc4_reset(&g_mrc);
                } else if (op == CP_OP_MRC4_PHASE8) {
                    const uint32_t *src = (const uint32_t *)(uintptr_t)c->src_addr;
                    uint8_t *dst        = (uint8_t *)(uintptr_t)c->dst_addr;
                    const uint32_t ns   = c->n_samps;
                    const uint32_t flg  = c->flags;
                    const uint32_t stride = (flg & CP_FLG_STRIDE4) ? 4u : 2u;
                    if (src && dst && ns > 0u) {
                        cp_mpu_r10_set(1);
                        uint32_t full = 0u, looked = 0u;
                        const uint32_t pk = cp_mrc4_run(&g_mrc, src, ns, stride, c->dc,
                                                        (flg & CP_FLG_LPF) ? 1 : 0,
                                                        (flg & CP_FLG_RING_GAP) ? 1 : 0,
                                                        FG_TOP >> 4, CP_LUT2K, dst, &full, &looked);
                        cp_mpu_r10_set(0);
                        /* Clean dirty Write-Back dst lines to LK SRAM + invalidate R10 for next frame */
                        cp_dcache_flush_all();
                        c->out_peak   = pk;
                        c->out_full   = full;
                        c->out_looked = looked;
                        for (int a = 0; a < 4; a++) c->ant_p[a] = (uint32_t)g_mrc.p[a];
                    }
                }
                c->last_cycles = REG32(DWT_CYCCNT) - t0;
                c->cp_heartbeat++;
                __asm__ volatile("dsb sy" ::: "memory");
                last_done   = req;
                c->done_seq = req;
                idle_spins  = 0u;
                continue;
            }
            if (c->active_hint && idle_spins < 200000u) {
                idle_spins++;
                __asm__ volatile("nop" ::: "memory");
                continue;
            }
        }
        c->cp_heartbeat++;
        __asm__ volatile("wfi" ::: "memory");
        idle_spins = 0u;
    }
}
