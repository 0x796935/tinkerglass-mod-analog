// SPDX-License-Identifier: MIT
// Shared lock-free ABI between Sparrow2 AP (bank 0x00) and CP (bank 0x20, 624 MHz Cortex-M7).
// Memory map verified on Goggles 3 e3t_zv902 fw 01.00.1600 (OpenDJI-Analog s2_cp_offload.h):
//   CP ITCM hook  : 0x0006e500..0x0006ffff (global LK 0x7006e500, 6,912 B free)
//   CP Idle patch : 0x00004118 (global LK 0x70004118: wfi; b.n .-2 -> b.w 0x6e500)
//   Output buffer : 0x611f0000..0x611fdfff (56 KiB LK SRAM: CP WT via R12, AP NC via R4)
//   CP private BSS: 0x611fe000..0x611fefff (4 KiB LK SRAM: CP WT via R12)
//   Control block : 0x611ff000..0x611fffff (4 KiB LK SRAM: NC on both AP R4 and CP R13)
#ifndef TG_ANALOG_CP_OFFLOAD_H
#define TG_ANALOG_CP_OFFLOAD_H

#ifndef IQP_NO_STDINT
#include <stdint.h>
#endif

#define CP_HOOK_LOAD_LOCAL   0x0006e500u
#define CP_HOOK_LOAD_GLOBAL  0x7006e500u
#define CP_HOOK_MAX          0x1b00u       /* 6,912 B */
#define CP_IDLE_PATCH_LOCAL  0x00004118u
#define CP_IDLE_PATCH_GLOB   0x70004118u
#define CP_IDLE_ORIG_WORD    ((0xe7fdu << 16) | 0xbf30u) /* Thumb: wfi (0xbf30); b.n .-2 (0xe7fd) */
#define CP_IDLE_BRANCH_WORD  0xb9f2f06au   /* b.w 0x6e500  */

#define CP_OUT_ADDR          0x611f0000u   /* 56 KiB shared output buffer (2 x 16 KiB double-buffer slots) */
#define CP_OUT_SLOT0         0x611f0000u
#define CP_OUT_SLOT1         0x611f4000u
#define CP_OUT_SLOT_MAX      0x4000u
#define CP_OUT_MAX           0xe000u
#define CP_CTRL_ADDR         0x611ff000u   /* 4 KiB Non-Cacheable control page */
#define CP_CTRL_MAGIC        0x31485043u   /* "CPH1" */
#define CP_READY_MAGIC       0x59445243u   /* "CRDY" */

/* CP opcodes */
#define CP_OP_NOP            0u
#define CP_OP_RESET          1u            /* reset MRC weights */
#define CP_OP_MRC4_IQ8       2u            /* 4-antenna 8-bit I/Q MRC -> 8-bit I/Q */

/* CP job flags */
#define CP_FLG_STRIDE4       (1u << 0)     /* 20 MHz: average pairs of 8-byte records (stride 4 words) */
#define CP_FLG_UP(k)         ((k) << 4)    /* the output k bits finer, 0 .. 3: cp_up() */
#define CP_FLG_UP_OF(f)      (((f) >> 4) & 3u)

typedef struct {
    /* CP-owned status (0x00..0x3f) */
    volatile uint32_t cp_ready;            /* +0x00: CP_READY_MAGIC once CP hook is up */
    volatile uint32_t cp_heartbeat;        /* +0x04 */
    volatile uint32_t done_seq;            /* +0x08: echoes req_seq after dsb */
    volatile uint32_t last_cycles;         /* +0x0c: DWT->CYCCNT for last job */
    volatile uint32_t out_peak;            /* +0x10: max(|I|, |Q|) << 4 (16-bit scale) */
    volatile uint32_t out_full;            /* +0x14: components >= FG_TOP >> 4 */
    volatile uint32_t out_looked;          /* +0x18: components scanned */
    volatile uint32_t ant_p[4];            /* +0x1c..0x2b: smoothed power per antenna */
    volatile uint32_t rsv_cp[5];           /* +0x2c..0x3f */

    /* AP-owned request (0x40..0x7f) */
    volatile uint32_t magic;               /* +0x40: CP_CTRL_MAGIC */
    volatile uint32_t req_seq;             /* +0x44: bump != done_seq to start job */
    volatile uint32_t op;                  /* +0x48: CP_OP_* */
    volatile uint32_t flags;               /* +0x4c: CP_FLG_* */
    volatile uint32_t src_addr;            /* +0x50: SHARERAM ring pointer */
    volatile uint32_t dst_addr;            /* +0x54: LK-SRAM output pointer */
    volatile uint32_t n_samps;             /* +0x58: samples to combine */
    volatile uint32_t dc;                  /* +0x5c: bias in quarters (2 at 10 MHz, 3 at 20 MHz) */
    volatile uint32_t active_hint;         /* +0x60: 1 while AP is streaming */
} cp_ctrl_t;

/* How many bits finer than the sum's top byte the output can be for samples up to `pk` (the last frame's peak): a weak
 * signal is a step or two of the antennas' 8 bits, and rounding the sum to whole steps would cost it 1 to 2 dB. A third
 * is left for samples above the peak; what is louder still is clipped. */
static inline uint32_t cp_up(uint32_t pk)
{
    return pk <= 10u ? 3u : pk <= 21u ? 2u : pk <= 42u ? 1u : 0u;
}

#endif /* TG_ANALOG_CP_OFFLOAD_H */
