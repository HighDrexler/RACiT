/* racacit_native_broad.h -- 2026-12-24: x86 forms of the small loops of job_B9B580, the collision job that answers the
 * main thread's questions ("which triangles are near this box, this ray?"). spu_recomp.c calls them at the start of
 * the functions.
 *
 * The main thread asks some 70 times a frame and waits for each answer (func_00555EAC), so what is saved here is saved
 * twice. The job takes about 3.4 ms a frame, 2.4 of them in these loops:
 *   0x3F18  a list of cells to the list of their triangles: each cell's first number and count, counted out
 *   0x3E38  how many bits are set in each of a few stretches of a bit map (lifted: one bit a pass)
 *   0x3FF0  the 32-byte records of a list of numbers, one after the other
 *   0x4260  those records, 4 at a time, to 6 vectors (x x x x, y y y y, ...), in place
 *   0x4650, 0x47E0, 0x4960  boxes against a segment, a thin segment and a sphere, 4 at a time, one bit each
 *   0x5FCC  the numbers of a list whose bit is set, packed
 *
 * What is the same as lifted: every byte of local store, pc, the way out and word 0 of r3 where the function has a
 * result (tests/test_native_broad.c). The other registers the lifted loops leave behind are not made: no caller reads
 * one before writing it.
 *
 * The lifted code runs instead whenever something is not as expected: an interrupt waiting, other tables, places that
 * wrap or overlap where the order of reads and writes would show, or a number the host's floats cannot hold. A form may
 * find that out halfway: what it has written until then is what the lifted code writes too, and nothing it reads has
 * changed. RACACIT_NATIVE_BROAD=0 turns these forms off. */
#ifndef RACACIT_NATIVE_BROAD_H
#define RACACIT_NATIVE_BROAD_H
#if SPU_XR_RZ && SPU_LS_VEC && !SPU_LS_DIAG
#include <stdlib.h>
#include <string.h>
#ifndef RACACIT_BROAD_COUNT
#define RACACIT_BROAD_COUNT(i) ((void)0)   /* the test counts the calls taken */
#endif
#if defined(RACACIT_BROAD_SWITCH)
#define racacit_broad_on() (RACACIT_BROAD_SWITCH)             /* the test turns them on and off */
#else
static int racacit_broad_on(void)
{
    static int s_on = -1;
    int v = __atomic_load_n(&s_on, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0, 0)) {
        const char* e = getenv("RACACIT_NATIVE_BROAD");
        v = (e && e[0] == '0') ? 0 : 1;
        __atomic_store_n(&s_on, v, __ATOMIC_RELAXED);
    }
    return v;
}
#endif
#define RB_INL static inline __attribute__((always_inline))
#define RB_FN static __attribute__((noinline))
#define RB_LS ((uint32_t)SPU_LS_SIZE)
/* an interrupt the lifted loops would take at their next pass? */
RB_INL int racacit_broad_ok(const spu_context* ctx) { return !(ctx->int_enable && (ctx->event_status & ctx->event_mask)) && racacit_broad_on(); }
RB_INL uint32_t racacit_broad_16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return __builtin_bswap16(v); }
RB_INL __m128i racacit_broad_ld(const uint8_t* p) { return _mm_loadu_si128((const __m128i*)p); }           /* as in the local store */
RB_INL void racacit_broad_st(uint8_t* p, __m128i v) { _mm_storeu_si128((__m128i*)p, v); }
RB_INL __m128i racacit_broad_rev(__m128i v) { return _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)); }
RB_INL void racacit_broad_r3(spu_context* ctx, uint32_t w0, uint32_t rest)
{ u128* const r = &ctx->gpr[3]; r->_u32[0] = w0; r->_u32[1] = r->_u32[2] = r->_u32[3] = rest; }
/* do [a, a + n) and [b, b + m) share a byte? */
RB_INL int racacit_broad_meet(uint32_t a, uint32_t n, uint32_t b, uint32_t m) { return a < b + m && b < a + n; }

/* ---- 0x3F18: r5 = r6 cell numbers (halfwords), r4 = the cells (count A, count B, first: 4 bytes), r3 = output.
 * r7 = 0: B numbers from first + A on, else A numbers from first on. Returns how many. ---- */
RB_FN int racacit_broad_3f18(spu_context* SPU_RESTRICT ctx)
{
    const u128* const g = ctx->gpr;
    const uint32_t n = g[6]._u32[0], out = g[3]._u32[0] & SPU_LS_MASK, tab = g[4]._u32[0], list = g[5]._u32[0] & SPU_LS_MASK;
    if (!racacit_broad_ok(ctx) || n - 1 >= 1024 || ((out | list) & 1u) || (tab & 3u) || list + 2 * n > RB_LS) return 0;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const uint32_t second = g[7]._u32[0] == 0 ? ~0u : 0u;
    uint32_t run[1024], total = 0, near = ~0u;                         /* run: first << 16 | count */
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t at = (tab + 4 * racacit_broad_16(ls + list + 2 * i)) & SPU_LS_MASK, d = at - out + 3;
        uint32_t c; memcpy(&c, ls + at, 4); c = __builtin_bswap32(c);
        const uint32_t a = c >> 24, b = c >> 16 & 255u, cnt = (b & second) | (a & ~second);
        near = d < near ? d : near;
        total += cnt;
        run[i] = (c + (a & second)) << 16 | cnt;
    }
    /* what is read lies outside what is written, and that inside the local store */
    if (near < 2 * total + 3 || out + 2 * total > RB_LS || racacit_broad_meet(out, 2 * total, list, 2 * n)) return 0;
    RACACIT_BROAD_COUNT(0);
    uint8_t* p = ls + out;
    uint8_t* const end = p + 2 * total;
    const __m128i swap = _mm_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14), eight = _mm_set1_epi16(8);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t cnt = run[i] & 0xFFFFu;
        __m128i v = _mm_add_epi16(_mm_set1_epi16((short)(run[i] >> 16)), _mm_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7));
        uint8_t* const next = p + 2 * cnt;
        /* 8 numbers at a time; those too many are the next runs' places, near the end they are left out */
        while (__builtin_expect(end - p >= 16, 1)) {
            racacit_broad_st(p, _mm_shuffle_epi8(v, swap));
            if (__builtin_expect(next - p <= 16, 1)) goto done;
            p += 16; v = _mm_add_epi16(v, eight);
        }
        for (uint32_t k = (uint32_t)_mm_cvtsi128_si32(v); p < next; p += 2, k++) { const uint16_t h = __builtin_bswap16((uint16_t)k); memcpy(p, &h, 2); }
    done:
        p = next;
    }
    racacit_broad_r3(ctx, total, total);
    return 1;
}

/* ---- 0x3FF0: r3 = the 32-byte records (from r4 on) whose numbers are at r5; r6 of them, 1024 at most ---- */
RB_FN int racacit_broad_3ff0(spu_context* SPU_RESTRICT ctx)
{
    const u128* const g = ctx->gpr;
    const uint32_t n = g[6]._u32[0] < 1024u ? g[6]._u32[0] : 1024u;
    const uint32_t out = g[3]._u32[0] & SPU_LS_MASK, from = g[4]._u32[0], list = g[5]._u32[0] & SPU_LS_MASK, len = 32 * n;
    if (!racacit_broad_ok(ctx) || !n || ((out | from) & 15u) || (list & 1u) || out + len > RB_LS || list + 2 * n > RB_LS
        || racacit_broad_meet(out, len, list, 2 * n))
        return 0;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint32_t at = 0;
    for (uint32_t i = 0; i < n; i++) {
        at = (from + 32 * racacit_broad_16(ls + list + 2 * i)) & SPU_LS_MASK;
        if (__builtin_expect(at - out + 31 < len + 31 || at > RB_LS - 32, 0)) return 0;
#if defined(__AVX__)
        _mm256_storeu_si256((__m256i*)(ls + out + 32 * i), _mm256_loadu_si256((const __m256i*)(ls + at)));
#else
        const __m128i a = racacit_broad_ld(ls + at), b = racacit_broad_ld(ls + at + 16);
        racacit_broad_st(ls + out + 32 * i, a); racacit_broad_st(ls + out + 32 * i + 16, b);
#endif
    }
    RACACIT_BROAD_COUNT(1);
    _mm_storeu_si128((__m128i*)ctx->gpr[3]._u32, racacit_broad_rev(racacit_broad_ld(ls + at + 16)));   /* as lifted */
    return 1;
}

/* ---- 0x3E38: r4 = r6 lengths (halfwords) of stretches that follow each other in the bit map at r5; their set bits
 * go to r3 (often the same place). Returns the sum. ---- */
RB_FN int racacit_broad_3e38(spu_context* SPU_RESTRICT ctx)
{
    const u128* const g = ctx->gpr;
    const uint32_t n = g[6]._u32[0], out = g[3]._u32[0] & SPU_LS_MASK, len = g[4]._u32[0] & SPU_LS_MASK, map = g[5]._u32[0] & SPU_LS_MASK;
    if (!racacit_broad_ok(ctx) || n - 1 >= 256 || ((out | len) & 1u) || out + 2 * n > RB_LS || len + 2 * n > RB_LS
        || (out > len && out < len + 2 * n))
        return 0;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint32_t bits = 0;
    for (uint32_t i = 0; i < n; i++) bits += racacit_broad_16(ls + len + 2 * i);
    if (map + (bits >> 3) + 16 > RB_LS || racacit_broad_meet(map, (bits + 7) >> 3, out, 2 * n)) return 0;
    RACACIT_BROAD_COUNT(2);
    uint32_t at = 0, sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t left = racacit_broad_16(ls + len + 2 * i), set = 0;
        while (left) {
            const uint32_t k = left < 56 ? left : 56;
            uint64_t w; memcpy(&w, ls + map + (at >> 3), 8);
            set += (uint32_t)__builtin_popcountll(__builtin_bswap64(w) << (at & 7) >> (64 - k));
            at += k; left -= k;
        }
        const uint16_t v = __builtin_bswap16((uint16_t)set);
        memcpy(ls + out + 2 * i, &v, 2);
        sum += set;
    }
    racacit_broad_r3(ctx, sum, 0);
    return 1;
}

/* ---- 0x4260: r4 records of 32 bytes (two vectors) at r3, 4 at a time (128 bytes), to 6 vectors (96 bytes), in place.
 * The first shuffle's last byte is 0x16, not 0x17, in the game's data: kept. ---- */
static const uint8_t s_racacit_broad_c180[32] = {
    0x00,0x01,0x02,0x03,0x10,0x11,0x12,0x13,0x04,0x05,0x06,0x07,0x14,0x15,0x16,0x16, 0x08,0x09,0x0a,0x0b,0x18,0x19,0x1a,0x1b,0x0c,0x0d,0x0e,0x0f,0x1c,0x1d,0x1e,0x1f };
RB_INL __m128i racacit_broad_hi(__m128i a, __m128i b) { return _mm_shuffle_epi8(_mm_unpacklo_epi32(a, b), _mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 14)); }
RB_FN int racacit_broad_4260(spu_context* SPU_RESTRICT ctx)
{
    const uint32_t n = ctx->gpr[4]._u32[0], at = ctx->gpr[3]._u32[0] & SPU_LS_MASK, m = (n + 3) >> 2;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    if (!racacit_broad_ok(ctx) || n - 1 >= 4096 || (at & 15u) || at + 128 * m > RB_LS || memcmp(ls + 0xC180, s_racacit_broad_c180, 32)) return 0;
    RACACIT_BROAD_COUNT(3);
    const uint8_t* p = ls + at;
    uint8_t* q = ls + at;
    __m128i o0 = _mm_setzero_si128();
    for (uint32_t i = 0; i < m; i++, p += 128, q += 96) {
        const __m128i a0 = racacit_broad_ld(p), a1 = racacit_broad_ld(p + 16), b0 = racacit_broad_ld(p + 32), b1 = racacit_broad_ld(p + 48);
        const __m128i c0 = racacit_broad_ld(p + 64), c1 = racacit_broad_ld(p + 80), d0 = racacit_broad_ld(p + 96), d1 = racacit_broad_ld(p + 112);
        const __m128i ac = racacit_broad_hi(a0, c0), bd = racacit_broad_hi(b0, d0), ac1 = racacit_broad_hi(a1, c1), bd1 = racacit_broad_hi(b1, d1);
        o0 = racacit_broad_hi(ac, bd);
        racacit_broad_st(q, o0);
        racacit_broad_st(q + 16, _mm_unpackhi_epi32(ac, bd));
        racacit_broad_st(q + 32, racacit_broad_hi(_mm_unpackhi_epi32(a0, c0), _mm_unpackhi_epi32(b0, d0)));
        racacit_broad_st(q + 48, racacit_broad_hi(ac1, bd1));
        racacit_broad_st(q + 64, _mm_unpackhi_epi32(ac1, bd1));
        racacit_broad_st(q + 80, racacit_broad_hi(_mm_unpackhi_epi32(a1, c1), _mm_unpackhi_epi32(b1, d1)));
    }
    _mm_storeu_si128((__m128i*)ctx->gpr[3]._u32, racacit_broad_rev(o0));
    return 1;
}

/* ---- 0x5FCC: of r6 halfwords at r4 (a quadword start), the ones whose bit is set in the map at r5, packed at r3
 * (often the same place); zeros up to the end of the last two quadwords written. Returns how many. ---- */
static uint8_t s_racacit_broad_pack[256][16];            /* by 8 bits: where each byte of the packed vector comes from */
static uint32_t s_racacit_broad_c310[256];               /* the job's own table as it has to be, to check what is there */
static const uint8_t s_racacit_broad_c710[16] = { 0,1,0,1, 0,1,0,1, 0,5,0,5, 0,5,0,5 };
static const uint8_t s_racacit_broad_c740[16] = { 0,0,1,1, 2,2,3,3, 0,0,1,1, 2,2,3,3 };
static int s_racacit_broad_made;
static __attribute__((noinline, cold)) void racacit_broad_make(void)      /* two threads at once write the same bytes */
{
    for (int m = 0; m < 256; m++) {
        uint8_t w[4] = { 0, 0, 0, 0 };                   /* the kept numbers + 8, one a nibble: 0-3 in the low, 4-7 in the high ones */
        int n = 0;
        for (int i = 0; i < 8; i++) if (m >> (7 - i) & 1) {
            s_racacit_broad_pack[m][2 * n] = (uint8_t)(2 * i); s_racacit_broad_pack[m][2 * n + 1] = (uint8_t)(2 * i + 1);
            w[n & 3] |= (uint8_t)((8 + i) << (n & 4));
            n++;
        }
        for (int i = 2 * n; i < 16; i++) s_racacit_broad_pack[m][i] = 0x80;
        memcpy(&s_racacit_broad_c310[m], w, 4);
    }
    __atomic_store_n(&s_racacit_broad_made, 1, __ATOMIC_RELEASE);
}
RB_FN int racacit_broad_5fcc(spu_context* SPU_RESTRICT ctx)
{
    const u128* const g = ctx->gpr;
    const uint32_t n = g[6]._u32[0], out = g[3]._u32[0] & SPU_LS_MASK, in = g[4]._u32[0] & SPU_LS_MASK, map = g[5]._u32[0] & SPU_LS_MASK;
    const uint32_t m = (n + 7) >> 3, first = out & ~15u, len = 16 * m + 32;   /* m passes; what may be written: [first, first + len) */
    uint8_t* const ls = SPU_LS_BASE(ctx);
    if (!racacit_broad_ok(ctx) || n - 1 >= 65536 || (out & 1u) || (in & 15u) || first + len > RB_LS || in + 16 * m + 16 > RB_LS || map + m > RB_LS
        || (out > in && out < in + 16 * m) || racacit_broad_meet(first, len, map, m) || racacit_broad_meet(first, len, 0xC310, 0x440)
        || memcmp(ls + 0xC710, s_racacit_broad_c710, 16) || memcmp(ls + 0xC740, s_racacit_broad_c740, 16))
        return 0;
    if (__builtin_expect(!__atomic_load_n(&s_racacit_broad_made, __ATOMIC_ACQUIRE), 0)) racacit_broad_make();
    uint32_t other = 0;
    for (uint32_t i = 0; i < m; i++) {                   /* before anything is written: in place, the lifted loop could not start over */
        const uint32_t b = ls[map + i];
        uint32_t w; memcpy(&w, ls + 0xC310 + 4 * b, 4);
        other |= w ^ s_racacit_broad_c310[b];
    }
    if (other) return 0;
    RACACIT_BROAD_COUNT(4);
    uint32_t at = out, last = 0, b = 0;
    __m128i src = racacit_broad_ld(ls + in);
    for (uint32_t i = 0; i < m; i++) {
        b = ls[map + i];
        const __m128i next = racacit_broad_ld(ls + in + 16 * i + 16);
        racacit_broad_st(ls + at, _mm_shuffle_epi8(src, racacit_broad_ld(s_racacit_broad_pack[b])));
        src = next; last = at;
        at += 2u * (uint32_t)__builtin_popcount(b);
    }
    memset(ls + last + 16, 0, 16 - (last & 15u));
    const uint32_t cnt = (at - out) / 2 - (uint32_t)__builtin_popcount(b & (127u >> ((n - 1) & 7u)));   /* bits past the end do not count */
    racacit_broad_r3(ctx, cnt, cnt);
    return 1;
}

/* ---- 0x4650, 0x47E0, 0x4960: r6 boxes (rounded up to 4) at r5, 4 in 96 bytes: centre x y z, half size x y z. r4 + 0x100
 * describes a segment (its middle, direction, half size; + 0x190: its thickness, 0x4650 only) or a sphere (centre,
 * radius); r3 = one bit a box, set where they touch, 128 to a quadword.
 *
 * The segment test is the usual one with 6 separating axes. The same operations in the same order as lifted, so the
 * same rounding. No number below 2^60 leads out of the range of the host's floats here, which is looked at once for
 * the inputs; 4 boxes with a larger one are done with the exact forms. The vectors are loaded back to front: the mask of
 * the signs then has the first box on top, as the map wants it. ---- */
RB_INL __m128i racacit_broad_back(__m128i v) { return _mm_shuffle_epi8(v, _mm_setr_epi8(15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0)); }
#define RB_BIG ((int)0xBB000000u)                                       /* the bits of 2^60, doubled: no sign */
typedef struct { __m128i v[10], eps[3]; } racacit_broad_shape;

RB_FN uint32_t racacit_broad_seg4(const uint8_t* p, const racacit_broad_shape* s, int thick)
{
    const __m128i abs = _mm_set1_epi32(0x7FFFFFFF);
    const uint32_t N = 0x80000000u;
    const __m128i cx = spu__xr_fa(s->v[0], racacit_broad_back(racacit_broad_ld(p)), N), cy = spu__xr_fa(s->v[1], racacit_broad_back(racacit_broad_ld(p + 16)), N);
    const __m128i cz = spu__xr_fa(s->v[2], racacit_broad_back(racacit_broad_ld(p + 32)), N);
    __m128i hx = racacit_broad_back(racacit_broad_ld(p + 48)), hy = racacit_broad_back(racacit_broad_ld(p + 64)), hz = racacit_broad_back(racacit_broad_ld(p + 80));
    if (thick) { hx = spu__xr_fa(hx, s->v[9], 0); hy = spu__xr_fa(hy, s->v[9], 0); hz = spu__xr_fa(hz, s->v[9], 0); }
    const __m128i dx = s->v[3], dy = s->v[4], dz = s->v[5], ex = s->eps[0], ey = s->eps[1], ez = s->eps[2];
    const __m128i a = spu__xr_fma(cz, dy, spu__xr_fm(cy, dz), N, 0), b = spu__xr_fma(cx, dz, spu__xr_fm(cz, dx), N, 0), c = spu__xr_fma(cy, dx, spu__xr_fm(cx, dy), N, 0);
    const __m128i ra = spu__xr_fma(hz, ey, spu__xr_fm(hy, ez), 0, 0), rb = spu__xr_fma(hx, ez, spu__xr_fm(hz, ex), 0, 0), rc = spu__xr_fma(hy, ex, spu__xr_fm(hx, ey), 0, 0);
    __m128i out = _mm_or_si128(_mm_cmpgt_epi32(_mm_and_si128(cx, abs), spu__xr_fa(hx, s->v[6], 0)), _mm_cmpgt_epi32(_mm_and_si128(cy, abs), spu__xr_fa(hy, s->v[7], 0)));
    out = _mm_or_si128(out, _mm_cmpgt_epi32(_mm_and_si128(cz, abs), spu__xr_fa(hz, s->v[8], 0)));
    out = _mm_or_si128(out, _mm_or_si128(_mm_cmpgt_epi32(_mm_and_si128(a, abs), ra), _mm_or_si128(_mm_cmpgt_epi32(_mm_and_si128(b, abs), rb), _mm_cmpgt_epi32(_mm_and_si128(c, abs), rc))));
    return 15u ^ (uint32_t)_mm_movemask_ps(_mm_castsi128_ps(out));
}
RB_INL __m128i racacit_broad_u(u128 v) { return _mm_loadu_si128((const __m128i*)v._u32); }
RB_INL u128 racacit_broad_v(__m128i v) { u128 r; _mm_storeu_si128((__m128i*)r._u32, v); return r; }
RB_FN uint32_t racacit_broad_ball4(const uint8_t* p, const racacit_broad_shape* s, __m128i r2)
{
    __m128i sum = _mm_setzero_si128();
    for (int i = 0; i < 3; i++) {
        const __m128i h = racacit_broad_back(racacit_broad_ld(p + 48 + 16 * i)), c = spu__xr_fa(racacit_broad_back(racacit_broad_ld(p + 16 * i)), s->v[i], 0x80000000u);
        const __m128i far = racacit_broad_u(spu_fcmgt(racacit_broad_v(c), racacit_broad_v(h)));
        const __m128i d = spu__xr_fa(_mm_blendv_epi8(h, _mm_and_si128(c, _mm_set1_epi32(0x7FFFFFFF)), far), h, 0x80000000u);
        sum = i ? spu__xr_fma(d, d, sum, 0, 0) : spu__xr_fm(d, d);
    }
    return (uint32_t)_mm_movemask_ps(_mm_castsi128_ps(racacit_broad_u(spu_fcgt(racacit_broad_v(r2), racacit_broad_v(sum)))));
}

#if defined(__AVX2__) && defined(__FMA__)
#define RB_AT 8
typedef __m256 rb_v;
RB_INL rb_v rb_load(const uint8_t* p, uint32_t more)        /* boxes 0-3 in the high half, 4-7 (more = 96; else 0-3 again) in the low one */
{
    return _mm256_castsi256_ps(_mm256_shuffle_epi8(_mm256_inserti128_si256(_mm256_castsi128_si256(racacit_broad_ld(p + more)), racacit_broad_ld(p), 1),
        _mm256_setr_epi8(15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0)));
}
RB_INL rb_v rb_all(__m128i v) { return _mm256_castsi256_ps(_mm256_broadcastsi128_si256(v)); }
RB_INL rb_v rb_add(rb_v a, rb_v b) { return _mm256_add_ps(a, b); }
RB_INL rb_v rb_sub(rb_v a, rb_v b) { return _mm256_sub_ps(a, b); }
RB_INL rb_v rb_mul(rb_v a, rb_v b) { return _mm256_mul_ps(a, b); }
RB_INL rb_v rb_mad(rb_v a, rb_v b, rb_v c) { return _mm256_fmadd_ps(a, b, c); }
RB_INL rb_v rb_msb(rb_v a, rb_v b, rb_v c) { return _mm256_fnmadd_ps(a, b, c); }        /* c - a * b */
RB_INL rb_v rb_or(rb_v a, rb_v b) { return _mm256_or_ps(a, b); }
RB_INL rb_v rb_abs(rb_v a) { return _mm256_and_ps(a, _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF))); }
RB_INL rb_v rb_gt(rb_v a, rb_v b) { return _mm256_cmp_ps(a, b, _CMP_GT_OQ); }
RB_INL rb_v rb_sel(rb_v a, rb_v b, rb_v m) { return _mm256_blendv_ps(a, b, m); }
RB_INL uint32_t rb_mask(rb_v a) { return (uint32_t)_mm256_movemask_ps(a); }
RB_INL __m256i rb_more(__m256i m, rb_v a) { const __m256i x = _mm256_castps_si256(a); return _mm256_max_epu32(m, _mm256_add_epi32(x, x)); }
RB_INL int rb_big(rb_v a, rb_v b, rb_v c, rb_v d, rb_v e, rb_v f)
{
    const __m256i lim = _mm256_set1_epi32(RB_BIG), m = rb_more(rb_more(rb_more(rb_more(rb_more(rb_more(lim, a), b), c), d), e), f);
    return _mm256_movemask_epi8(_mm256_cmpeq_epi32(m, lim)) != -1;
}
#else
#define RB_AT 4
typedef __m128 rb_v;
RB_INL rb_v rb_load(const uint8_t* p, uint32_t more) { (void)more; return _mm_castsi128_ps(racacit_broad_back(racacit_broad_ld(p))); }
RB_INL rb_v rb_all(__m128i v) { return _mm_castsi128_ps(v); }
RB_INL rb_v rb_add(rb_v a, rb_v b) { return _mm_add_ps(a, b); }
RB_INL rb_v rb_sub(rb_v a, rb_v b) { return _mm_sub_ps(a, b); }
RB_INL rb_v rb_mul(rb_v a, rb_v b) { return _mm_mul_ps(a, b); }
RB_INL rb_v rb_mad(rb_v a, rb_v b, rb_v c) { return _mm_castsi128_ps(spu__xr_fma_raw(_mm_castps_si128(a), _mm_castps_si128(b), _mm_castps_si128(c), 0, 0)); }
RB_INL rb_v rb_msb(rb_v a, rb_v b, rb_v c) { return _mm_castsi128_ps(spu__xr_fma_raw(_mm_castps_si128(a), _mm_castps_si128(b), _mm_castps_si128(c), 0x80000000u, 0)); }
RB_INL rb_v rb_or(rb_v a, rb_v b) { return _mm_or_ps(a, b); }
RB_INL rb_v rb_abs(rb_v a) { return _mm_and_ps(a, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))); }
RB_INL rb_v rb_gt(rb_v a, rb_v b) { return _mm_cmpgt_ps(a, b); }
RB_INL rb_v rb_sel(rb_v a, rb_v b, rb_v m) { return _mm_blendv_ps(a, b, m); }
RB_INL uint32_t rb_mask(rb_v a) { return (uint32_t)_mm_movemask_ps(a); }
RB_INL __m128i rb_more(__m128i m, rb_v a) { const __m128i x = _mm_castps_si128(a); return _mm_max_epu32(m, _mm_add_epi32(x, x)); }
RB_INL int rb_big(rb_v a, rb_v b, rb_v c, rb_v d, rb_v e, rb_v f)
{
    const __m128i lim = _mm_set1_epi32(RB_BIG), m = rb_more(rb_more(rb_more(rb_more(rb_more(rb_more(lim, a), b), c), d), e), f);
    return _mm_movemask_epi8(_mm_cmpeq_epi32(m, lim)) != 0xFFFF;
}
#endif

/* RB_AT boxes: the mask, first box on top */
RB_INL uint32_t racacit_broad_seg(const uint8_t* p, uint32_t more, const racacit_broad_shape* s, int thick)
{
    const rb_v x = rb_load(p, more), y = rb_load(p + 16, more), z = rb_load(p + 32, more);
    rb_v hx = rb_load(p + 48, more), hy = rb_load(p + 64, more), hz = rb_load(p + 80, more);
    if (__builtin_expect(rb_big(x, y, z, hx, hy, hz), 0)) {
        const uint32_t m = racacit_broad_seg4(p, s, thick);
        return RB_AT == 8 ? m << 4 | racacit_broad_seg4(p + more, s, thick) : m;
    }
    const rb_v dx = rb_all(s->v[3]), dy = rb_all(s->v[4]), dz = rb_all(s->v[5]), ex = rb_all(s->eps[0]), ey = rb_all(s->eps[1]), ez = rb_all(s->eps[2]);
    const rb_v cx = rb_sub(rb_all(s->v[0]), x), cy = rb_sub(rb_all(s->v[1]), y), cz = rb_sub(rb_all(s->v[2]), z);
    if (thick) { const rb_v t = rb_all(s->v[9]); hx = rb_add(hx, t); hy = rb_add(hy, t); hz = rb_add(hz, t); }
    const rb_v a = rb_msb(cz, dy, rb_mul(cy, dz)), b = rb_msb(cx, dz, rb_mul(cz, dx)), c = rb_msb(cy, dx, rb_mul(cx, dy));
    const rb_v ra = rb_mad(hz, ey, rb_mul(hy, ez)), rb = rb_mad(hx, ez, rb_mul(hz, ex)), rc = rb_mad(hy, ex, rb_mul(hx, ey));
    const rb_v far = rb_or(rb_or(rb_gt(rb_abs(cx), rb_add(hx, rb_all(s->v[6]))), rb_gt(rb_abs(cy), rb_add(hy, rb_all(s->v[7])))), rb_gt(rb_abs(cz), rb_add(hz, rb_all(s->v[8]))));
    const rb_v off = rb_or(rb_or(rb_gt(rb_abs(a), ra), rb_gt(rb_abs(b), rb)), rb_gt(rb_abs(c), rc));
    return ((1u << RB_AT) - 1) ^ rb_mask(rb_or(far, off));
}
RB_INL uint32_t racacit_broad_ball(const uint8_t* p, uint32_t more, const racacit_broad_shape* s, __m128i r2)
{
    const rb_v x = rb_load(p, more), y = rb_load(p + 16, more), z = rb_load(p + 32, more), hx = rb_load(p + 48, more), hy = rb_load(p + 64, more), hz = rb_load(p + 80, more);
    if (__builtin_expect(rb_big(x, y, z, hx, hy, hz), 0)) {
        const uint32_t m = racacit_broad_ball4(p, s, r2);
        return RB_AT == 8 ? m << 4 | racacit_broad_ball4(p + more, s, r2) : m;
    }
    /* from the sphere's centre to the box: 0 along an axis on which the centre lies inside */
    const rb_v cx = rb_abs(rb_sub(x, rb_all(s->v[0]))), cy = rb_abs(rb_sub(y, rb_all(s->v[1]))), cz = rb_abs(rb_sub(z, rb_all(s->v[2])));
    const rb_v ex = rb_sub(rb_sel(hx, cx, rb_gt(cx, rb_abs(hx))), hx), ey = rb_sub(rb_sel(hy, cy, rb_gt(cy, rb_abs(hy))), hy), ez = rb_sub(rb_sel(hz, cz, rb_gt(cz, rb_abs(hz))), hz);
    return rb_mask(rb_gt(rb_all(r2), rb_mad(ez, ez, rb_mad(ey, ey, rb_mul(ex, ex)))));
}

/* kind: 0 = thick segment (0x4650), 1 = segment (0x47E0), 2 = sphere (0x4960) */
RB_INL int racacit_broad_boxes(spu_context* SPU_RESTRICT ctx, int kind)
{
    const u128* const g = ctx->gpr;
    const uint32_t cnt = (g[6]._u32[0] + 3) & ~3u, quads = (cnt + 127) >> 7;
    const uint32_t out = g[3]._u32[0] & SPU_LS_MASK, at = g[4]._u32[0] & SPU_LS_MASK, box = g[5]._u32[0] & SPU_LS_MASK;
    if (!racacit_broad_ok(ctx) || !spu__xr_on() || cnt - 1 >= 8192 || ((out | at | box) & 15u) || at + 0x1A0 > RB_LS || box + 24 * cnt > RB_LS
        || out + 16 * quads > RB_LS || racacit_broad_meet(out, 16 * quads, box, 24 * cnt))
        return 0;
    RACACIT_BROAD_COUNT(5 + kind);
    uint8_t* const ls = SPU_LS_BASE(ctx);
    racacit_broad_shape s;
    __m128i big = _mm_set1_epi32(RB_BIG), r2 = _mm_setzero_si128();
    for (int i = 0; i < 10; i++) {
        s.v[i] = racacit_broad_back(racacit_broad_ld(ls + at + 0x100 + 16 * i));
        if (i == 9 ? kind != 1 : (kind != 2 || i < 3)) big = _mm_max_epu32(big, _mm_add_epi32(s.v[i], s.v[i]));
    }
    if (kind == 2) r2 = spu__xr_fm(s.v[9], s.v[9]);
    else {
        const __m128i e = racacit_broad_back(racacit_broad_ld(ls + 0xC240));
        for (int i = 0; i < 3; i++) { s.eps[i] = spu__xr_fa(s.v[6 + i], e, 0); big = _mm_max_epu32(big, _mm_add_epi32(s.eps[i], s.eps[i])); }
    }
    const int slow = _mm_movemask_epi8(_mm_cmpeq_epi32(big, _mm_set1_epi32(RB_BIG))) != 0xFFFF;
    const uint8_t* p = ls + box;
    uint32_t i = 0;
    if (__builtin_expect(slow, 0)) {
        for (; i < cnt; i += 4, p += 96) {
            const uint32_t m = kind == 2 ? racacit_broad_ball4(p, &s, r2) : racacit_broad_seg4(p, &s, kind == 0);
            if (i & 4) ls[out + (i >> 3)] |= (uint8_t)m; else ls[out + (i >> 3)] = (uint8_t)(m << 4);
        }
    } else {
#define RB_DO(p, more) (kind == 2 ? racacit_broad_ball((p), (more), &s, r2) : racacit_broad_seg((p), (more), &s, kind == 0))
        for (; i + 8 <= cnt; i += 8, p += 192)
            ls[out + (i >> 3)] = (uint8_t)(RB_AT == 8 ? RB_DO(p, 96) : RB_DO(p, 0) << 4 | RB_DO(p + 96, 0));
        if (i < cnt) ls[out + (i >> 3)] = (uint8_t)(RB_AT == 8 ? RB_DO(p, 0) & 0xF0u : RB_DO(p, 0) << 4);
#undef RB_DO
    }
    const uint32_t used = (cnt + 7) >> 3;
    memset(ls + out + used, 0, 16 * quads - used);
    if (kind == 0) {                                     /* as lifted: the last quadword before its last turn */
        const uint32_t turn = (32 - (cnt - 128 * (quads - 1))) >> 3 & 15u;
        uint8_t q[32], r[16];
        memcpy(q, ls + out + 16 * (quads - 1), 16); memcpy(q + 16, q, 16);
        memcpy(r, q + (16 - turn), 16);
        _mm_storeu_si128((__m128i*)ctx->gpr[3]._u32, racacit_broad_rev(racacit_broad_ld(r)));
    } else {
        const __m128i n = _mm_loadu_si128((const __m128i*)g[6]._u32);
        _mm_storeu_si128((__m128i*)ctx->gpr[3]._u32, _mm_add_epi32(_mm_and_si128(_mm_add_epi32(n, _mm_set1_epi32(3)), _mm_set1_epi32(-4)), _mm_set1_epi32(127)));
    }
    return 1;
}
RB_FN int racacit_broad_4650(spu_context* SPU_RESTRICT ctx) { return racacit_broad_boxes(ctx, 0); }
RB_FN int racacit_broad_47e0(spu_context* SPU_RESTRICT ctx) { return racacit_broad_boxes(ctx, 1); }
RB_FN int racacit_broad_4960(spu_context* SPU_RESTRICT ctx) { return racacit_broad_boxes(ctx, 2); }
#undef RB_INL
#undef RB_FN
#undef RB_LS
#undef RB_AT
#undef RB_BIG
#else
#define racacit_broad_3f18(ctx) 0
#define racacit_broad_3ff0(ctx) 0
#define racacit_broad_3e38(ctx) 0
#define racacit_broad_4260(ctx) 0
#define racacit_broad_5fcc(ctx) 0
#define racacit_broad_4650(ctx) 0
#define racacit_broad_47e0(ctx) 0
#define racacit_broad_4960(ctx) 0
#endif
#endif
