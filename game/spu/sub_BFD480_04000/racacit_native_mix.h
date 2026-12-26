/* racacit_native_mix.h -- 2026-12-24: NEON forms of four hot loops of sub_BFD480_04000, the game's sound mixer.
 * Included by spu_recomp.c through scripts/android_native_cull.py (idempotent; run it again after the lifter or
 * the android_spu_fast passes rewrite that file).
 *
 * The sound lane keeps about half a mid core of the Thor busy all the time, whatever is on screen. Four of the
 * module's loops are a fifth of it: the resampler (0x4980: 8 samples a pass, each 4 neighbours times 4 filter
 * weights), splitting 4 mixed channels into 4 buffers and back (0x4C00, 0x4CC0: a 4x4 transpose a pass) and
 * mixing 16 samples with a moving gain (0x5288). Lifted one to one, with the SPU's shuffles, they take 456, 88,
 * 88 and 108 ARM instructions a pass; the forms below about 95, 21, 21 and 45.
 *
 * Each runs all passes but the last (the resampler: all but the first and the last), puts the registers where
 * the lifted loop would have them at its next pass, and the lifted loop does the rest. So every register and the
 * way out are the lifted code's own, and all 128 registers and the local store are the same as without it
 * (game/tests/test_native_mix.c). The float operations are the same ones in the same order (SPU_XF_APPROX: an
 * exponent of 255 in an operand of a multiply reads as +-FLT_MAX). Loads and stores keep the lifted order, which
 * reads one pass ahead; the resampler reads further ahead, so its output must miss its input and its tables.
 * Anything unexpected (other shuffle constants, ranges that wrap): the lifted loop does it all.
 * Interrupts: the mixer runs with them enabled nearly all the time. The lifted 0x4C00, 0x4CC0 and 0x5288 never look
 * at them, so neither do these; the lifted 0x4980 leaves its loop when one waits, so that is when the form below
 * steps aside. (The first version stepped aside whenever they were enabled and so hardly ever ran.)
 * RACACIT_NATIVE_MIX=0 turns them off. */
#ifndef RACACIT_NATIVE_MIX_H
#define RACACIT_NATIVE_MIX_H
#if defined(__ARM_NEON) || defined(RACACIT_CULL_SHIM)
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#ifndef RACACIT_MIX_COUNT                /* the test counts for itself */
extern uint32_t g_racacit_mix_n[8];      /* spu_channels.c: calls done here (0 .. 3), calls made (4 .. 7); "[native]" in the log. One thread runs this module. */
#define RACACIT_MIX_COUNT(i) ((void)((i) < 4 ? g_racacit_mix_n[(i) & 3]++ : 0))
#define RACACIT_MIX_CALL(i) ((void)g_racacit_mix_n[4 + (i)]++)
#else
#define RACACIT_MIX_CALL(i) ((void)0)
#endif

typedef void racacit_mix_fn(spu_context* SPU_RESTRICT ctx);

#if defined(RACACIT_MIX_SWITCH)
#define racacit_mix_on() (RACACIT_MIX_SWITCH)                 /* the test turns them on and off */
#else
static int racacit_mix_on(void)
{
    static int s_on = -1;
    int v = __atomic_load_n(&s_on, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0, 0)) {
        const char* e = getenv("RACACIT_NATIVE_MIX");
        v = (e && e[0] == '0') ? 0 : 1;
        __atomic_store_n(&s_on, v, __ATOMIC_RELAXED);
    }
    return v;
}
#endif
#define RM_INL static inline __attribute__((always_inline))
RM_INL uint32x4_t racacit_mix_rev(uint32x4_t v) { return vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(v))); }
RM_INL uint32x4_t racacit_mix_ld(const uint8_t* p) { return vreinterpretq_u32_u8(vld1q_u8(p)); }          /* as in the local store */
RM_INL void racacit_mix_st(uint8_t* p, uint32x4_t v) { vst1q_u8(p, vreinterpretq_u8_u32(v)); }
/* an interrupt the drain loop would take at the next transfer (SPU_DRAIN's test)? */
RM_INL int racacit_mix_irq(const spu_context* ctx) { return ctx->int_enable && (ctx->event_status & ctx->event_mask); }
RM_INL void racacit_mix_add(u128* r, uint32_t n) { for (int i = 0; i < 4; i++) r->_u32[i] += n; }          /* ai / a with a splat */
RM_INL uint32_t racacit_mix_differs(u128 a, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
{ return (a._u32[0] ^ w0) | (a._u32[1] ^ w1) | (a._u32[2] ^ w2) | (a._u32[3] ^ w3); }
RM_INL float32x4_t racacit_mix_op(float32x4_t f, const int clamp)
{
    uint32x4_t v = vreinterpretq_u32_f32(f);
    if (clamp) {
        const int32x4_t p = vminq_s32(vreinterpretq_s32_u32(v), vdupq_n_s32(0x7F7FFFFF));
        v = vminq_u32(vreinterpretq_u32_s32(p), vdupq_n_u32(0xFF7FFFFFu));
    }
    return vreinterpretq_f32_u32(v);
}
/* a + n in the local store, for a quadword stream (addresses are masked and aligned as spu_ls_read128 does)? */
RM_INL int racacit_mix_span(uint32_t a, uint32_t from, uint32_t len, uint32_t* at)
{
    *at = (a & SPU_LS_MASK & ~15u) + from;
    return *at + len <= (uint32_t)SPU_LS_SIZE;
}
/* The transposing shuffles of 0x4C00 and 0x4CC0 (registers 9, 10, 11, 15, 16, 17)? */
RM_INL int racacit_mix_t44(const spu_context* ctx)
{
    const u128* g = ctx->gpr;
    return (racacit_mix_differs(g[9], 0x00010203u, 0x10111213u, 0x04050607u, 0x14151617u)
            | racacit_mix_differs(g[10], 0x08090A0Bu, 0x18191A1Bu, 0x0C0D0E0Fu, 0x1C1D1E1Fu)
            | racacit_mix_differs(g[11], 0x04050607u, 0x14151617u, 0x00010203u, 0x10111213u)
            | racacit_mix_differs(g[15], 0x0C0D0E0Fu, 0x1C1D1E1Fu, 0x08090A0Bu, 0x18191A1Bu)
            | racacit_mix_differs(g[16], 0x08090A0Bu, 0x0C0D0E0Fu, 0x10111213u, 0x14151617u)
            | racacit_mix_differs(g[17], 0, 0, 0xFFFFFFFFu, 0xFFFFFFFFu)) == 0;
}
#define RM_T44(a, b, c, d) \
    const uint32x4_t ac0 = vzip1q_u32(a, c), ac1 = vzip2q_u32(a, c), bd0 = vzip1q_u32(b, d), bd1 = vzip2q_u32(b, d); \
    const uint32x4_t t0 = vzip1q_u32(ac0, bd0), t1 = vzip2q_u32(ac0, bd0), t2 = vzip1q_u32(ac1, bd1), t3 = vzip2q_u32(ac1, bd1)

/* ---- 0x4C00: one buffer of 4 mixed channels (r3) to 4 buffers (r4..r7); r8 = samples left ---- */
static __attribute__((noinline)) void racacit_mix_4c00(spu_context* SPU_RESTRICT ctx)
{
    u128* const g = ctx->gpr;
    const uint32_t left = g[8]._u32[0], n = (left >> 2) - 1;   /* passes done here */
    uint32_t in, o0, o1, o2, o3;
    RACACIT_MIX_CALL(0);
    if ((left & 3u) || left < 12 || left > 65536u || !racacit_mix_on() || !racacit_mix_t44(ctx)
        || !racacit_mix_span(g[3]._u32[0], 64, 64 * n, &in) || !racacit_mix_span(g[4]._u32[0], 16, 16 * n, &o0)
        || !racacit_mix_span(g[5]._u32[0], 16, 16 * n, &o1) || !racacit_mix_span(g[6]._u32[0], 16, 16 * n, &o2)
        || !racacit_mix_span(g[7]._u32[0], 16, 16 * n, &o3))
        return;
    RACACIT_MIX_COUNT(0);
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const uint8_t* p = ls + in;
    uint8_t *q0 = ls + o0, *q1 = ls + o1, *q2 = ls + o2, *q3 = ls + o3;
    uint32x4_t a = racacit_mix_rev(vld1q_u32(g[12]._u32)), b = racacit_mix_rev(vld1q_u32(g[13]._u32));
    uint32x4_t c = racacit_mix_rev(vld1q_u32(g[2]._u32)), d = racacit_mix_rev(vld1q_u32(g[14]._u32));
    for (uint32_t k = 0; k < 16 * n; k += 16, p += 64) {
        RM_T44(a, b, c, d);
        a = racacit_mix_ld(p); b = racacit_mix_ld(p + 16); c = racacit_mix_ld(p + 32); d = racacit_mix_ld(p + 48);
        racacit_mix_st(q0 + k, t0); racacit_mix_st(q2 + k, t2); racacit_mix_st(q1 + k, t1); racacit_mix_st(q3 + k, t3);
    }
    vst1q_u32(g[12]._u32, racacit_mix_rev(a)); vst1q_u32(g[13]._u32, racacit_mix_rev(b));
    vst1q_u32(g[2]._u32, racacit_mix_rev(c)); vst1q_u32(g[14]._u32, racacit_mix_rev(d));
    racacit_mix_add(&g[3], 64 * n);
    for (int r = 4; r <= 7; r++) racacit_mix_add(&g[r], 16 * n);
    racacit_mix_add(&g[8], 0u - 4 * n);
}

/* ---- 0x4CC0: 4 buffers (r3..r6) to one of 4 mixed channels (r7); r8 = samples left ---- */
static __attribute__((noinline)) void racacit_mix_4cc0(spu_context* SPU_RESTRICT ctx)
{
    u128* const g = ctx->gpr;
    const uint32_t left = g[8]._u32[0], n = (left >> 2) - 1;
    uint32_t i0, i1, i2, i3, out;
    RACACIT_MIX_CALL(1);
    if ((left & 3u) || left < 12 || left > 65536u || !racacit_mix_on() || !racacit_mix_t44(ctx)
        || !racacit_mix_span(g[3]._u32[0], 16, 16 * n, &i0) || !racacit_mix_span(g[4]._u32[0], 16, 16 * n, &i1)
        || !racacit_mix_span(g[5]._u32[0], 16, 16 * n, &i2) || !racacit_mix_span(g[6]._u32[0], 16, 16 * n, &i3)
        || !racacit_mix_span(g[7]._u32[0], 0, 64 * n, &out))
        return;
    RACACIT_MIX_COUNT(1);
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const uint8_t *p0 = ls + i0, *p1 = ls + i1, *p2 = ls + i2, *p3 = ls + i3;
    uint8_t* q = ls + out;
    uint32x4_t a = racacit_mix_rev(vld1q_u32(g[2]._u32)), b = racacit_mix_rev(vld1q_u32(g[12]._u32));
    uint32x4_t c = racacit_mix_rev(vld1q_u32(g[13]._u32)), d = racacit_mix_rev(vld1q_u32(g[14]._u32));
    for (uint32_t k = 0; k < 16 * n; k += 16, q += 64) {
        RM_T44(a, b, c, d);
        a = racacit_mix_ld(p0 + k); b = racacit_mix_ld(p1 + k); c = racacit_mix_ld(p2 + k); d = racacit_mix_ld(p3 + k);
        racacit_mix_st(q, t0); racacit_mix_st(q + 32, t2); racacit_mix_st(q + 16, t1); racacit_mix_st(q + 48, t3);
    }
    vst1q_u32(g[2]._u32, racacit_mix_rev(a)); vst1q_u32(g[12]._u32, racacit_mix_rev(b));
    vst1q_u32(g[13]._u32, racacit_mix_rev(c)); vst1q_u32(g[14]._u32, racacit_mix_rev(d));
    for (int r = 3; r <= 6; r++) racacit_mix_add(&g[r], 16 * n);
    racacit_mix_add(&g[7], 64 * n);
    racacit_mix_add(&g[8], 0u - 4 * n);
}

/* ---- 0x5288: 16 samples a pass, to[i] += from[i] * gain[i], the 16 gains moving by r2 each pass. r8 counts up
 * to 0 in bytes; from = r13 (r18, r23, r27: + 16, 32, 48), to = r15 (r20, r24, r29). ---- */
static __attribute__((noinline)) void racacit_mix_5288(spu_context* SPU_RESTRICT ctx)
{
    u128* const g = ctx->gpr;
    const uint32_t left = 0u - g[8]._u32[0], n = left >> 6;    /* passes done here; the lifted loop does the one at 0 */
    const uint32_t fr = g[13]._u32[0], to = g[15]._u32[0];
    uint32_t in, out;
    RACACIT_MIX_CALL(2);
    if ((left & 63u) || left < 128 || left > (uint32_t)SPU_LS_SIZE || !racacit_mix_on()
        || ((g[18]._u32[0] ^ (fr + 16)) | (g[23]._u32[0] ^ (fr + 32)) | (g[27]._u32[0] ^ (fr + 48))
            | (g[20]._u32[0] ^ (to + 16)) | (g[24]._u32[0] ^ (to + 32)) | (g[29]._u32[0] ^ (to + 48)))
        || !racacit_mix_span(fr - left, 0, 64 * n, &in) || !racacit_mix_span(to - left - 64, 0, 64 * n + 64, &out))
        return;
    const float32x4_t st = vld1q_f32(g[2]._f32);
    float32x4_t g0 = vld1q_f32(g[10]._f32), g1 = vld1q_f32(g[12]._f32), g2 = vld1q_f32(g[14]._f32), g3 = vld1q_f32(g[11]._f32);
    {   /* gains and step below 2^64: no exponent 255 comes up however often the step is added */
        const uint32x4_t m = vdupq_n_u32(0x7FFFFFFFu);
        const uint32x4_t x = vmaxq_u32(vmaxq_u32(vandq_u32(vreinterpretq_u32_f32(g0), m), vandq_u32(vreinterpretq_u32_f32(g1), m)),
                                       vmaxq_u32(vandq_u32(vreinterpretq_u32_f32(g2), m), vandq_u32(vreinterpretq_u32_f32(g3), m)));
        if (vmaxvq_u32(vmaxq_u32(x, vandq_u32(vreinterpretq_u32_f32(st), m))) >= 0x5F800000u) return;
    }
    RACACIT_MIX_COUNT(2);
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const uint8_t* p = ls + in;
    uint8_t* q = ls + out;                                      /* the pass before r8: stores go to q, loads to q + 64 */
    float32x4_t a0 = vld1q_f32(g[17]._f32), a1 = vld1q_f32(g[19]._f32), a2 = vld1q_f32(g[21]._f32), a3 = vld1q_f32(g[22]._f32);
    float32x4_t b0 = vld1q_f32(g[25]._f32), b1 = vld1q_f32(g[26]._f32), b2 = vld1q_f32(g[28]._f32), b3 = vld1q_f32(g[30]._f32);
#define RM_LDF(p) vreinterpretq_f32_u32(racacit_mix_rev(racacit_mix_ld(p)))
#define RM_STF(p, v) racacit_mix_st(p, racacit_mix_rev(vreinterpretq_u32_f32(v)))
    for (uint32_t k = 0; k < n; k++, p += 64, q += 64) {
        const float32x4_t r0 = vfmaq_f32(b0, racacit_mix_op(a0, 1), g0), r1 = vfmaq_f32(b1, racacit_mix_op(a1, 1), g1);
        const float32x4_t r2 = vfmaq_f32(b2, racacit_mix_op(a2, 1), g2), r3 = vfmaq_f32(b3, racacit_mix_op(a3, 1), g3);
        a0 = RM_LDF(p); a1 = RM_LDF(p + 16); a2 = RM_LDF(p + 32); a3 = RM_LDF(p + 48);
        b0 = RM_LDF(q + 64); b1 = RM_LDF(q + 80); b2 = RM_LDF(q + 96); b3 = RM_LDF(q + 112);
        g0 = vaddq_f32(g0, st); g1 = vaddq_f32(g1, st); g2 = vaddq_f32(g2, st); g3 = vaddq_f32(g3, st);
        RM_STF(q, r0); RM_STF(q + 16, r1); RM_STF(q + 32, r2); RM_STF(q + 48, r3);
    }
    vst1q_f32(g[17]._f32, a0); vst1q_f32(g[19]._f32, a1); vst1q_f32(g[21]._f32, a2); vst1q_f32(g[22]._f32, a3);
    vst1q_f32(g[25]._f32, b0); vst1q_f32(g[26]._f32, b1); vst1q_f32(g[28]._f32, b2); vst1q_f32(g[30]._f32, b3);
    vst1q_f32(g[10]._f32, g0); vst1q_f32(g[12]._f32, g1); vst1q_f32(g[14]._f32, g2); vst1q_f32(g[11]._f32, g3);
    racacit_mix_add(&g[8], 64 * n);
}

/* ---- 0x4980: the resampler. Phases (4 lanes, in samples) in r10, moving by r2 for every 4 outputs; output i =
 * 4 samples from floor(phase) on times the 4 weights of the phase's fraction (256 sets at r22), summed as
 * (1 + 3) + (0 + 2). r4 = the samples' address (every lane), r11 = its place in a quadword * 4, r13 = the shuffles
 * of an unaligned load, r5 = output, r6 = samples left. ---- */
static const uint32_t s_racacit_mix_4980k[7][4] = {
    { 0x00010203u, 0x10111213u, 0x04050607u, 0x14151617u }, { 0x08090A0Bu, 0x18191A1Bu, 0x0C0D0E0Fu, 0x1C1D1E1Fu },
    { 0x04050607u, 0x14151617u, 0x00010203u, 0x10111213u }, { 0x0C0D0E0Fu, 0x1C1D1E1Fu, 0x08090A0Bu, 0x18191A1Bu },
    { 0x08090A0Bu, 0x0C0D0E0Fu, 0x10111213u, 0x14151617u }, { 0, 0, 0xFFFFFFFFu, 0xFFFFFFFFu }, { 4095, 4095, 4095, 4095 } };
static const uint8_t s_racacit_mix_4980r[7] = { 17, 19, 20, 21, 23, 24, 9 };
static const uint8_t s_racacit_mix_4980p[64] = {
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f, 0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,0x10,0x11,0x12,0x13,
    0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17, 0x0c,0x0d,0x0e,0x0f,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1a,0x1b };
static const uint8_t s_racacit_mix_4980w[32] = {   /* the first two of the 256 sets of weights: that table is there */
    0x3e,0x16,0x38,0x00,0x3f,0x33,0x66,0x00,0x3e,0x18,0x38,0x00,0xb7,0xff,0xff,0xfc, 0x3e,0x14,0x40,0x00,0x3f,0x33,0x64,0x00,0x3e,0x1a,0x38,0x00,0xb7,0xff,0xff,0xfc };

/* sample * weights for the 20.12 phase v */
RM_INL float32x4_t racacit_mix_tap(const uint8_t* sb, const uint8_t* wt, uint32_t v, const int clamp)
{
    const float32x4_t s = RM_LDF(sb + 4u * (size_t)(v >> 12)), w = RM_LDF(wt + (v & 0xFF0u));
    return vmulq_f32(w, racacit_mix_op(s, clamp));
}
RM_INL uint32x4_t racacit_mix_4out(const uint8_t* sb, const uint8_t* wt, float32x4_t ph, const int clamp)
{
    const uint64x2_t v = vreinterpretq_u64_u32(vcvtq_n_u32_f32(ph, 12));
    const uint64_t v01 = vgetq_lane_u64(v, 0), v23 = vgetq_lane_u64(v, 1);
    const uint32x4_t p0 = vreinterpretq_u32_f32(racacit_mix_tap(sb, wt, (uint32_t)v01, clamp));
    const uint32x4_t p1 = vreinterpretq_u32_f32(racacit_mix_tap(sb, wt, (uint32_t)(v01 >> 32), clamp));
    const uint32x4_t p2 = vreinterpretq_u32_f32(racacit_mix_tap(sb, wt, (uint32_t)v23, clamp));
    const uint32x4_t p3 = vreinterpretq_u32_f32(racacit_mix_tap(sb, wt, (uint32_t)(v23 >> 32), clamp));
#define RM_Z1(a, b) vreinterpretq_f32_u64(vzip1q_u64(vreinterpretq_u64_u32(a), vreinterpretq_u64_u32(b)))
#define RM_Z2(a, b) vreinterpretq_f32_u64(vzip2q_u64(vreinterpretq_u64_u32(a), vreinterpretq_u64_u32(b)))
    const float32x4_t s01 = vaddq_f32(RM_Z1(p0, p1), RM_Z2(p0, p1));    /* 0 + 2 and 1 + 3 of the first two */
    const float32x4_t s23 = vaddq_f32(RM_Z1(p2, p3), RM_Z2(p2, p3));
    return racacit_mix_rev(vreinterpretq_u32_f32(vpaddq_f32(s01, s23)));
}
RM_INL float32x4_t racacit_mix_4980_loop(const uint8_t* sb, const uint8_t* wt, uint8_t* q, uint32_t n, float32x4_t ph, float32x4_t st, const int clamp)
{
    for (uint32_t k = 0; k < n; k++, q += 32) {
        const float32x4_t ph2 = vaddq_f32(ph, st);
        const uint32x4_t a = racacit_mix_4out(sb, wt, ph, clamp), b = racacit_mix_4out(sb, wt, ph2, clamp);
        ph = vaddq_f32(ph2, st);
        racacit_mix_st(q, a);
        racacit_mix_st(q + 16, b);
    }
    return ph;
}
static __attribute__((noinline)) void racacit_mix_4980(spu_context* SPU_RESTRICT ctx, racacit_mix_fn* lifted)
{
    u128* const g = ctx->gpr;
    const uint32_t left = g[6]._u32[0], n = left >> 3;          /* passes in all; 1 .. n - 2 are done here */
    RACACIT_MIX_CALL(3);
    if ((left & 7u) || n < 5 || n > 4096 || racacit_mix_irq(ctx) || !racacit_mix_on()) return;
    const uint32_t loop = (0x4980u + ctx->ls_delta) & SPU_LS_MASK, at = g[4]._u32[0], r11 = (at & 15u) << 2;
    const uint32_t pt = g[13]._u32[0] & SPU_LS_MASK, wt = g[22]._u32[0] & SPU_LS_MASK;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    if ((g[35]._u32[0] & SPU_LS_MASK) != loop || (g[0]._u32[0] & SPU_LS_MASK) == loop || (at & 3u)
        || racacit_mix_differs(g[11], r11, r11, r11, r11) || ((pt | wt) & 15u) || pt + 64 > (uint32_t)SPU_LS_SIZE || wt + 4096 > (uint32_t)SPU_LS_SIZE
        || memcmp(ls + pt, s_racacit_mix_4980p, 64) || memcmp(ls + wt, s_racacit_mix_4980w, 32))
        return;
    for (int i = 0; i < 7; i++) if (memcmp(&g[s_racacit_mix_4980r[i]], s_racacit_mix_4980k[i], 16)) return;
    /* the phases go up, stay below 2^17 (so 20.12 holds them), and the samples and the output stay in the local store */
    const float32x4_t ph0 = vld1q_f32(g[10]._f32), st = vld1q_f32(g[2]._f32);
    float lo = g[10]._f32[0], hi = lo, step = 0.0f;
    for (int i = 0; i < 4; i++) {
        const float p = g[10]._f32[i], s = g[2]._f32[i];
        if (!(p >= 0.0f && p < 131072.0f && s >= 0.0f && s < 131072.0f)) return;
        if (p < lo) lo = p;
        if (p > hi) hi = p;
        if (s > step) step = s;
    }
    const float top = hi + step * (float)(2 * n);
    if (!(top < 131072.0f)) return;
    const uint32_t i0 = (uint32_t)lo, i1 = (uint32_t)top + 1u;  /* samples i0 .. i1 + 3 */
    const uint32_t in = (at + 4 * i0) & SPU_LS_MASK, iend = in + 4 * (i1 - i0) + 32;
    const uint32_t out = g[5]._u32[0] & SPU_LS_MASK & ~15u, oend = out + 32 * n;
    if (iend > (uint32_t)SPU_LS_SIZE || oend > (uint32_t)SPU_LS_SIZE || ((in & ~15u) < oend && out < iend)
        || (wt < oend && out < wt + 4096) || (pt < oend && out < pt + 64))
        return;
    RACACIT_MIX_COUNT(3);
    int clamp;
    {   /* any exponent 255 among the samples? */
        const uint32x4_t e = vdupq_n_u32(0x807Fu);              /* big-endian words */
        uint32x4_t a = vdupq_n_u32(0xFFFFFFFFu);
        for (uint32_t i = in; i < in + 4 * (i1 - i0) + 16; i += 16) a = vminq_u32(a, vbicq_u32(e, racacit_mix_ld(ls + i)));
        clamp = vminvq_u32(a) == 0;
        if (clamp) RACACIT_MIX_COUNT(4);
    }
    const uint32_t pc = (uint32_t)ctx->pc;
    void (*const tramp)(spu_context*) = g_spu_trampoline_fn;
    const u128 r5 = g[5], r6 = g[6];
    /* the first pass (its samples are in registers already): one pass of the lifted loop */
    for (int i = 0; i < 4; i++) g[6]._u32[i] = 8;
    lifted(ctx);
    const uint8_t* const sb = ls + in - 4 * (size_t)i0;
    const float32x4_t ph = clamp ? racacit_mix_4980_loop(sb, ls + wt, ls + out + 32, n - 2, ph0, st, 1)
                                 : racacit_mix_4980_loop(sb, ls + wt, ls + out + 32, n - 2, ph0, st, 0);
    /* the registers of the last pass: one more lifted pass gets them ready; what it writes there the last one replaces */
    g[5] = r5; racacit_mix_add(&g[5], 32 * (n - 1));
    for (int i = 0; i < 4; i++) g[6]._u32[i] = 8;
    vst1q_f32(g[10]._f32, ph);
    lifted(ctx);
    g[5] = r5; racacit_mix_add(&g[5], 32 * (n - 1));
    g[6] = r6; racacit_mix_add(&g[6], 0u - 8 * (n - 1));
    ctx->pc = pc;
    g_spu_trampoline_fn = tramp;
}
#else
#define racacit_mix_4c00(ctx) ((void)0)
#define racacit_mix_4cc0(ctx) ((void)0)
#define racacit_mix_5288(ctx) ((void)0)
#define racacit_mix_4980(ctx, lifted) ((void)0)
#endif
#endif /* RACACIT_NATIVE_MIX_H */
