/* racacit_native_mix.h -- 2026-12-24: x86 forms of four hot loops of sub_BFD480_04000, the game's sound mixer (the Android
 * tree has the NEON ones, same name). spu_recomp.c calls them at the start of 0x4980, 0x4C00, 0x4CC0 and 0x5288.
 *
 * The sound runs whatever is on screen: about 2 ms of lane time a frame, a good half of it in these loops. The
 * resampler (0x4980: 8 samples a pass, each 4 neighbours times 4 filter weights) also ends every pass with an indirect
 * branch back to itself: a trip through the drain loop and spu_indirect_branch, which compares the function's bytes in
 * local store each time. Splitting 4 mixed channels into 4 buffers and back (0x4C00, 0x4CC0) is a 4x4 transpose a pass,
 * 0x5288 mixes 16 samples a pass with a moving gain.
 *
 * Each form runs all passes but the last (the resampler: all but the first and the last), puts the registers where the
 * lifted loop would have them at its next pass, and the lifted loop does the rest: every register, the way out and the
 * local store are the same as without it (tests/test_native_mix.c). The float rules are spu_helpers.h's: truncating
 * mode, -0 made +0, and a pass with a result the host cannot represent (spu__xr_inrange) is left to the lifted code, as
 * is everything unexpected: other shuffle constants, ranges that wrap or overlap.
 * The mixer runs with interrupts on nearly all the time, so that alone must not keep the loops out (it did in the first
 * version: the game never took them). The lifted 0x4C00, 0x4CC0 and 0x5288 never look for one; the resampler's jump back
 * does, so it steps aside when one is waiting. One that arrives during its passes is taken after them, microseconds later.
 * RACACIT_NATIVE_MIX=0 turns them off. */
#ifndef RACACIT_NATIVE_MIX_H
#define RACACIT_NATIVE_MIX_H
#if SPU_XR_RZ && SPU_LS_VEC && !SPU_LS_DIAG
#include <stdlib.h>
#include <string.h>
#ifndef RACACIT_MIX_COUNT
#define RACACIT_MIX_COUNT(i) ((void)0)   /* the test counts the calls taken */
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
RM_INL __m128i racacit_mix_rev(__m128i v) { return _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)); }
RM_INL __m128i racacit_mix_ld(const uint8_t* p) { return _mm_loadu_si128((const __m128i*)p); }            /* as in the local store */
RM_INL void racacit_mix_st(uint8_t* p, __m128i v) { _mm_storeu_si128((__m128i*)p, v); }
RM_INL __m128i racacit_mix_get(const u128* r) { return _mm_loadu_si128((const __m128i*)r->_u32); }
RM_INL void racacit_mix_put(u128* r, __m128i v) { _mm_storeu_si128((__m128i*)r->_u32, v); }
RM_INL void racacit_mix_add(u128* r, uint32_t n) { for (int i = 0; i < 4; i++) r->_u32[i] += n; }          /* ai / a with a splat */
RM_INL uint32_t racacit_mix_differs(u128 a, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
{ return (a._u32[0] ^ w0) | (a._u32[1] ^ w1) | (a._u32[2] ^ w2) | (a._u32[3] ^ w3); }
/* a + n in the local store, for a quadword stream (addresses are masked and aligned as spu_ls_read128 does)? */
RM_INL int racacit_mix_span(uint32_t a, uint32_t from, uint32_t len, uint32_t* at)
{
    *at = (a & SPU_LS_MASK & ~15u) + from;
    return *at + len <= (uint32_t)SPU_LS_SIZE;
}
/* an interrupt the drain loop would take at the next transfer (SPU_DRAIN's test)? */
RM_INL int racacit_mix_irq(const spu_context* ctx) { return ctx->int_enable && (ctx->event_status & ctx->event_mask); }
/* any lane of acc (doubled magnitudes) at or above the doubled word lim? */
RM_INL int racacit_mix_over(__m128i acc, uint32_t lim)
{ return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_max_epu32(acc, _mm_set1_epi32((int)lim)), acc)) != 0; }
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
    const __m128i ac0 = _mm_unpacklo_epi32(a, c), ac1 = _mm_unpackhi_epi32(a, c), bd0 = _mm_unpacklo_epi32(b, d), bd1 = _mm_unpackhi_epi32(b, d); \
    const __m128i t0 = _mm_unpacklo_epi32(ac0, bd0), t1 = _mm_unpackhi_epi32(ac0, bd0), t2 = _mm_unpacklo_epi32(ac1, bd1), t3 = _mm_unpackhi_epi32(ac1, bd1)

/* ---- 0x4C00: one buffer of 4 mixed channels (r3) to 4 buffers (r4..r7); r8 = samples left. Loads and stores in the
 * lifted order (it reads one pass ahead), so buffers may overlap. ---- */
static __attribute__((noinline)) void racacit_mix_4c00(spu_context* SPU_RESTRICT ctx)
{
    u128* const g = ctx->gpr;
    const uint32_t left = g[8]._u32[0], n = (left >> 2) - 1;   /* passes done here */
    uint32_t in, o0, o1, o2, o3;
    if ((left & 3u) || left < 12 || left > 65536u || !racacit_mix_on() || !racacit_mix_t44(ctx)
        || !racacit_mix_span(g[3]._u32[0], 64, 64 * n, &in) || !racacit_mix_span(g[4]._u32[0], 16, 16 * n, &o0)
        || !racacit_mix_span(g[5]._u32[0], 16, 16 * n, &o1) || !racacit_mix_span(g[6]._u32[0], 16, 16 * n, &o2)
        || !racacit_mix_span(g[7]._u32[0], 16, 16 * n, &o3))
        return;
    RACACIT_MIX_COUNT(0);
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const uint8_t* p = ls + in;
    uint8_t *q0 = ls + o0, *q1 = ls + o1, *q2 = ls + o2, *q3 = ls + o3;
    __m128i a = racacit_mix_rev(racacit_mix_get(&g[12])), b = racacit_mix_rev(racacit_mix_get(&g[13]));
    __m128i c = racacit_mix_rev(racacit_mix_get(&g[2])), d = racacit_mix_rev(racacit_mix_get(&g[14]));
    for (uint32_t k = 0; k < 16 * n; k += 16, p += 64) {
        RM_T44(a, b, c, d);
        a = racacit_mix_ld(p); b = racacit_mix_ld(p + 16); c = racacit_mix_ld(p + 32); d = racacit_mix_ld(p + 48);
        racacit_mix_st(q0 + k, t0); racacit_mix_st(q2 + k, t2); racacit_mix_st(q1 + k, t1); racacit_mix_st(q3 + k, t3);
    }
    racacit_mix_put(&g[12], racacit_mix_rev(a)); racacit_mix_put(&g[13], racacit_mix_rev(b));
    racacit_mix_put(&g[2], racacit_mix_rev(c)); racacit_mix_put(&g[14], racacit_mix_rev(d));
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
    if ((left & 3u) || left < 12 || left > 65536u || !racacit_mix_on() || !racacit_mix_t44(ctx)
        || !racacit_mix_span(g[3]._u32[0], 16, 16 * n, &i0) || !racacit_mix_span(g[4]._u32[0], 16, 16 * n, &i1)
        || !racacit_mix_span(g[5]._u32[0], 16, 16 * n, &i2) || !racacit_mix_span(g[6]._u32[0], 16, 16 * n, &i3)
        || !racacit_mix_span(g[7]._u32[0], 0, 64 * n, &out))
        return;
    RACACIT_MIX_COUNT(1);
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const uint8_t *p0 = ls + i0, *p1 = ls + i1, *p2 = ls + i2, *p3 = ls + i3;
    uint8_t* q = ls + out;
    __m128i a = racacit_mix_rev(racacit_mix_get(&g[2])), b = racacit_mix_rev(racacit_mix_get(&g[12]));
    __m128i c = racacit_mix_rev(racacit_mix_get(&g[13])), d = racacit_mix_rev(racacit_mix_get(&g[14]));
    for (uint32_t k = 0; k < 16 * n; k += 16, q += 64) {
        RM_T44(a, b, c, d);
        a = racacit_mix_ld(p0 + k); b = racacit_mix_ld(p1 + k); c = racacit_mix_ld(p2 + k); d = racacit_mix_ld(p3 + k);
        racacit_mix_st(q, t0); racacit_mix_st(q + 32, t2); racacit_mix_st(q + 16, t1); racacit_mix_st(q + 48, t3);
    }
    racacit_mix_put(&g[2], racacit_mix_rev(a)); racacit_mix_put(&g[12], racacit_mix_rev(b));
    racacit_mix_put(&g[13], racacit_mix_rev(c)); racacit_mix_put(&g[14], racacit_mix_rev(d));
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
    if ((left & 63u) || left < 128 || left > (uint32_t)SPU_LS_SIZE || !racacit_mix_on() || !spu__xr_on()
        || ((g[18]._u32[0] ^ (fr + 16)) | (g[23]._u32[0] ^ (fr + 32)) | (g[27]._u32[0] ^ (fr + 48))
            | (g[20]._u32[0] ^ (to + 16)) | (g[24]._u32[0] ^ (to + 32)) | (g[29]._u32[0] ^ (to + 48)))
        || !racacit_mix_span(fr - left, 0, 64 * n, &in) || !racacit_mix_span(to - left - 64, 0, 64 * n + 64, &out))
        return;
    const __m128i st = racacit_mix_get(&g[2]);
    __m128i g0 = racacit_mix_get(&g[10]), g1 = racacit_mix_get(&g[12]), g2 = racacit_mix_get(&g[14]), g3 = racacit_mix_get(&g[11]);
    {   /* gains and step below 2^64: the gains stay in range however often the step is added */
#define RM_M2(v) _mm_add_epi32(v, v)
        const __m128i x = _mm_max_epu32(_mm_max_epu32(RM_M2(g0), RM_M2(g1)), _mm_max_epu32(RM_M2(g2), RM_M2(g3)));
        if (racacit_mix_over(_mm_max_epu32(x, RM_M2(st)), 2u * 0x5F800000u)) return;
    }
    RACACIT_MIX_COUNT(2);
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const uint8_t* p = ls + in;
    uint8_t* q = ls + out;                                      /* the pass before r8: stores go to q, loads to q + 64 */
    __m128i a0 = racacit_mix_get(&g[17]), a1 = racacit_mix_get(&g[19]), a2 = racacit_mix_get(&g[21]), a3 = racacit_mix_get(&g[22]);
    __m128i b0 = racacit_mix_get(&g[25]), b1 = racacit_mix_get(&g[26]), b2 = racacit_mix_get(&g[28]), b3 = racacit_mix_get(&g[30]);
    uint32_t k = 0;
#define RM_LDF(p) racacit_mix_rev(racacit_mix_ld(p))
#define RM_ADD(a, b) spu__xr_pz(_mm_castps_si128(_mm_add_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(b))))
    for (; k < n; k++, p += 64, q += 64) {
        const __m128i r0 = spu__xr_fma_raw(a0, g0, b0, 0, 0), r1 = spu__xr_fma_raw(a1, g1, b1, 0, 0);
        const __m128i r2 = spu__xr_fma_raw(a2, g2, b2, 0, 0), r3 = spu__xr_fma_raw(a3, g3, b3, 0, 0);
        if (__builtin_expect(racacit_mix_over(_mm_max_epu32(_mm_max_epu32(RM_M2(r0), RM_M2(r1)), _mm_max_epu32(RM_M2(r2), RM_M2(r3))),
                                              2u * 0x7F7FFFFFu), 0))
            break;                                              /* this pass and the rest as lifted */
        a0 = RM_LDF(p); a1 = RM_LDF(p + 16); a2 = RM_LDF(p + 32); a3 = RM_LDF(p + 48);
        b0 = RM_LDF(q + 64); b1 = RM_LDF(q + 80); b2 = RM_LDF(q + 96); b3 = RM_LDF(q + 112);
        g0 = RM_ADD(g0, st); g1 = RM_ADD(g1, st); g2 = RM_ADD(g2, st); g3 = RM_ADD(g3, st);
        racacit_mix_st(q, racacit_mix_rev(spu__xr_pz(r0))); racacit_mix_st(q + 16, racacit_mix_rev(spu__xr_pz(r1)));
        racacit_mix_st(q + 32, racacit_mix_rev(spu__xr_pz(r2))); racacit_mix_st(q + 48, racacit_mix_rev(spu__xr_pz(r3)));
    }
    racacit_mix_put(&g[17], a0); racacit_mix_put(&g[19], a1); racacit_mix_put(&g[21], a2); racacit_mix_put(&g[22], a3);
    racacit_mix_put(&g[25], b0); racacit_mix_put(&g[26], b1); racacit_mix_put(&g[28], b2); racacit_mix_put(&g[30], b3);
    racacit_mix_put(&g[10], g0); racacit_mix_put(&g[12], g1); racacit_mix_put(&g[14], g2); racacit_mix_put(&g[11], g3);
    racacit_mix_add(&g[8], 64 * k);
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

RM_INL __m128 racacit_mix_tap(const uint8_t* sb, const uint8_t* wt, uint32_t v, __m128i* acc)   /* sample * weights for the 20.12 phase v */
{
    const __m128 r = _mm_mul_ps(_mm_castsi128_ps(RM_LDF(wt + (v & 0xFF0u))), _mm_castsi128_ps(RM_LDF(sb + 4u * (size_t)(v >> 12))));
    *acc = _mm_max_epu32(*acc, RM_M2(_mm_castps_si128(r)));
    return r;
}
RM_INL __m128i racacit_mix_4out(const uint8_t* sb, const uint8_t* wt, __m128i ph, __m128i* acc)
{
    const __m128i v = _mm_cvttps_epi32(_mm_mul_ps(_mm_castsi128_ps(ph), _mm_set1_ps(4096.0f)));
    const uint64_t v01 = (uint64_t)_mm_cvtsi128_si64(v), v23 = (uint64_t)_mm_extract_epi64(v, 1);
    const __m128 p0 = racacit_mix_tap(sb, wt, (uint32_t)v01, acc), p1 = racacit_mix_tap(sb, wt, (uint32_t)(v01 >> 32), acc);
    const __m128 p2 = racacit_mix_tap(sb, wt, (uint32_t)v23, acc), p3 = racacit_mix_tap(sb, wt, (uint32_t)(v23 >> 32), acc);
    const __m128 s01 = _mm_add_ps(_mm_movelh_ps(p0, p1), _mm_movehl_ps(p1, p0));    /* 0 + 2 and 1 + 3 of the first two */
    const __m128 s23 = _mm_add_ps(_mm_movelh_ps(p2, p3), _mm_movehl_ps(p3, p2));
    const __m128 sum = _mm_add_ps(_mm_shuffle_ps(s01, s23, 0x88), _mm_shuffle_ps(s01, s23, 0xDD));
    return racacit_mix_rev(spu__xr_pz(_mm_castps_si128(sum)));
}
static __attribute__((noinline)) void racacit_mix_4980(spu_context* SPU_RESTRICT ctx, racacit_mix_fn* lifted)
{
    u128* const g = ctx->gpr;
    const uint32_t left = g[6]._u32[0], n = left >> 3;          /* passes in all; 1 .. n - 2 are done here */
    if ((left & 7u) || n < 5 || n > 4096 || racacit_mix_irq(ctx) || !racacit_mix_on() || !spu__xr_on()) return;
    const uint32_t loop = (0x4980u + ctx->ls_delta + (uint32_t)ctx->reloc_delta) & SPU_LS_MASK, at = g[4]._u32[0], r11 = (at & 15u) << 2;
    const uint32_t pt = g[13]._u32[0] & SPU_LS_MASK, wt = g[22]._u32[0] & SPU_LS_MASK;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    if ((g[35]._u32[0] & SPU_LS_MASK) != loop || (g[0]._u32[0] & SPU_LS_MASK) == loop || (at & 3u)
        || racacit_mix_differs(g[11], r11, r11, r11, r11) || ((pt | wt) & 15u) || pt + 64 > (uint32_t)SPU_LS_SIZE || wt + 4096 > (uint32_t)SPU_LS_SIZE
        || memcmp(ls + pt, s_racacit_mix_4980p, 64))
        return;
    for (int i = 0; i < 7; i++) if (memcmp(&g[s_racacit_mix_4980r[i]], s_racacit_mix_4980k[i], 16)) return;
    /* the phases go up, stay below 2^17 (so 20.12 holds them), and the samples and the output stay in the local store */
    float lo = g[10]._f32[0], hi = lo, step = 0.0f;
    for (int i = 0; i < 4; i++) {
        const float p = g[10]._f32[i], s = g[2]._f32[i];
        if (g[10]._u32[i] >= 0x48000000u || g[2]._u32[i] >= 0x48000000u) return;   /* 0 <= both < 2^17, and no -0 */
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
    const uint32_t pc = (uint32_t)ctx->pc;
    void (*const tramp)(spu_context*) = g_spu_trampoline_fn;
    const u128 r5 = g[5], r6 = g[6];
    __m128i ph = racacit_mix_get(&g[10]);
    const __m128i st = racacit_mix_get(&g[2]);
    /* the first pass (its samples are in registers already): one pass of the lifted loop */
    for (int i = 0; i < 4; i++) g[6]._u32[i] = 8;
    lifted(ctx);
    const uint8_t* const sb = ls + in - 4 * (size_t)i0;
    const uint8_t* const wp = ls + wt;
    uint32_t k = 1;
    for (uint8_t* q = ls + out + 32; k < n - 1; k++, q += 32) {
        __m128i acc = _mm_setzero_si128();
        const __m128i ph2 = RM_ADD(ph, st);
        const __m128i a = racacit_mix_4out(sb, wp, ph, &acc), b = racacit_mix_4out(sb, wp, ph2, &acc);
        if (__builtin_expect(racacit_mix_over(acc, 2u * 0x71800000u), 0)) break;   /* a product of 2^100 or more, or not a number here */
        ph = RM_ADD(ph2, st);
        racacit_mix_st(q, a);
        racacit_mix_st(q + 16, b);
    }
    /* k passes are done. The registers of the next one: one more lifted pass gets them ready; what it writes there
     * that pass replaces */
    g[5] = r5; racacit_mix_add(&g[5], 32 * k);
    for (int i = 0; i < 4; i++) g[6]._u32[i] = 8;
    racacit_mix_put(&g[10], ph);
    lifted(ctx);
    g[5] = r5; racacit_mix_add(&g[5], 32 * k);
    g[6] = r6; racacit_mix_add(&g[6], 0u - 8 * k);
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
