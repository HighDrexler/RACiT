/* racacit_native_rand.h -- 2026-12-24: NEON forms of the random numbers of job_B68E80 (effects). Included by spu_recomp.c
 * through scripts/android_native_cull.py (idempotent; run it again after the lifter or the android_spu_fast passes rewrite
 * that file). The PC's forms (rac-acit, game/spu_native/racacit_native_rand.h) with ARM's instructions.
 *
 * The numbers are a Mersenne twister's (MT19937). Each effect starts it afresh from its own seed, 624 steps, turns the
 * whole table over once and takes 4 numbers (0x1AA48); more come one by one (0x1A518). Lifted, every step stores a word
 * into a quadword and loads it back for the next. Here the table is made in registers and written once.
 *
 * What is the same as lifted: every byte of local store (table, place, the 4 numbers at 0x22050, the three quadwords
 * saved below and above the stack pointer), all of r3, r0, r1, r80-r127, pc and the way out (game/tests/test_native_rand.c).
 * No caller reads another register the functions change. The lifted code runs when an interrupt waits, when the job's
 * two shuffle tables are others, when the stack lies on the table, or when the generator was never started (place 625).
 * RACACIT_NATIVE_RAND=0 turns the forms off. */
#ifndef RACACIT_NATIVE_RAND_H
#define RACACIT_NATIVE_RAND_H
#if defined(__ARM_NEON) || defined(RACACIT_CULL_SHIM)
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#ifndef RACACIT_RAND_COUNT               /* the test counts for itself */
extern uint32_t g_racacit_cull_n[16][16]; /* spu_channels.c, a line per lane: 6 = calls done here, 7 = calls made ("[native]" in the log) */
#define RACACIT_RAND_ROW (g_racacit_cull_n[((uint64_t)(uintptr_t)ctx * 0x9E3779B97F4A7C15ull) >> 60])
#define RACACIT_RAND_COUNT(i) ((void)RACACIT_RAND_ROW[6]++)
#define RACACIT_RAND_CALL() ((void)RACACIT_RAND_ROW[7]++)
#else
#define RACACIT_RAND_CALL() ((void)0)
#endif
#if defined(RACACIT_RAND_SWITCH)
#define racacit_rand_on() (RACACIT_RAND_SWITCH)               /* the test turns them on and off */
#else
static int racacit_rand_on(void)
{
    static int s_on = -1;
    int v = __atomic_load_n(&s_on, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0, 0)) {
        const char* e = getenv("RACACIT_NATIVE_RAND");
        v = (e && e[0] == '0') ? 0 : 1;
        __atomic_store_n(&s_on, v, __ATOMIC_RELAXED);
    }
    return v;
}
#endif
#define RR_INL static inline __attribute__((always_inline))
#define RR_TAB 0x1E580u                    /* 624 words, then the place of the next one */
#define RR_POS 0x1EF40u
static const uint8_t s_racacit_rand_1dc40[16] = { 4,5,6,7, 8,9,10,11, 12,13,14,15, 16,17,18,19 };
static const uint8_t s_racacit_rand_1d6b0[16] = { 0,1,2,3, 4,5,6,7, 8,9,10,11, 16,17,18,19 };

RR_INL int racacit_rand_ok(const spu_context* ctx, const uint8_t* ls)
{
    return !(ctx->int_enable && (ctx->event_status & ctx->event_mask)) && racacit_rand_on() && !(ctx->gpr[1]._u32[0] & 15u)
        && !memcmp(ls + 0x1DC40, s_racacit_rand_1dc40, 16) && !memcmp(ls + 0x1D6B0, s_racacit_rand_1d6b0, 16);
}
RR_INL uint32_t racacit_rand_get(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
RR_INL void racacit_rand_put(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
RR_INL uint32x4_t racacit_rand_ld(const uint8_t* p) { return vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p))); }
RR_INL void racacit_rand_st(uint8_t* p, uint32x4_t v) { vst1q_u8(p, vrev32q_u8(vreinterpretq_u8_u32(v))); }

/* the table turned over once; t has room for one word more */
RR_INL void racacit_rand_turn(uint32_t* t)
{
    const uint32x4_t top = vdupq_n_u32(0x80000000u), one = vdupq_n_u32(1), a = vdupq_n_u32(0x9908B0DFu);
#define RR_STEP(i, from) do { \
        const uint32x4_t y = vbslq_u32(top, vld1q_u32(t + (i)), vld1q_u32(t + (i) + 1)); \
        vst1q_u32(t + (i), veorq_u32(veorq_u32(vld1q_u32(t + (from)), vshrq_n_u32(y, 1)), vandq_u32(vtstq_u32(y, one), a))); \
    } while (0)
    int i = 0;
    for (; i < 224; i += 4) RR_STEP(i, i + 397);
    t[624] = t[0];                         /* the word after the last is the first, new already */
    RR_STEP(224, 621);
    for (i = 228; i < 624; i += 4) RR_STEP(i, i - 227);
#undef RR_STEP
}
RR_INL uint32x4_t racacit_rand_mix(uint32x4_t y)
{
    y = veorq_u32(y, vshrq_n_u32(y, 11));
    y = veorq_u32(y, vandq_u32(vshlq_n_u32(y, 7), vdupq_n_u32(0x9D2C5680u)));
    y = veorq_u32(y, vandq_u32(vshlq_n_u32(y, 15), vdupq_n_u32(0xEFC60000u)));
    return veorq_u32(y, vshrq_n_u32(y, 18));
}
RR_INL void racacit_rand_write(uint8_t* ls, const uint32_t* t)
{
    for (int i = 0; i < 624; i += 4) racacit_rand_st(ls + RR_TAB + 4 * i, vld1q_u32(t + i));
}

/* 0x1AA48: start from the seed in r3, 4 numbers to 0x22050 */
static __attribute__((noinline)) int racacit_rand_1aa48(spu_context* SPU_RESTRICT ctx)
{
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const uint32_t sp = ctx->gpr[1]._u32[0] & SPU_LS_MASK;
    RACACIT_RAND_CALL();
    if (!racacit_rand_ok(ctx, ls) || sp < 0x30 || sp + 0x20 > (uint32_t)SPU_LS_SIZE || (sp + 0x20 > 0x1D6B0 && sp - 0x30 < 0x22060)) return 0;
    RACACIT_RAND_COUNT(0);
    _Alignas(16) uint32_t t[628];
    uint32_t x = ctx->gpr[3]._u32[0];
    t[0] = x;
    for (uint32_t i = 1; i < 624; i++) { x = (x ^ x >> 30) * 0x6C078965u + i; t[i] = x; }
    racacit_rand_turn(t);
    racacit_rand_st(ls + sp + 0x10, vld1q_u32(ctx->gpr[0]._u32));
    racacit_rand_st(ls + sp - 0x10, vld1q_u32(ctx->gpr[80]._u32));
    racacit_rand_st(ls + sp - 0x30, vld1q_u32(ctx->gpr[1]._u32));
    racacit_rand_write(ls, t);
    racacit_rand_put(ls + RR_POS, 4);
    const uint32x4_t four = racacit_rand_mix(vld1q_u32(t));
    racacit_rand_st(ls + 0x22050, four);
    vst1q_u32(ctx->gpr[3]._u32, vextq_u32(four, four, 3));                /* as the last of 4 calls leaves it */
    return 1;
}

/* 0x1A518: the next number in r3 */
static __attribute__((noinline)) int racacit_rand_1a518(spu_context* SPU_RESTRICT ctx)
{
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint32_t at = racacit_rand_get(ls + RR_POS);
    RACACIT_RAND_CALL();
    if (!racacit_rand_ok(ctx, ls) || (int32_t)at < 0 || at == 625) return 0;
    RACACIT_RAND_COUNT(1);
    if (at > 623) {
        _Alignas(16) uint32_t t[628];
        for (int i = 0; i < 624; i += 4) vst1q_u32(t + i, racacit_rand_ld(ls + RR_TAB + 4 * i));
        racacit_rand_turn(t);
        racacit_rand_write(ls, t);
        at = 0;
    }
    racacit_rand_put(ls + RR_POS, at + 1);
    /* the quadword of the number, turned until it is in front (and its bytes put in order) */
    static const uint8_t word[16] = { 3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12 };
    const uint8x16_t turn = vandq_u8(vaddq_u8(vld1q_u8(word), vdupq_n_u8((uint8_t)(4 * (at & 3u)))), vdupq_n_u8(15));
    vst1q_u32(ctx->gpr[3]._u32, racacit_rand_mix(vreinterpretq_u32_u8(vqtbl1q_u8(vld1q_u8(ls + RR_TAB + (4 * at & ~15u)), turn))));
    return 1;
}
#undef RR_INL
#undef RR_TAB
#undef RR_POS
#else
#define racacit_rand_1aa48(ctx) 0
#define racacit_rand_1a518(ctx) 0
#endif
#endif
