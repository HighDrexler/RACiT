/* racacit_native_cull.h -- 2026-12-24: x86 forms of the two hot loops of job_AFA200, the game's triangle culler (the
 * Android tree has the NEON ones, same name). spu_recomp.c calls them at the start of 0x120 and 0x3D0.
 *
 * 0x120 transforms vertices and makes their clip codes, 0x3D0 drops the triangles that face away or lie outside one
 * plane and packs the indices of the rest. Both loops are pipelined for the SPU's 128 registers: lifted one to one they
 * keep some 60 values alive across a pass, and an x86 processor has 16 registers to hold them. The job's shuffle tables
 * only gather halfwords and swap lanes, so here the vertices are read and transposed directly, in the order of the
 * triangles, and the kept indices packed 2 triangles at a time. The arithmetic is the same operation for operation.
 *
 * What is the same as lifted: every byte of local store, r3, pc and the way out (tests/test_native_cull.c). The other
 * registers the lifted loops leave behind are not made: neither caller reads one before writing it.
 *
 * The lifted code runs instead whenever something is not as expected: interrupts on, other tables, ranges that wrap or
 * overlap (it reads up to 3 groups ahead of its writes), or numbers large enough that a result could leave the host's
 * float range (spu_helpers.h, spu__xr_inrange). RACACIT_NATIVE_CULL=0 turns these forms off. */
#ifndef RACACIT_NATIVE_CULL_H
#define RACACIT_NATIVE_CULL_H
#if SPU_XR_RZ && SPU_LS_VEC && !SPU_LS_DIAG
#include <stdlib.h>
#include <string.h>
#ifndef RACACIT_CULL_COUNT
#define RACACIT_CULL_COUNT(i) ((void)0)   /* the test counts the calls taken */
#endif
#if defined(RACACIT_CULL_SWITCH)
#define racacit_cull_on() (RACACIT_CULL_SWITCH)               /* the test turns them on and off */
#else
static int racacit_cull_on(void)
{
    static int s_on = -1;
    int v = __atomic_load_n(&s_on, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0, 0)) {
        const char* e = getenv("RACACIT_NATIVE_CULL");
        v = (e && e[0] == '0') ? 0 : 1;
        __atomic_store_n(&s_on, v, __ATOMIC_RELAXED);
    }
    return v;
}
#endif
#define RC_INL static inline __attribute__((always_inline))
#if defined(__AVX2__) && defined(__FMA__)
#define RC_WIDE 1
#else
#define RC_WIDE 0
#endif

/* The quadwords [lo, hi) of the local store touched at a + [0, span]; 0 when they wrap. */
RC_INL int racacit_cull_span(uint32_t a, uint32_t span, uint32_t* lo, uint32_t* hi)
{
    a &= SPU_LS_MASK;
    *lo = a & ~15u;
    *hi = ((a + span) & ~15u) + 16u;
    return *hi <= (uint32_t)SPU_LS_SIZE;
}
RC_INL int racacit_cull_same(const uint8_t* ls, uint32_t a, const uint8_t* want, uint32_t len) { return memcmp(ls + a, want, len) == 0; }

/* 0x120's unpack patterns for r3 & 12 = 0, 4, 8, 12 (vertices 20 bytes apart, x y z in the first 6), then 0x1C80. */
static const uint8_t s_racacit_c120_pat[4][0x60] = {
 { 0x00,0x01,0x02,0x03,0x04,0x05,0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x80,0x80,0x80,0x80, 0x04,0x05,0x06,0x07,0x08,0x09,0x1c,0x1d,0x1e,0x1f,0x80,0x80,0x80,0x80,0x80,0x80,
   0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x10,0x11,0x80,0x80, 0x00,0x01,0x80,0x80,0x10,0x11,0x80,0x80,0x06,0x07,0x80,0x80,0x16,0x17,0x80,0x80,
   0x02,0x03,0x80,0x80,0x12,0x13,0x80,0x80,0x08,0x09,0x80,0x80,0x18,0x19,0x80,0x80, 0x04,0x05,0x80,0x80,0x14,0x15,0x80,0x80,0x0a,0x0b,0x80,0x80,0x0c,0x0d,0x80,0x80 },
 { 0x04,0x05,0x06,0x07,0x08,0x09,0x1c,0x1d,0x1e,0x1f,0x80,0x80,0x80,0x80,0x80,0x80, 0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x10,0x11,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,
   0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x10,0x11,0x12,0x13,0x14,0x15, 0x00,0x01,0x80,0x80,0x10,0x11,0x80,0x80,0x06,0x07,0x80,0x80,0x0a,0x0b,0x80,0x80,
   0x02,0x03,0x80,0x80,0x12,0x13,0x80,0x80,0x08,0x09,0x80,0x80,0x0c,0x0d,0x80,0x80, 0x04,0x05,0x80,0x80,0x14,0x15,0x80,0x80,0x16,0x17,0x80,0x80,0x0e,0x0f,0x80,0x80 },
 { 0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x10,0x11,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80, 0x0c,0x0d,0x0e,0x0f,0x10,0x11,0x12,0x13,0x14,0x15,0x80,0x80,0x80,0x80,0x80,0x80,
   0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x14,0x15,0x16,0x17,0x18,0x19,0x80,0x80, 0x00,0x01,0x80,0x80,0x10,0x11,0x80,0x80,0x14,0x15,0x80,0x80,0x08,0x09,0x80,0x80,
   0x02,0x03,0x80,0x80,0x12,0x13,0x80,0x80,0x16,0x17,0x80,0x80,0x0a,0x0b,0x80,0x80, 0x04,0x05,0x80,0x80,0x06,0x07,0x80,0x80,0x18,0x19,0x80,0x80,0x0c,0x0d,0x80,0x80 },
 { 0x0c,0x0d,0x0e,0x0f,0x10,0x11,0x12,0x13,0x14,0x15,0x80,0x80,0x80,0x80,0x80,0x80, 0x00,0x01,0x14,0x15,0x16,0x17,0x18,0x19,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,
   0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x18,0x19,0x1a,0x1b,0x1c,0x1d, 0x00,0x01,0x80,0x80,0x04,0x05,0x80,0x80,0x12,0x13,0x80,0x80,0x0a,0x0b,0x80,0x80,
   0x02,0x03,0x80,0x80,0x06,0x07,0x80,0x80,0x14,0x15,0x80,0x80,0x0c,0x0d,0x80,0x80, 0x10,0x11,0x80,0x80,0x08,0x09,0x80,0x80,0x16,0x17,0x80,0x80,0x0e,0x0f,0x80,0x80 } };
static const uint8_t s_racacit_c120_out[0x40] = {
   0x00,0x10,0x80,0x80,0x04,0x14,0x80,0x80,0x08,0x18,0x80,0x80,0x0c,0x1c,0x80,0x80, 0x00,0x01,0x10,0x80,0x04,0x05,0x14,0x80,0x08,0x09,0x18,0x80,0x0c,0x0d,0x1c,0x80,
   0x14,0x15,0x16,0x17,0x00,0x01,0x02,0x03,0x10,0x11,0x12,0x13,0x04,0x05,0x06,0x07, 0x1c,0x1d,0x1e,0x1f,0x08,0x09,0x0a,0x0b,0x18,0x19,0x1a,0x1b,0x0c,0x0d,0x0e,0x0f };
/* 0x3D0's constants at 0x3CC0..0x3D2F (0x120 uses the two at 0x3CE0). */
static const uint8_t s_racacit_c3d0_k[0x70] = {
   0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f, 0x04,0x05,0x06,0x07,0x14,0x15,0x16,0x17,0x00,0x01,0x02,0x03,0x10,0x11,0x12,0x13,
   0x00,0x01,0x02,0x03,0x10,0x11,0x12,0x13,0x04,0x05,0x06,0x07,0x14,0x15,0x16,0x17, 0x08,0x09,0x0a,0x0b,0x18,0x19,0x1a,0x1b,0x0c,0x0d,0x0e,0x0f,0x1c,0x1d,0x1e,0x1f,
   0x0c,0x0d,0x0e,0x0f,0x1c,0x1d,0x1e,0x1f,0x08,0x09,0x0a,0x0b,0x18,0x19,0x1a,0x1b, 0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,
   0x08,0x09,0x18,0x19,0x0c,0x0d,0x1c,0x1d,0x00,0x01,0x10,0x11,0x04,0x05,0x14,0x15 };
/* Three of the 256 entries of the job's packing table at 0x1CC0 (masks 0x01, 0x55, 0xFF), as a check that it is there. */
static const uint8_t s_racacit_c3d0_t[3][0x20] = {
 { 0x80,0x81,0x80,0x81,0x80,0x81,0x80,0x81,0x80,0x81,0x80,0x81,0x80,0x81,0x80,0x81, 0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80 },
 { 0x06,0x13,0x08,0x1b,0x0a,0x1d,0x12,0x1f,0x14,0x81,0x16,0x81,0x1e,0x81,0x80,0x81, 0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x00,0x01 },
 { 0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f, 0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f } };

RC_INL __m128i racacit_cull_ld(const uint8_t* p) { return _mm_loadu_si128((const __m128i*)p); }
RC_INL __m128i racacit_cull_rev(__m128i v) { return _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)); }
RC_INL __m128i racacit_cull_get(const u128* r) { return _mm_loadu_si128((const __m128i*)r->_u32); }
RC_INL __m128 racacit_cull_fma(__m128 a, __m128 b, __m128 c)    /* a * b + c, truncated once */
{ return _mm_castsi128_ps(spu__xr_fma_raw(_mm_castps_si128(a), _mm_castps_si128(b), _mm_castps_si128(c), 0, 0)); }
RC_INL __m128 racacit_cull_fms(__m128 a, __m128 b, __m128 c)    /* a * b - c */
{ return _mm_castsi128_ps(spu__xr_fma_raw(_mm_castps_si128(a), _mm_castps_si128(b), _mm_castps_si128(c), 0, 0x80000000u)); }

/* ---- 0x3D0: n groups of 8 triangles (16-bit indices, 48 bytes a group, r4), vertices of 16 bytes (clip word, x, y, w)
 * from r5 on, r6 = index count, r7 = the sign to cull; the kept triangles' indices go to r3, which returns their
 * count. The lifted prologue zeroes the 64 bytes after the index list first (the last group's padding). ---- */
#define RC_I(x, k) (16u * (size_t)(((x) >> (48 - 16 * (k))) & 0xFFFFu))
/* kept or not, 2 triangles (12 bytes of indices): which bytes go on, and how many. The second pair is read from
 * 8 bytes on, not 12, so that no byte behind the group is touched. */
static const uint8_t s_racacit_pack2[2][4][16] = {
 { { 128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128 }, { 0,1,2,3,4,5,128,128,128,128,128,128,128,128,128,128 },
   { 6,7,8,9,10,11,128,128,128,128,128,128,128,128,128,128 }, { 0,1,2,3,4,5,6,7,8,9,10,11,128,128,128,128 } },
 { { 128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128 }, { 4,5,6,7,8,9,128,128,128,128,128,128,128,128,128,128 },
   { 10,11,12,13,14,15,128,128,128,128,128,128,128,128,128,128 }, { 4,5,6,7,8,9,10,11,12,13,14,15,128,128,128,128 } } };
static const uint8_t s_racacit_pack2_len[4] = { 0, 6, 6, 12 };
RC_INL uint8_t* racacit_cull_pack4(uint8_t* out, const uint8_t* p, uint32_t keep)   /* 4 triangles at p; bit i of keep: the i-th stays */
{
    const uint32_t a = keep & 3u, b = keep >> 2 & 3u;
    _mm_storeu_si128((__m128i*)out, _mm_shuffle_epi8(racacit_cull_ld(p), racacit_cull_ld(s_racacit_pack2[0][a])));
    out += s_racacit_pack2_len[a];
    _mm_storeu_si128((__m128i*)out, _mm_shuffle_epi8(racacit_cull_ld(p + 8), racacit_cull_ld(s_racacit_pack2[1][b])));
    return out + s_racacit_pack2_len[b];
}
#if RC_WIDE
typedef struct { __m256i c; __m256 x, y, w; } racacit_v8;
RC_INL __m256i racacit_cull_two(const uint8_t* a, const uint8_t* b) { return _mm256_inserti128_si256(_mm256_castsi128_si256(racacit_cull_ld(a)), racacit_cull_ld(b), 1); }
/* 8 vertices by their distance from vb, transposed; the clip words stay as they are in the local store */
RC_INL racacit_v8 racacit_cull_v8(const uint8_t* vb, size_t a, size_t b, size_t c, size_t d, size_t e, size_t f, size_t g, size_t h)
{
    const __m256i A = racacit_cull_two(vb + a, vb + e), B = racacit_cull_two(vb + b, vb + f), C = racacit_cull_two(vb + c, vb + g), D = racacit_cull_two(vb + d, vb + h);
    const __m256i l0 = _mm256_unpacklo_epi32(A, C), l1 = _mm256_unpacklo_epi32(B, D), h0 = _mm256_unpackhi_epi32(A, C), h1 = _mm256_unpackhi_epi32(B, D);
    const __m256i r = _mm256_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    racacit_v8 v;
    v.c = _mm256_unpacklo_epi32(l0, l1);
    v.x = _mm256_castsi256_ps(_mm256_shuffle_epi8(_mm256_unpackhi_epi32(l0, l1), r));
    v.y = _mm256_castsi256_ps(_mm256_shuffle_epi8(_mm256_unpacklo_epi32(h0, h1), r));
    v.w = _mm256_castsi256_ps(_mm256_shuffle_epi8(_mm256_unpackhi_epi32(h0, h1), r));
    return v;
}
/* the 8 triangles of a group: bit i = the i-th stays */
RC_INL uint32_t racacit_cull_tri8(const uint8_t* vb, const uint8_t* p, uint32_t flip)
{
    uint64_t i[6];
    memcpy(i, p, 48);
    for (int k = 0; k < 6; k++) i[k] = __builtin_bswap64(i[k]);
    const racacit_v8 P = racacit_cull_v8(vb, RC_I(i[0], 0), RC_I(i[0], 3), RC_I(i[1], 2), RC_I(i[2], 1), RC_I(i[3], 0), RC_I(i[3], 3), RC_I(i[4], 2), RC_I(i[5], 1));
    const racacit_v8 Q = racacit_cull_v8(vb, RC_I(i[0], 1), RC_I(i[1], 0), RC_I(i[1], 3), RC_I(i[2], 2), RC_I(i[3], 1), RC_I(i[4], 0), RC_I(i[4], 3), RC_I(i[5], 2));
    const racacit_v8 R = racacit_cull_v8(vb, RC_I(i[0], 2), RC_I(i[1], 1), RC_I(i[2], 0), RC_I(i[2], 3), RC_I(i[3], 2), RC_I(i[4], 1), RC_I(i[5], 0), RC_I(i[5], 3));
    const __m256 a = _mm256_fmsub_ps(Q.y, R.w, _mm256_mul_ps(Q.w, R.y)), b = _mm256_fmsub_ps(Q.w, R.x, _mm256_mul_ps(Q.x, R.w));
    const __m256 c = _mm256_fmsub_ps(Q.x, R.y, _mm256_mul_ps(Q.y, R.x));
    const __m256 d = _mm256_fmadd_ps(c, P.w, _mm256_fmadd_ps(b, P.y, _mm256_mul_ps(a, P.x)));
    /* gone: all three outside one plane, or the side of d (a zero is +0 on the SPU) against r7's */
    const __m256i in = _mm256_cmpeq_epi32(_mm256_and_si256(_mm256_and_si256(P.c, Q.c), R.c), _mm256_setzero_si256());
    const uint32_t neg = (uint32_t)_mm256_movemask_ps(_mm256_cmp_ps(d, _mm256_setzero_ps(), _CMP_LT_OQ));
    return (uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(in)) & ~(neg ^ flip);
}
#else
typedef struct { __m128i c; __m128 x, y, w; } racacit_v4;
RC_INL racacit_v4 racacit_cull_v4(const uint8_t* vb, size_t a, size_t b, size_t c, size_t d)
{
    const __m128i A = racacit_cull_ld(vb + a), B = racacit_cull_ld(vb + b), C = racacit_cull_ld(vb + c), D = racacit_cull_ld(vb + d);
    const __m128i l0 = _mm_unpacklo_epi32(A, C), l1 = _mm_unpacklo_epi32(B, D), h0 = _mm_unpackhi_epi32(A, C), h1 = _mm_unpackhi_epi32(B, D);
    racacit_v4 v;
    v.c = _mm_unpacklo_epi32(l0, l1);
    v.x = _mm_castsi128_ps(racacit_cull_rev(_mm_unpackhi_epi32(l0, l1)));
    v.y = _mm_castsi128_ps(racacit_cull_rev(_mm_unpacklo_epi32(h0, h1)));
    v.w = _mm_castsi128_ps(racacit_cull_rev(_mm_unpackhi_epi32(h0, h1)));
    return v;
}
RC_INL uint32_t racacit_cull_tri4(const uint8_t* vb, const uint8_t* p)
{
    uint64_t i[3];
    memcpy(i, p, 24);
    for (int k = 0; k < 3; k++) i[k] = __builtin_bswap64(i[k]);
    const racacit_v4 P = racacit_cull_v4(vb, RC_I(i[0], 0), RC_I(i[0], 3), RC_I(i[1], 2), RC_I(i[2], 1));
    const racacit_v4 Q = racacit_cull_v4(vb, RC_I(i[0], 1), RC_I(i[1], 0), RC_I(i[1], 3), RC_I(i[2], 2));
    const racacit_v4 R = racacit_cull_v4(vb, RC_I(i[0], 2), RC_I(i[1], 1), RC_I(i[2], 0), RC_I(i[2], 3));
    const __m128 a = racacit_cull_fms(Q.y, R.w, _mm_mul_ps(Q.w, R.y)), b = racacit_cull_fms(Q.w, R.x, _mm_mul_ps(Q.x, R.w));
    const __m128 c = racacit_cull_fms(Q.x, R.y, _mm_mul_ps(Q.y, R.x));
    const __m128 d = racacit_cull_fma(c, P.w, racacit_cull_fma(b, P.y, _mm_mul_ps(a, P.x)));
    const __m128i in = _mm_cmpeq_epi32(_mm_and_si128(_mm_and_si128(P.c, Q.c), R.c), _mm_setzero_si128());
    /* bits 0-3: inside; 4-7: d below zero */
    return (uint32_t)_mm_movemask_ps(_mm_castsi128_ps(in)) | (uint32_t)_mm_movemask_ps(_mm_cmplt_ps(d, _mm_setzero_ps())) << 4;
}
RC_INL uint32_t racacit_cull_tri8(const uint8_t* vb, const uint8_t* p, uint32_t flip)
{
    const uint32_t l = racacit_cull_tri4(vb, p), h = racacit_cull_tri4(vb, p + 24);
    return ((l & 15u) | (h & 15u) << 4) & ~((l >> 4 | (h & 0xF0u)) ^ flip);
}
#endif

static __attribute__((noinline)) int racacit_cull_3d0(spu_context* SPU_RESTRICT ctx)
{
    if (ctx->int_enable || !racacit_cull_on() || !spu__xr_on()) return 0;
    const u128 r3 = ctx->gpr[3], r6 = ctx->gpr[6], r7 = ctx->gpr[7];
    const int32_t n = (int32_t)spu_rotmai(spu_mpyu(spu_ai(r6, 23), spu_ila(0xAAAB)), -20)._u32[0];
    if (n < 1 || n > 4096) return 0;          /* 0: the lifted loop runs 2^32 passes; never seen */
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const u128 r58 = spu_shli(r6, 1);
    const uint32_t r4w = ctx->gpr[4]._u32[0], pad = r4w + r58._u32[0], vb = ctx->gpr[5]._u32[0] & SPU_LS_MASK;
    uint32_t plo, phi, ilo, ihi, olo, ohi;
    /* the padding misses the tables, the indices (read up to 3 groups early) miss the output, which each group moves by
     * 48 bytes at most; the 16 bytes after it are touched and put back below */
    if (!racacit_cull_span(pad, 0x30u, &plo, &phi) || (plo < 0x3D30u && 0x1CC0u < phi)
        || !racacit_cull_span(r4w, 48u * (uint32_t)n, &ilo, &ihi)
        || !racacit_cull_span(r3._u32[0], 48u * (uint32_t)n, &olo, &ohi)
        || (ilo < ohi && olo < ihi) || (vb & 15u) || ohi + 80u > (uint32_t)SPU_LS_SIZE
        || !racacit_cull_same(ls, 0x3CC0, s_racacit_c3d0_k, 0x70)
        || !racacit_cull_same(ls, 0x1CC0 + 0x01 * 32, s_racacit_c3d0_t[0], 0x20) || !racacit_cull_same(ls, 0x1CC0 + 0x55 * 32, s_racacit_c3d0_t[1], 0x20)
        || !racacit_cull_same(ls, 0x1CC0 + 0xFF * 32, s_racacit_c3d0_t[2], 0x20))
        return 0;
    /* the prologue's padding: from the end of the index list to the end of the 4th quadword (the lifted prologue does
     * the same again if it still gets to run) */
    memset(ls + (pad & SPU_LS_MASK), 0, plo + 64u - (pad & SPU_LS_MASK));

    /* the last vertex any index names: all of them lie in the local store and outside the output */
    const uint8_t* in = ls + (r4w & SPU_LS_MASK);
    const __m128i swap = _mm_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14);
    __m128i m = _mm_setzero_si128();
    for (int32_t k = 0; k < 3 * n; k++) m = _mm_max_epu16(m, _mm_shuffle_epi8(racacit_cull_ld(in + 16 * (size_t)k), swap));
    m = _mm_minpos_epu16(_mm_xor_si128(m, _mm_set1_epi32(-1)));
    const uint32_t nv = 0x10000u - ((uint32_t)_mm_cvtsi128_si32(m) & 0xFFFFu), vend = vb + 16u * nv;
    if (vend > (uint32_t)SPU_LS_SIZE || (vb < ohi && olo < vend)) return 0;
    {   /* x, y, w below 2^40: every product and sum below stays under 2^124 */
        __m128i a = _mm_setzero_si128();
        const uint8_t* v = ls + vb;
        for (uint32_t i = 0; i < nv; i++, v += 16) {
            const __m128i q = racacit_cull_rev(racacit_cull_ld(v));
            a = _mm_max_epu32(a, _mm_add_epi32(q, q));
        }
        const __m128i lim = _mm_set1_epi32((int)(2u * 0x53800000u));
        if (_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_max_epu32(a, lim), a))) & 0xE) return 0;
    }
    RACACIT_CULL_COUNT(1);
    uint8_t *out = ls + (r3._u32[0] & SPU_LS_MASK), *start = out;
    const uint32_t half = (uint32_t)_mm_movemask_ps(_mm_castsi128_ps(racacit_cull_get(&r7)));      /* r7's signs: one for 2 triangles */
    uint32_t flip = 0;
    for (int j = 0; j < 4; j++) if (half >> j & 1u) flip |= 3u << 2 * j;
    uint64_t behind = 0;
    uint8_t* last = NULL;
    for (int32_t k = 0; k < n; k++, in += 48) {
        start = out;
        if (k == n - 1) {   /* the last group writes to the end of its 4th quadword: the packing's 2 bytes past it are put back */
            last = start - ((uintptr_t)(start - ls) & 15u) + 64;
            memcpy(&behind, last, 8);
        }
        const uint32_t keep = racacit_cull_tri8(ls + vb, in, flip);
        out = racacit_cull_pack4(out, in, keep & 15u);
        out = racacit_cull_pack4(out, in + 24, keep >> 4);
    }
    /* the last group's four quadwords as the job writes them: zero after the kept indices */
    memset(out, 0, (size_t)(last - out));
    memcpy(last, &behind, 8);
    /* r3 = (min(end, r3 + 2 * r6) - r3) / 2 */
    u128 R3 = r3;
    R3._u32[0] += (uint32_t)(out - (ls + (r3._u32[0] & SPU_LS_MASK)));
    const u128 r46 = spu_a(r58, r3);
    ctx->gpr[3] = spu_rotmai(spu_sf(r3, spu_selb(R3, r46, spu_cgt(R3, r46))), -1);
    return 1;
}
#undef RC_I

/* ---- 0x120: n groups of 4 vertices (16-bit x y z, 20 bytes apart, r3) by the 4x4 matrix in r6..r9; clip codes, x, y, w
 * (16 bytes a vertex) go to r4. n = (r5 + 3) >> 2. ---- */
static __attribute__((noinline)) int racacit_cull_120(spu_context* SPU_RESTRICT ctx)
{
    if (ctx->int_enable || !racacit_cull_on() || !spu__xr_on()) return 0;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const int32_t n = (int32_t)spu_rotmai(spu_ai(ctx->gpr[5], 3), -2)._u32[0];
    const uint32_t ia = ctx->gpr[3]._u32[0] & SPU_LS_MASK, oa = ctx->gpr[4]._u32[0] & SPU_LS_MASK & ~15u;
    uint32_t ilo, ihi, olo, ohi;
    if (n < 1 || n > 4096 || !racacit_cull_span(ia, 80u * (uint32_t)(n - 1) + 0x40u, &ilo, &ihi)
        || !racacit_cull_span(ctx->gpr[4]._u32[0], 64u * (uint32_t)(n - 1) + 0x30u, &olo, &ohi)
        || (ilo < ohi && olo < ihi) || (ia & 3u)
        || !racacit_cull_same(ls, 0x1A80 + ((ia & 12u) << 5), s_racacit_c120_pat[(ia >> 2) & 3u], 0x60)
        || !racacit_cull_same(ls, 0x1C80, s_racacit_c120_out, 0x40) || !racacit_cull_same(ls, 0x3CE0, s_racacit_c3d0_k + 0x20, 0x20))
        return 0;
    __m128 mt[4][4];
    {   /* the matrix below 2^100: no result below leaves the range */
        __m128i a = _mm_setzero_si128();
        for (int i = 0; i < 4; i++) {
            const __m128i r = racacit_cull_get(&ctx->gpr[6 + i]);
            a = _mm_max_epu32(a, _mm_add_epi32(r, r));
            const __m128 f = _mm_castsi128_ps(r);
            mt[i][0] = _mm_shuffle_ps(f, f, 0x00); mt[i][1] = _mm_shuffle_ps(f, f, 0x55);
            mt[i][2] = _mm_shuffle_ps(f, f, 0xAA); mt[i][3] = _mm_shuffle_ps(f, f, 0xFF);
        }
        const __m128i lim = _mm_set1_epi32((int)(2u * 0x71800000u));
        if (_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_max_epu32(a, lim), a)))) return 0;
    }
    RACACIT_CULL_COUNT(0);
    const uint8_t* in = ls + ia;
    uint8_t* out = ls + oa;
    int32_t k = 0;
#if RC_WIDE
#define RC_B4(m) _mm256_broadcast_ps(&(m))
    {   /* two groups at a time */
        const __m256 x0 = RC_B4(mt[0][0]), x1 = RC_B4(mt[0][1]), x2 = RC_B4(mt[0][2]), x3 = RC_B4(mt[0][3]);
        const __m256 y0 = RC_B4(mt[1][0]), y1 = RC_B4(mt[1][1]), y2 = RC_B4(mt[1][2]), y3 = RC_B4(mt[1][3]);
        const __m256 z0 = RC_B4(mt[2][0]), z1 = RC_B4(mt[2][1]), z2 = RC_B4(mt[2][2]), z3 = RC_B4(mt[2][3]);
        const __m256 w0 = RC_B4(mt[3][0]), w1 = RC_B4(mt[3][1]), w2 = RC_B4(mt[3][2]), w3 = RC_B4(mt[3][3]);
        const __m256i sign = _mm256_set1_epi32((int)0x80000000u);
        const __m256i rev = _mm256_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
        const __m256i lo = _mm256_setr_epi8(-1, -1, 1, 0, -1, -1, 3, 2, -1, -1, 5, 4, -1, -1, 7, 6, -1, -1, 1, 0, -1, -1, 3, 2, -1, -1, 5, 4, -1, -1, 7, 6);
        const __m256i hi = _mm256_setr_epi8(-1, -1, 9, 8, -1, -1, 11, 10, -1, -1, 13, 12, -1, -1, 15, 14, -1, -1, 9, 8, -1, -1, 11, 10, -1, -1, 13, 12, -1, -1, 15, 14);
#define RC_L8(o) _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_loadl_epi64((const __m128i*)(in + (o)))), _mm_loadl_epi64((const __m128i*)(in + 80 + (o))), 1)
#define RC_PZ8(v) _mm256_castsi256_ps(_mm256_andnot_si256(_mm256_cmpeq_epi32(_mm256_castps_si256(v), sign), _mm256_castps_si256(v)))
#define RC_CLIP8(s, g) _mm256_or_si256(_mm256_and_si256(_mm256_castps_si256(s), sign), _mm256_srli_epi32(_mm256_castps_si256(g), 1))
        for (; k + 2 <= n; k += 2, in += 160, out += 128) {
            const __m256i q0 = _mm256_unpacklo_epi16(RC_L8(0), RC_L8(20)), q1 = _mm256_unpacklo_epi16(RC_L8(40), RC_L8(60));
            const __m256i xy = _mm256_unpacklo_epi32(q0, q1), zz = _mm256_unpackhi_epi32(q0, q1);
            const __m256 X = _mm256_cvtepi32_ps(_mm256_srai_epi32(_mm256_shuffle_epi8(xy, lo), 16));
            const __m256 Y = _mm256_cvtepi32_ps(_mm256_srai_epi32(_mm256_shuffle_epi8(xy, hi), 16));
            const __m256 Z = _mm256_cvtepi32_ps(_mm256_srai_epi32(_mm256_shuffle_epi8(zz, lo), 16));
            __m256 x = _mm256_fmadd_ps(Z, x2, _mm256_fmadd_ps(Y, x1, _mm256_fmadd_ps(X, x0, x3))); x = RC_PZ8(x);
            __m256 y = _mm256_fmadd_ps(Z, y2, _mm256_fmadd_ps(Y, y1, _mm256_fmadd_ps(X, y0, y3))); y = RC_PZ8(y);
            __m256 z = _mm256_fmadd_ps(Z, z2, _mm256_fmadd_ps(Y, z1, _mm256_fmadd_ps(X, z0, z3))); z = RC_PZ8(z);
            __m256 w = _mm256_fmadd_ps(Z, w2, _mm256_fmadd_ps(Y, w1, _mm256_fmadd_ps(X, w0, w3))); w = RC_PZ8(w);
            /* the clip word's bytes x, y, z: 0x7F where past w, 0x80 where x + w, y + w, z are negative */
            const __m256 xw = _mm256_add_ps(x, w), yw = _mm256_add_ps(y, w);
            const __m256i cx = RC_CLIP8(RC_PZ8(xw), _mm256_cmp_ps(x, w, _CMP_GT_OQ)), cy = RC_CLIP8(RC_PZ8(yw), _mm256_cmp_ps(y, w, _CMP_GT_OQ));
            const __m256i cz = RC_CLIP8(z, _mm256_cmp_ps(z, w, _CMP_GT_OQ));
            const __m256i c = _mm256_or_si256(_mm256_or_si256(_mm256_srli_epi32(cx, 24), _mm256_and_si256(_mm256_srli_epi32(cy, 16), _mm256_set1_epi32(0xFF00))),
                                              _mm256_and_si256(_mm256_srli_epi32(cz, 8), _mm256_set1_epi32(0xFF0000)));
            const __m256i bx = _mm256_shuffle_epi8(_mm256_castps_si256(x), rev), by = _mm256_shuffle_epi8(_mm256_castps_si256(y), rev);
            const __m256i bw = _mm256_shuffle_epi8(_mm256_castps_si256(w), rev);
            const __m256i cx0 = _mm256_unpacklo_epi32(c, bx), cx1 = _mm256_unpackhi_epi32(c, bx), yw0 = _mm256_unpacklo_epi32(by, bw), yw1 = _mm256_unpackhi_epi32(by, bw);
            const __m256i v0 = _mm256_unpacklo_epi64(cx0, yw0), v1 = _mm256_unpackhi_epi64(cx0, yw0), v2 = _mm256_unpacklo_epi64(cx1, yw1), v3 = _mm256_unpackhi_epi64(cx1, yw1);
            _mm256_storeu_si256((__m256i*)out, _mm256_permute2x128_si256(v0, v1, 0x20));
            _mm256_storeu_si256((__m256i*)(out + 32), _mm256_permute2x128_si256(v2, v3, 0x20));
            _mm256_storeu_si256((__m256i*)(out + 64), _mm256_permute2x128_si256(v0, v1, 0x31));
            _mm256_storeu_si256((__m256i*)(out + 96), _mm256_permute2x128_si256(v2, v3, 0x31));
        }
    }
#endif
    const __m128i sign = _mm_set1_epi32((int)0x80000000u);
    const __m128i lo = _mm_setr_epi8(-1, -1, 1, 0, -1, -1, 3, 2, -1, -1, 5, 4, -1, -1, 7, 6), hi = _mm_setr_epi8(-1, -1, 9, 8, -1, -1, 11, 10, -1, -1, 13, 12, -1, -1, 15, 14);
#define RC_L4(o) _mm_loadl_epi64((const __m128i*)(in + (o)))
#define RC_ROW(m) _mm_castsi128_ps(spu__xr_pz(_mm_castps_si128(racacit_cull_fma(Z, (m)[2], racacit_cull_fma(Y, (m)[1], racacit_cull_fma(X, (m)[0], (m)[3]))))))
#define RC_CLIP4(s, g) _mm_or_si128(_mm_and_si128(s, sign), _mm_srli_epi32(_mm_castps_si128(g), 1))
    for (; k < n; k++, in += 80, out += 64) {
        const __m128i q0 = _mm_unpacklo_epi16(RC_L4(0), RC_L4(20)), q1 = _mm_unpacklo_epi16(RC_L4(40), RC_L4(60));
        const __m128i xy = _mm_unpacklo_epi32(q0, q1), zz = _mm_unpackhi_epi32(q0, q1);
        const __m128 X = _mm_cvtepi32_ps(_mm_srai_epi32(_mm_shuffle_epi8(xy, lo), 16)), Y = _mm_cvtepi32_ps(_mm_srai_epi32(_mm_shuffle_epi8(xy, hi), 16));
        const __m128 Z = _mm_cvtepi32_ps(_mm_srai_epi32(_mm_shuffle_epi8(zz, lo), 16));
        const __m128 x = RC_ROW(mt[0]), y = RC_ROW(mt[1]), z = RC_ROW(mt[2]), w = RC_ROW(mt[3]);
        const __m128i xw = spu__xr_pz(_mm_castps_si128(_mm_add_ps(x, w))), yw = spu__xr_pz(_mm_castps_si128(_mm_add_ps(y, w)));
        const __m128i cx = RC_CLIP4(xw, _mm_cmpgt_ps(x, w)), cy = RC_CLIP4(yw, _mm_cmpgt_ps(y, w)), cz = RC_CLIP4(_mm_castps_si128(z), _mm_cmpgt_ps(z, w));
        const __m128i c = _mm_or_si128(_mm_or_si128(_mm_srli_epi32(cx, 24), _mm_and_si128(_mm_srli_epi32(cy, 16), _mm_set1_epi32(0xFF00))),
                                       _mm_and_si128(_mm_srli_epi32(cz, 8), _mm_set1_epi32(0xFF0000)));
        const __m128i bx = racacit_cull_rev(_mm_castps_si128(x)), by = racacit_cull_rev(_mm_castps_si128(y)), bw = racacit_cull_rev(_mm_castps_si128(w));
        const __m128i cx0 = _mm_unpacklo_epi32(c, bx), cx1 = _mm_unpackhi_epi32(c, bx), yw0 = _mm_unpacklo_epi32(by, bw), yw1 = _mm_unpackhi_epi32(by, bw);
        _mm_storeu_si128((__m128i*)out, _mm_unpacklo_epi64(cx0, yw0)); _mm_storeu_si128((__m128i*)(out + 16), _mm_unpackhi_epi64(cx0, yw0));
        _mm_storeu_si128((__m128i*)(out + 32), _mm_unpacklo_epi64(cx1, yw1)); _mm_storeu_si128((__m128i*)(out + 48), _mm_unpackhi_epi64(cx1, yw1));
    }
    return 1;
}
#else
#define racacit_cull_120(ctx) 0
#define racacit_cull_3d0(ctx) 0
#endif
#endif /* RACACIT_NATIVE_CULL_H */
