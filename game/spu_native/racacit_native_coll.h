/* racacit_native_coll.h -- 2026-12-24: x86 forms of the two loops job_B8A980 spends most of its time in, the job that
 * tests what the broad search (racacit_native_broad.h) found. spu_recomp.c calls them at the start of the functions.
 *
 *   0x120  packed points, 8 in 48 bytes, to 16 bytes each: x y z moved by a matrix and one word that says on which
 *          sides of a box the point lies
 *   0x380  triangles by the numbers of their points: 48 bytes each, those that are kept one after the other. A triangle
 *          is kept if its material passes and its points are not all on the same outer side of the box. Returns how many.
 *
 * What is the same as lifted: every byte of local store, r3, pc and the way out (tests/test_native_coll.c). No caller
 * reads another register these functions leave behind.
 *
 * The lifted loops read ahead of what they write. The forms do one group after the other, which gives the same only
 * while nothing is written where something is still to be read; if that is so is looked at first. The caller of 0x380
 * asks for as many triangles as fit if some are dropped, so there the place is also watched during the run: before the
 * first write that would go too far the lifted code takes over from the start, and finds all it reads as it was.
 * The Android version has the same idea in its own form. RACACIT_NATIVE_COLL=0 turns these forms off. */
#ifndef RACACIT_NATIVE_COLL_H
#define RACACIT_NATIVE_COLL_H
#if SPU_XR_RZ && SPU_LS_VEC && !SPU_LS_DIAG
#include <stdlib.h>
#include <string.h>
#ifndef RACACIT_COLL_COUNT
#define RACACIT_COLL_COUNT(i) ((void)0)    /* the test counts the calls taken */
#endif
#if defined(RACACIT_COLL_SWITCH)
#define racacit_coll_on() (RACACIT_COLL_SWITCH)               /* the test turns them on and off */
#else
static int racacit_coll_on(void)
{
    static int s_on = -1;
    int v = __atomic_load_n(&s_on, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0, 0)) {
        const char* e = getenv("RACACIT_NATIVE_COLL");
        v = (e && e[0] == '0') ? 0 : 1;
        __atomic_store_n(&s_on, v, __ATOMIC_RELAXED);
    }
    return v;
}
#endif
#define RC_INL static inline __attribute__((always_inline))
#define RC_FN static __attribute__((noinline))
#define RC_LS ((uint32_t)SPU_LS_SIZE)
/* an interrupt the lifted loops would take at their next pass? */
RC_INL int racacit_coll_ok(const spu_context* ctx) { return !(ctx->int_enable && (ctx->event_status & ctx->event_mask)) && racacit_coll_on(); }
RC_INL __m128i racacit_coll_ld(const uint8_t* p) { return _mm_loadu_si128((const __m128i*)p); }             /* as in the local store */
RC_INL void racacit_coll_st(uint8_t* p, __m128i v) { _mm_storeu_si128((__m128i*)p, v); }
RC_INL __m128i racacit_coll_reg(const u128* r) { return _mm_loadu_si128((const __m128i*)r->_u32); }         /* word 0 in lane 0 */
RC_INL uint32_t racacit_coll_32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* the job's tables, 0x10B00 to 0x10BBF */
static const uint8_t s_racacit_coll_tab[0xC0] = {
    0x02,0x03,0x80,0x80,0x06,0x07,0x80,0x80,0x0a,0x0b,0x80,0x80,0x0e,0x0f,0x80,0x80, 0x00,0x11,0x02,0x13,0x04,0x15,0x06,0x17,0x08,0x19,0x0a,0x1b,0x0c,0x1d,0x0e,0x1f,
    0x00,0x01,0x12,0x13,0x04,0x05,0x16,0x17,0x08,0x09,0x1a,0x1b,0x0c,0x0d,0x1e,0x1f, 0x00,0x01,0x02,0x03,0x10,0x11,0x12,0x13,0x04,0x05,0x06,0x07,0x14,0x15,0x16,0x17,
    0x08,0x09,0x0a,0x0b,0x18,0x19,0x1a,0x1b,0x0c,0x0d,0x0e,0x0f,0x1c,0x1d,0x1e,0x1f, 0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x10,0x11,0x12,0x13,
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x14,0x15,0x16,0x17, 0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x18,0x19,0x1a,0x1b,
    0x00,0x00,0x10,0x10,0x04,0x04,0x11,0x11,0x08,0x08,0x12,0x12,0x0c,0x0c,0x13,0x13, 0x02,0x03,0x10,0x12,0x02,0x03,0x10,0x12,0x02,0x03,0x10,0x12,0x02,0x03,0x10,0x12,
    0x80,0x03,0x11,0x13,0x80,0x03,0x11,0x13,0x80,0x03,0x11,0x13,0x80,0x03,0x11,0x13, 0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x03 };

/* ---- 0x120: r5 points (rounded up to 8) at r4: 8 times x, y, z as 16-bit numbers; the 1st, 3rd, 5th, 7th of a group
 * come out first. r6 = the matrix, r7 and r8 = the box; r3 = output. The lifted code turns the pair of numbers in a word
 * into a float as one number, so a trace of the 2nd is in the 1st: kept.
 *
 * The same operations in the same order as lifted, so the same rounding. Below 2^60 no number of the matrix leads out of
 * the range of the host's floats; with a larger one the lifted code runs. ---- */
#if defined(__AVX2__) && defined(__FMA__)
#define RC_AT 8
typedef __m256 rc_v;
RC_INL rc_v rc_all(__m128 v) { return _mm256_set_m128(v, v); }
RC_INL rc_v rc_mad(rc_v a, rc_v b, rc_v c) { return _mm256_fmadd_ps(a, b, c); }
RC_INL rc_v rc_gt(rc_v a, rc_v b, uint32_t m) { return _mm256_and_ps(_mm256_cmp_ps(a, b, _CMP_GT_OQ), _mm256_castsi256_ps(_mm256_set1_epi32((int)m))); }
RC_INL rc_v rc_or(rc_v a, rc_v b) { return _mm256_or_ps(a, b); }
RC_INL rc_v rc_num(const uint8_t* p, int half)
{
    (void)half;
    const __m256i q = _mm256_broadcastsi128_si256(racacit_coll_ld(p));
    const __m256i h = _mm256_shuffle_epi8(q, _mm256_setr_epi8(1, 0, -1, -1, 5, 4, -1, -1, 9, 8, -1, -1, 13, 12, -1, -1, 3, 2, -1, -1, 7, 6, -1, -1, 11, 10, -1, -1, 15, 14, -1, -1));
    const __m256i l = _mm256_shuffle_epi8(q, _mm256_setr_epi8(3, 2, -1, -1, 7, 6, -1, -1, 11, 10, -1, -1, 15, 14, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1));
    return _mm256_fmadd_ps(_mm256_cvtepi32_ps(h), _mm256_set1_ps(0x1p-10f), _mm256_mul_ps(_mm256_cvtepi32_ps(l), _mm256_set1_ps(0x1p-26f)));
}
RC_INL void rc_out(uint8_t* q, rc_v x, rc_v y, rc_v z, rc_v f)
{
    const __m256i turn = _mm256_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 12, 13, 14, 15, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 12, 13, 14, 15);
    const rc_v a = _mm256_unpacklo_ps(x, z), b = _mm256_unpacklo_ps(y, f), c = _mm256_unpackhi_ps(x, z), d = _mm256_unpackhi_ps(y, f);
    const __m256i v0 = _mm256_shuffle_epi8(_mm256_castps_si256(_mm256_unpacklo_ps(a, b)), turn), v1 = _mm256_shuffle_epi8(_mm256_castps_si256(_mm256_unpackhi_ps(a, b)), turn);
    const __m256i v2 = _mm256_shuffle_epi8(_mm256_castps_si256(_mm256_unpacklo_ps(c, d)), turn), v3 = _mm256_shuffle_epi8(_mm256_castps_si256(_mm256_unpackhi_ps(c, d)), turn);
    _mm256_storeu_si256((__m256i*)q, _mm256_permute2x128_si256(v0, v1, 0x20));
    _mm256_storeu_si256((__m256i*)(q + 32), _mm256_permute2x128_si256(v2, v3, 0x20));
    _mm256_storeu_si256((__m256i*)(q + 64), _mm256_permute2x128_si256(v0, v1, 0x31));
    _mm256_storeu_si256((__m256i*)(q + 96), _mm256_permute2x128_si256(v2, v3, 0x31));
}
/* -0 made +0, as the lifted operations do */
RC_INL rc_v rc_pz(rc_v a) { const __m256i s = _mm256_castps_si256(a); return _mm256_castsi256_ps(_mm256_andnot_si256(_mm256_cmpeq_epi32(s, _mm256_set1_epi32((int)0x80000000u)), s)); }
#else
#define RC_AT 4
typedef __m128 rc_v;
RC_INL rc_v rc_all(__m128 v) { return v; }
RC_INL rc_v rc_mad(rc_v a, rc_v b, rc_v c) { return _mm_castsi128_ps(spu__xr_fma_raw(_mm_castps_si128(a), _mm_castps_si128(b), _mm_castps_si128(c), 0, 0)); }
RC_INL rc_v rc_gt(rc_v a, rc_v b, uint32_t m) { return _mm_and_ps(_mm_cmpgt_ps(a, b), _mm_castsi128_ps(_mm_set1_epi32((int)m))); }
RC_INL rc_v rc_or(rc_v a, rc_v b) { return _mm_or_ps(a, b); }
RC_INL rc_v rc_num(const uint8_t* p, int half)
{
    const __m128i q = racacit_coll_ld(p), l = _mm_shuffle_epi8(q, _mm_setr_epi8(3, 2, -1, -1, 7, 6, -1, -1, 11, 10, -1, -1, 15, 14, -1, -1));
    if (half) return _mm_mul_ps(_mm_cvtepi32_ps(l), _mm_set1_ps(0x1p-10f));
    const __m128i h = _mm_shuffle_epi8(q, _mm_setr_epi8(1, 0, -1, -1, 5, 4, -1, -1, 9, 8, -1, -1, 13, 12, -1, -1));
    return _mm_add_ps(_mm_mul_ps(_mm_cvtepi32_ps(h), _mm_set1_ps(0x1p-10f)), _mm_mul_ps(_mm_cvtepi32_ps(l), _mm_set1_ps(0x1p-26f)));
}
RC_INL void rc_out(uint8_t* q, rc_v x, rc_v y, rc_v z, rc_v f)
{
    const __m128i turn = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 12, 13, 14, 15);
    const rc_v a = _mm_unpacklo_ps(x, z), b = _mm_unpacklo_ps(y, f), c = _mm_unpackhi_ps(x, z), d = _mm_unpackhi_ps(y, f);
    racacit_coll_st(q, _mm_shuffle_epi8(_mm_castps_si128(_mm_unpacklo_ps(a, b)), turn));
    racacit_coll_st(q + 16, _mm_shuffle_epi8(_mm_castps_si128(_mm_unpackhi_ps(a, b)), turn));
    racacit_coll_st(q + 32, _mm_shuffle_epi8(_mm_castps_si128(_mm_unpacklo_ps(c, d)), turn));
    racacit_coll_st(q + 48, _mm_shuffle_epi8(_mm_castps_si128(_mm_unpackhi_ps(c, d)), turn));
}
RC_INL rc_v rc_pz(rc_v a) { return _mm_castsi128_ps(spu__xr_pz(_mm_castps_si128(a))); }
#endif
/* one side of the box: beyond the host's floats the SPU has larger numbers; to a point they are the same as the largest */
RC_INL rc_v rc_side(uint32_t w)
{
    const uint32_t m = w & 0x7FFFFFFFu;
    return rc_all(_mm_castsi128_ps(_mm_set1_epi32((int)((w & 0x80000000u) | (m < 0x7F7FFFFFu ? m : 0x7F7FFFFFu)))));
}
RC_FN int racacit_coll_120(spu_context* SPU_RESTRICT ctx)
{
    const u128* const g = ctx->gpr;
    const uint32_t cnt = g[5]._u32[0], n = (cnt + 7) >> 3;
    const uint32_t out = g[3]._u32[0] & SPU_LS_MASK, in = g[4]._u32[0] & SPU_LS_MASK, mat = g[6]._u32[0] & SPU_LS_MASK;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    if (!racacit_coll_ok(ctx) || !spu__xr_on() || cnt - 1 >= 16384 || ((out | in | mat) & 15u) || out + 128 * n > RC_LS || in + 48 * n > RC_LS || mat + 64 > RC_LS
        || !(in + 48 * n <= out || out + 80 * (n - 1) <= in) || memcmp(ls + 0x10B00, s_racacit_coll_tab, 0x50))
        return 0;
    const __m128i big = _mm_set1_epi32((int)0xBB000000u);                    /* the bits of 2^60, doubled: no sign */
    __m128i m = big;
    __m128 row[4];
    for (int i = 0; i < 4; i++) {
        const __m128i r = _mm_shuffle_epi8(racacit_coll_ld(ls + mat + 16 * i), _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, -1, -1, -1, -1));
        row[i] = _mm_castsi128_ps(r);
        m = _mm_max_epu32(m, _mm_add_epi32(r, r));
    }
    if (_mm_movemask_epi8(_mm_cmpeq_epi32(m, big)) != 0xFFFF) return 0;
    RACACIT_COLL_COUNT(0);
#define RC_M(i, j) const rc_v m##i##j = rc_all(_mm_shuffle_ps(row[i], row[i], (j) * 0x55))
    RC_M(0, 0); RC_M(0, 1); RC_M(0, 2); RC_M(1, 0); RC_M(1, 1); RC_M(1, 2); RC_M(2, 0); RC_M(2, 1); RC_M(2, 2); RC_M(3, 0); RC_M(3, 1); RC_M(3, 2);
#undef RC_M
    const rc_v lx = rc_side(g[7]._u32[0]), ly = rc_side(g[7]._u32[1]), lz = rc_side(g[7]._u32[2]);
    const rc_v hx = rc_side(g[8]._u32[0]), hy = rc_side(g[8]._u32[1]), hz = rc_side(g[8]._u32[2]);
    const uint8_t* p = ls + in;
    uint8_t* q = ls + out;
    for (uint32_t k = 0; k < n; k++, p += 48) {
#if RC_AT == 4
        rc_v part[2][4];                                                      /* all 8 read before the first is written */
#endif
        for (int half = 0; half < 8 / RC_AT; half++) {
            const rc_v a = rc_num(p, half), b = rc_num(p + 16, half), c = rc_num(p + 32, half);
            const rc_v x = rc_pz(rc_mad(c, m20, rc_mad(b, m10, rc_mad(a, m00, m30))));
            const rc_v y = rc_pz(rc_mad(c, m21, rc_mad(b, m11, rc_mad(a, m01, m31))));
            const rc_v z = rc_pz(rc_mad(c, m22, rc_mad(b, m12, rc_mad(a, m02, m32))));
            /* a byte an axis, z twice: the high half says below the box, the low one above */
            const rc_v f = rc_or(rc_or(rc_or(rc_gt(lx, x, 0xF0u), rc_gt(x, hx, 0x0Fu)), rc_or(rc_gt(ly, y, 0xF000u), rc_gt(y, hy, 0x0F00u))),
                                 rc_or(rc_gt(lz, z, 0xF0F00000u), rc_gt(z, hz, 0x0F0F0000u)));
#if RC_AT == 4
            part[half][0] = x; part[half][1] = y; part[half][2] = z; part[half][3] = f;
#else
            rc_out(q, x, y, z, f); q += 128;
#endif
        }
#if RC_AT == 4
        for (int half = 0; half < 2; half++, q += 64) rc_out(q, part[half][0], part[half][1], part[half][2], part[half][3]);
#endif
    }
    _mm_storeu_si128((__m128i*)ctx->gpr[3]._u32, _mm_add_epi32(racacit_coll_reg(&g[3]), _mm_set1_epi32((int)(128 * n))));
    return 1;
}

/* ---- 0x380: r5 triangles (rounded up to 4) at r4, a word each: a material number's top bits and three point numbers of 9
 * bits; r6 = the points (16 bytes each), r7 = a byte a triangle, r8 and r9 = what the material has to be, r10 = the
 * other way round; r3 = output. ---- */
/* Which bytes of the 4 words (a) and of the 16 bytes at r7 (b) are looked at, by the group's number modulo 8. The job
 * counts these places up and lets them wrap at 32, so in every other 4 groups it takes the words' own bytes: kept. */
#define RC_A(i) (i), (i), -1, -1, (i) + 4, (i) + 4, -1, -1, (i) + 8, (i) + 8, -1, -1, (i) + 12, (i) + 12, -1, -1
#define RC_B(i) -1, -1, (i), (i), -1, -1, (i) + 1, (i) + 1, -1, -1, (i) + 2, (i) + 2, -1, -1, (i) + 3, (i) + 3
#define RC_C(i) 0, 0, (i), (i), 4, 4, (i) + 1, (i) + 1, 8, 8, (i) + 2, (i) + 2, 12, 12, (i) + 3, (i) + 3
#define RC_N -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1
static const int8_t s_racacit_coll_a[8][16] = { { RC_A(0) }, { RC_A(0) }, { RC_A(0) }, { RC_A(0) }, { RC_C(0) }, { RC_C(4) }, { RC_C(8) }, { RC_C(12) } };
static const int8_t s_racacit_coll_b[8][16] = { { RC_B(0) }, { RC_B(4) }, { RC_B(8) }, { RC_B(12) }, { RC_N }, { RC_N }, { RC_N }, { RC_N } };
#undef RC_A
#undef RC_B
#undef RC_C
#undef RC_N
/* lowered to where a range that is read begins, if it reaches past the first place written */
RC_INL uint32_t racacit_coll_limit(uint32_t lim, uint32_t out, uint32_t lo, uint32_t hi) { const uint32_t a = lo > out ? lo : out; return hi > out && a < lim ? a : lim; }
RC_FN int racacit_coll_380(spu_context* SPU_RESTRICT ctx)
{
    const u128* const g = ctx->gpr;
    const uint32_t cnt = g[5]._u32[0], n = (cnt + 3) >> 2;
    const uint32_t out = g[3]._u32[0] & SPU_LS_MASK, tri = g[4]._u32[0] & SPU_LS_MASK, pts = g[6]._u32[0] & SPU_LS_MASK, kind = g[7]._u32[0] & SPU_LS_MASK;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    if (!racacit_coll_ok(ctx) || cnt - 1 >= 16384 || ((out | tri | pts) & 15u) || tri + 16 * n > RC_LS || kind + 4 * n + 16 > RC_LS
        || memcmp(ls + 0x10B40, s_racacit_coll_tab + 0x40, 0x80))
        return 0;
    /* the last point any triangle has */
    const __m128i rev = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12), nine = _mm_set1_epi32(0x1FF0);
    __m128i most = _mm_setzero_si128();
    for (uint32_t k = 0; k < n; k++) {
        const __m128i w = _mm_shuffle_epi8(racacit_coll_ld(ls + tri + 16 * k), rev);
        most = _mm_max_epi32(most, _mm_max_epi32(_mm_and_si128(_mm_srli_epi32(w, 14), nine), _mm_max_epi32(_mm_and_si128(_mm_srli_epi32(w, 5), nine), _mm_and_si128(_mm_slli_epi32(w, 4), nine))));
    }
    most = _mm_max_epi32(most, _mm_shuffle_epi32(most, 0x4E));
    const uint32_t end = pts + (uint32_t)_mm_cvtsi128_si32(_mm_max_epi32(most, _mm_shuffle_epi32(most, 0xB1))) + 16;
    if (end > RC_LS) return 0;
    /* nothing is written from here on */
    uint32_t lim = racacit_coll_limit(RC_LS, out, 0x10B40, 0x10BC0);
    lim = racacit_coll_limit(lim, out, tri, tri + 16 * n);
    lim = racacit_coll_limit(lim, out, kind & ~15u, ((kind + 4 * (n - 1)) & ~15u) + 16);
    lim = racacit_coll_limit(lim, out, pts, end);
    /* the two bytes looked at and what they have to be: from the low half of 8 * r8 and from r9 */
    const uint32_t r8 = g[8]._u32[0] << 3, r9 = g[9]._u32[0];
    const __m128i mask = _mm_set1_epi32((int)((r8 >> 8 & 255u) | (r8 & 255u) << 8 | (r9 >> 24) << 16 | (r9 >> 8 & 255u) << 24));
    const __m128i want = _mm_set1_epi32((int)((r8 & 255u) << 8 | (r9 >> 16 & 255u) << 16 | (r9 & 255u) << 24));
    const __m128i yes = _mm_set1_epi32(0x00FFFFFF);                           /* the first three equal, the last one not */
    const uint32_t sa = g[10]._u32[0] ? 0 : 9, sb = 9 - sa;                    /* which point comes second */
    const uint8_t* const pt = ls + pts;
    uint8_t* p = ls + out;
    const uint8_t* const stop = ls + lim;
    uint32_t kept = 0;
    for (uint32_t k = 0; k < n; k++) {
        const uint8_t* const at = ls + tri + 16 * k;
        const __m128i two = _mm_or_si128(_mm_shuffle_epi8(racacit_coll_ld(at), _mm_loadu_si128((const __m128i*)s_racacit_coll_a[k & 7])),
                                         _mm_shuffle_epi8(racacit_coll_ld(ls + ((kind + 4 * k) & ~15u)), _mm_loadu_si128((const __m128i*)s_racacit_coll_b[k & 7])));
        const uint32_t pass = (uint32_t)_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_cmpeq_epi8(_mm_and_si128(two, mask), want), yes)));
        for (uint32_t i = 0; i < 4; i++) {
            if (__builtin_expect(stop - p < 48, 0)) return 0;
            const uint32_t raw = racacit_coll_32(at + 4 * i), w = __builtin_bswap32(raw);
            const __m128i a = racacit_coll_ld(pt + (w >> 14 & 0x1FF0u)), b = racacit_coll_ld(pt + (w << 4 >> sa & 0x1FF0u)), c = racacit_coll_ld(pt + (w << 4 >> sb & 0x1FF0u));
            const uint32_t side = (uint32_t)_mm_extract_epi32(_mm_and_si128(a, _mm_and_si128(b, c)), 3);
            racacit_coll_st(p, _mm_insert_epi32(c, (int)__builtin_bswap32(4 * k + i), 3));
            racacit_coll_st(p + 16, _mm_insert_epi32(b, (int)raw, 3));
            racacit_coll_st(p + 32, a);
            const uint32_t keep = pass >> i & (side == 0);
            p += 48 * keep; kept += keep;
        }
    }
    RACACIT_COLL_COUNT(1);
    _mm_storeu_si128((__m128i*)ctx->gpr[3]._u32, _mm_srli_epi32(_mm_add_epi32(racacit_coll_reg(&g[3]), _mm_set1_epi32((int)(kept * 0x100030u))), 20));
    return 1;
}
#undef RC_INL
#undef RC_FN
#undef RC_LS
#undef RC_AT
#else
#define racacit_coll_120(ctx) 0
#define racacit_coll_380(ctx) 0
#endif
#endif /* RACACIT_NATIVE_COLL_H */
