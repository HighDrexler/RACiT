/* racacit_native_broad.h -- 2026-12-24: NEON forms of the small loops of job_B9B580, the collision job that answers the
 * main thread's questions ("which triangles are near this box, this ray?"). Included by spu_recomp.c through
 * scripts/android_native_cull.py (idempotent; run it again after the lifter or the android_spu_fast passes rewrite
 * that file). The loops the PC has by hand (rac-acit, game/spu_native/racacit_native_broad.h), written for ARM.
 *
 * The main thread asks some 70 times a frame and waits for each answer (func_00555EAC), so what is saved here is saved
 * twice; with "Collision on the main thread" it runs part of the job itself.
 *   0x3F18  a list of cells to the list of their triangles: each cell's first number and count, counted out
 *   0x3E38  how many bits are set in each of a few stretches of a bit map (lifted: one bit a pass)
 *   0x3FF0  the 32-byte records of a list of numbers, one after the other
 *   0x4260  those records, 4 at a time, to 6 vectors (x x x x, y y y y, ...), in place
 *   0x4650, 0x47E0, 0x4960  boxes against a thick segment, a segment and a sphere, 4 at a time, one bit each
 *   0x5FCC  the numbers of a list whose bit is set, packed
 *
 * What is the same as lifted: every byte of local store, pc, the way out and r3 where the function has a result (its
 * first word for 0x3E38 and 0x5FCC): game/tests/test_native_broad.c. The other registers the lifted loops leave behind
 * are not made: no caller reads one before writing it (checked over the whole module by the PC session).
 *
 * The lifted code runs instead whenever something is not as expected: an interrupt waiting, other tables, places that
 * wrap or overlap where the order of reads and writes would show. A form may find that out halfway: what it has written
 * until then is what the lifted code writes too, and nothing it reads has changed. RACACIT_NATIVE_BROAD=0 turns these
 * forms off. */
#ifndef RACACIT_NATIVE_BROAD_H
#define RACACIT_NATIVE_BROAD_H
#if defined(__ARM_NEON) || defined(RACACIT_CULL_SHIM)
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#ifndef RACACIT_BROAD_COUNT              /* the test counts for itself */
extern uint32_t g_racacit_cull_n[16][16]; /* spu_channels.c, a line per lane: 4 = calls done here, 5 = calls made ("[native]" in the log) */
#define RACACIT_BROAD_ROW (g_racacit_cull_n[((uint64_t)(uintptr_t)ctx * 0x9E3779B97F4A7C15ull) >> 60])
#define RACACIT_BROAD_COUNT(i) ((void)((i) < 8 ? RACACIT_BROAD_ROW[4]++ : 0))
#define RACACIT_BROAD_CALL() ((void)RACACIT_BROAD_ROW[5]++)
#else
#define RACACIT_BROAD_CALL() ((void)0)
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
/* no interrupt that the lifted loops would take at their next pass, and not turned off? */
RB_INL int racacit_broad_ok(const spu_context* ctx) { return !(ctx->int_enable && (ctx->event_status & ctx->event_mask)) && racacit_broad_on(); }
RB_INL uint32_t racacit_broad_16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return __builtin_bswap16(v); }
RB_INL uint32x4_t racacit_broad_ld(const uint8_t* p) { return vreinterpretq_u32_u8(vld1q_u8(p)); }        /* as in the local store */
RB_INL void racacit_broad_st(uint8_t* p, uint32x4_t v) { vst1q_u8(p, vreinterpretq_u8_u32(v)); }
RB_INL uint32x4_t racacit_broad_rev(uint32x4_t v) { return vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(v))); }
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
    RACACIT_BROAD_CALL();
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
    static const uint16_t step[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    const uint16x8_t up = vld1q_u16(step), eight = vdupq_n_u16(8);
    uint8_t* p = ls + out;
    uint8_t* const end = p + 2 * total;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t cnt = run[i] & 0xFFFFu;
        uint32_t k = run[i] >> 16;
        uint16x8_t v = vaddq_u16(vdupq_n_u16((uint16_t)k), up);
        uint8_t* const next = p + 2 * cnt;
        /* 8 numbers at a time; those too many are the next runs' places, near the end they are left out */
        while (__builtin_expect(end - p >= 16, 1)) {
            vst1q_u8(p, vrev16q_u8(vreinterpretq_u8_u16(v)));
            if (__builtin_expect(next - p <= 16, 1)) goto done;
            p += 16; k += 8; v = vaddq_u16(v, eight);
        }
        for (; p < next; p += 2, k++) { const uint16_t h = __builtin_bswap16((uint16_t)k); memcpy(p, &h, 2); }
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
    RACACIT_BROAD_CALL();
    if (!racacit_broad_ok(ctx) || !n || ((out | from) & 15u) || (list & 1u) || out + len > RB_LS || list + 2 * n > RB_LS
        || racacit_broad_meet(out, len, list, 2 * n))
        return 0;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint8_t* q = ls + out;
    uint32x4_t b = vdupq_n_u32(0);
    for (uint32_t i = 0; i < n; i++, q += 32) {
        const uint32_t at = (from + 32 * racacit_broad_16(ls + list + 2 * i)) & SPU_LS_MASK;
        if (__builtin_expect(at - out + 31 < len + 31 || at > RB_LS - 32, 0)) return 0;
        const uint32x4_t a = racacit_broad_ld(ls + at);
        b = racacit_broad_ld(ls + at + 16);
        racacit_broad_st(q, a); racacit_broad_st(q + 16, b);
    }
    RACACIT_BROAD_COUNT(1);
    vst1q_u32(ctx->gpr[3]._u32, racacit_broad_rev(b));                 /* as lifted */
    return 1;
}

/* ---- 0x3E38: r4 = r6 lengths (halfwords) of stretches that follow each other in the bit map at r5; their set bits
 * go to r3 (often the same place). Returns the sum. ---- */
RB_FN int racacit_broad_3e38(spu_context* SPU_RESTRICT ctx)
{
    const u128* const g = ctx->gpr;
    const uint32_t n = g[6]._u32[0], out = g[3]._u32[0] & SPU_LS_MASK, len = g[4]._u32[0] & SPU_LS_MASK, map = g[5]._u32[0] & SPU_LS_MASK;
    RACACIT_BROAD_CALL();
    if (!racacit_broad_ok(ctx) || n - 1 >= 256 || ((out | len) & 1u) || out + 2 * n > RB_LS || len + 2 * n > RB_LS
        || (out > len && out < len + 2 * n))
        return 0;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint32_t bits = 0;
    for (uint32_t i = 0; i < n; i++) bits += racacit_broad_16(ls + len + 2 * i);
    if (map + (bits >> 3) + 16 > RB_LS || racacit_broad_meet(map, (bits + 7) >> 3, out, 2 * n)) return 0;
    RACACIT_BROAD_COUNT(2);
    static const uint8_t ends[16] = { 8, 16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 96, 104, 112, 120, 128 };
    const uint8x16_t to = vld1q_u8(ends), ones = vdupq_n_u8(255);
    uint32_t at = 0, sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t left = racacit_broad_16(ls + len + 2 * i);
        const uint8_t* p = ls + map + (at >> 3);
        uint32_t end = (at & 7u) + left;                               /* bits from p on, the stretch's last one included */
        uint32_t set = 0u - (uint32_t)__builtin_popcount((uint32_t)p[0] >> (8 - (at & 7u)));      /* what lies before the first one */
        for (; end > 128; end -= 128, p += 16) set += vaddvq_u8(vcntq_u8(vld1q_u8(p)));
        /* of the last 16 bytes the first `end` bits: each byte's mask is ones moved up by what is too many (8 or more: none) */
        const uint8x16_t keep = vshlq_u8(ones, vreinterpretq_s8_u8(vqsubq_u8(to, vdupq_n_u8((uint8_t)end))));
        set += vaddvq_u8(vcntq_u8(vandq_u8(vld1q_u8(p), keep)));
        at += left;
        const uint16_t v = __builtin_bswap16((uint16_t)set);
        memcpy(ls + out + 2 * i, &v, 2);
        sum += set;
    }
    racacit_broad_r3(ctx, sum, 0);
    return 1;
}

/* ---- 0x4260: r4 records of 32 bytes (two vectors) at r3, 4 at a time (128 bytes), to 6 vectors (96 bytes), in place.
 * The first shuffle's last byte is 0x16, not 0x17, in the game's data: kept (the last byte of d's x and z, c's and d's y). ---- */
static const uint8_t s_racacit_broad_c180[32] = {
    0x00,0x01,0x02,0x03,0x10,0x11,0x12,0x13,0x04,0x05,0x06,0x07,0x14,0x15,0x16,0x16, 0x08,0x09,0x0a,0x0b,0x18,0x19,0x1a,0x1b,0x0c,0x0d,0x0e,0x0f,0x1c,0x1d,0x1e,0x1f };
RB_FN int racacit_broad_4260(spu_context* SPU_RESTRICT ctx)
{
    const uint32_t n = ctx->gpr[4]._u32[0], at = ctx->gpr[3]._u32[0] & SPU_LS_MASK, m = (n + 3) >> 2;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    RACACIT_BROAD_CALL();
    if (!racacit_broad_ok(ctx) || n - 1 >= 4096 || (at & 15u) || at + 128 * m > RB_LS || memcmp(ls + 0xC180, s_racacit_broad_c180, 32)) return 0;
    RACACIT_BROAD_COUNT(3);
    static const uint8_t xz[16] = { 0,1,2,3,4,5,6,7, 16,17,18,19, 20,21,22,22 }, y[16] = { 8,9,10,11,12,13,14,15, 24,25,26,26, 28,29,30,30 };
    const uint8x16_t ixz = vld1q_u8(xz), iy = vld1q_u8(y);
    const uint8_t* p = ls + at;
    uint8_t* q = ls + at;
    uint8x16_t first = vdupq_n_u8(0);
    for (uint32_t i = 0; i < m; i++, p += 128, q += 96) {
        const uint32x4_t a0 = racacit_broad_ld(p), a1 = racacit_broad_ld(p + 16), b0 = racacit_broad_ld(p + 32), b1 = racacit_broad_ld(p + 48);
        const uint32x4_t c0 = racacit_broad_ld(p + 64), c1 = racacit_broad_ld(p + 80), d0 = racacit_broad_ld(p + 96), d1 = racacit_broad_ld(p + 112);
        uint8x16x2_t lo0, hi0, lo1, hi1;                               /* x x y y and z z w w of a b and of c d */
        lo0.val[0] = vreinterpretq_u8_u32(vzip1q_u32(a0, b0)); lo0.val[1] = vreinterpretq_u8_u32(vzip1q_u32(c0, d0));
        hi0.val[0] = vreinterpretq_u8_u32(vzip2q_u32(a0, b0)); hi0.val[1] = vreinterpretq_u8_u32(vzip2q_u32(c0, d0));
        lo1.val[0] = vreinterpretq_u8_u32(vzip1q_u32(a1, b1)); lo1.val[1] = vreinterpretq_u8_u32(vzip1q_u32(c1, d1));
        hi1.val[0] = vreinterpretq_u8_u32(vzip2q_u32(a1, b1)); hi1.val[1] = vreinterpretq_u8_u32(vzip2q_u32(c1, d1));
        first = vqtbl2q_u8(lo0, ixz);
        vst1q_u8(q, first); vst1q_u8(q + 16, vqtbl2q_u8(lo0, iy)); vst1q_u8(q + 32, vqtbl2q_u8(hi0, ixz));
        vst1q_u8(q + 48, vqtbl2q_u8(lo1, ixz)); vst1q_u8(q + 64, vqtbl2q_u8(lo1, iy)); vst1q_u8(q + 80, vqtbl2q_u8(hi1, ixz));
    }
    vst1q_u32(ctx->gpr[3]._u32, vreinterpretq_u32_u8(vrev32q_u8(first)));
    return 1;
}

/* ---- 0x5FCC: of r6 halfwords at r4 (a quadword start), the ones whose bit is set in the map at r5, packed at r3
 * (often the same place); zeros up to the end of the last two quadwords written. Returns how many.
 * The job's table at 0xC310 has 4 bytes for each 8 bits of the map: the numbers + 8 of the halfwords to keep, a nibble
 * each (0 to 3 in the low ones, 4 to 7 in the high ones), 0 for no more. The shuffle is made from it as the job does. ---- */
static const uint8_t s_racacit_broad_c710[16] = { 0,1,0,1, 0,1,0,1, 0,5,0,5, 0,5,0,5 };
static const uint8_t s_racacit_broad_c740[16] = { 0,0,1,1, 2,2,3,3, 0,0,1,1, 2,2,3,3 };
RB_FN int racacit_broad_5fcc(spu_context* SPU_RESTRICT ctx)
{
    const u128* const g = ctx->gpr;
    const uint32_t n = g[6]._u32[0], out = g[3]._u32[0] & SPU_LS_MASK, in = g[4]._u32[0] & SPU_LS_MASK, map = g[5]._u32[0] & SPU_LS_MASK;
    const uint32_t m = (n + 7) >> 3, first = out & ~15u, len = 16 * m + 32;   /* m passes; what may be written: [first, first + len) */
    uint8_t* const ls = SPU_LS_BASE(ctx);
    RACACIT_BROAD_CALL();
    if (!racacit_broad_ok(ctx) || n - 1 >= 65536 || (out & 1u) || (in & 15u) || first + len > RB_LS || in + 16 * m + 16 > RB_LS || map + m > RB_LS
        || (out > in && out < in + 16 * m) || racacit_broad_meet(first, len, map, m) || racacit_broad_meet(first, len, 0xC310, 0x440)
        || memcmp(ls + 0xC710, s_racacit_broad_c710, 16) || memcmp(ls + 0xC740, s_racacit_broad_c740, 16))
        return 0;
    /* no more kept than bits set, whatever the table says? Before anything is written: in place, the lifted loop could not start over */
    static const uint32_t none[9] = { 0x88888888u, 0x88888880u, 0x88888080u, 0x88808080u, 0x80808080u, 0x80808000u, 0x80800000u, 0x80000000u, 0 };
    uint32_t other = 0;
    for (uint32_t i = 0; i < m; i++) {
        const uint32_t b = ls[map + i];
        uint32_t w; memcpy(&w, ls + 0xC310 + 4 * b, 4);
        other |= w & none[__builtin_popcount(b)];
    }
    if (other) return 0;
    RACACIT_BROAD_COUNT(4);
    static const int8_t nib[16] = { 1,1,1,1,1,1,1,1, -3,-3,-3,-3,-3,-3,-3,-3 };
    static const uint8_t odd[16] = { 16,17,16,17,16,17,16,17, 16,17,16,17,16,17,16,17 };      /* + 16: not kept = past the end = 0 */
    const uint8x16_t twice = vld1q_u8(s_racacit_broad_c740), bits = vdupq_n_u8(0x1E), low = vld1q_u8(odd);
    const int8x16_t move = vld1q_s8(nib);
    uint32_t at = out, last = 0, b = 0;
    uint8x16_t src = vld1q_u8(ls + in);
    for (uint32_t i = 0; i < m; i++) {
        b = ls[map + i];
        uint32_t w; memcpy(&w, ls + 0xC310 + 4 * b, 4);
        const uint8x16_t next = vld1q_u8(ls + in + 16 * i + 16);
        const uint8x16_t from = vqtbl1q_u8(vreinterpretq_u8_u32(vdupq_n_u32(w)), twice);
        vst1q_u8(ls + at, vqtbl1q_u8(src, veorq_u8(vandq_u8(vshlq_u8(from, move), bits), low)));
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
 * same rounding. The lifted ones (SPU_XF_APPROX) differ from the plain instructions only in that a number with
 * exponent 255 counts as +-FLT_MAX in a product and as a subtrahend. Such a number in the shape is looked for once.
 * In a box it leaves its mark: through the sums and products of the fast form it stays exponent 255, whatever it meets, and
 * no other number becomes one (toward zero, too large = FLT_MAX; to nearest it is found and only costs time). So the
 * largest result is kept, and when it says so all boxes are done again with the lifted code's own operations. ---- */
#define RB_E255 0x7F800000u
typedef struct { uint32x4_t v[10], eps[3], r2; } racacit_broad_shape;
RB_INL float32x4_t rb_f(uint32x4_t v) { return vreinterpretq_f32_u32(v); }
RB_INL uint32x4_t rb_u(float32x4_t v) { return vreinterpretq_u32_f32(v); }
RB_INL float32x4_t rb_load(const uint8_t* p) { return rb_f(racacit_broad_rev(racacit_broad_ld(p))); }
RB_INL uint32x4_t rb_cgt(float32x4_t a, float32x4_t b) { return vcgtq_s32(vreinterpretq_s32_f32(a), vreinterpretq_s32_f32(b)); }  /* as lifted: compared as integers */

/* the masks of 8 boxes as 8 bits, the first on top */
RB_INL uint8_t rb_byte(uint32x4_t a, uint32x4_t b, uint16x8_t bits)
{ return (uint8_t)vaddvq_u16(vandq_u16(vuzp1q_u16(vreinterpretq_u16_u32(a), vreinterpretq_u16_u32(b)), bits)); }

/* 4 boxes: all ones where they are apart; big: the largest number that could have come from an exponent of 255 */
RB_INL uint32x4_t racacit_broad_seg(const uint8_t* p, const racacit_broad_shape* s, uint32x4_t* big, const int thick)
{
    const float32x4_t cx = vsubq_f32(rb_f(s->v[0]), rb_load(p)), cy = vsubq_f32(rb_f(s->v[1]), rb_load(p + 16)), cz = vsubq_f32(rb_f(s->v[2]), rb_load(p + 32));
    float32x4_t hx = rb_load(p + 48), hy = rb_load(p + 64), hz = rb_load(p + 80);
    if (thick) { const float32x4_t t = rb_f(s->v[9]); hx = vaddq_f32(hx, t); hy = vaddq_f32(hy, t); hz = vaddq_f32(hz, t); }
    const float32x4_t dx = rb_f(s->v[3]), dy = rb_f(s->v[4]), dz = rb_f(s->v[5]), ex = rb_f(s->eps[0]), ey = rb_f(s->eps[1]), ez = rb_f(s->eps[2]);
    const float32x4_t a = vabsq_f32(vfmsq_f32(vmulq_f32(cy, dz), cz, dy)), b = vabsq_f32(vfmsq_f32(vmulq_f32(cz, dx), cx, dz)), c = vabsq_f32(vfmsq_f32(vmulq_f32(cx, dy), cy, dx));
    const float32x4_t ra = vfmaq_f32(vmulq_f32(hy, ez), hz, ey), rb = vfmaq_f32(vmulq_f32(hz, ex), hx, ez), rc = vfmaq_f32(vmulq_f32(hx, ey), hy, ex);
    /* y and z of a box are in a and ra, x (and z) in b and rb */
    *big = vmaxq_u32(vmaxq_u32(*big, vmaxq_u32(rb_u(a), rb_u(b))), vmaxq_u32(rb_u(vabsq_f32(ra)), rb_u(vabsq_f32(rb))));
    const uint32x4_t far = vorrq_u32(vorrq_u32(rb_cgt(vabsq_f32(cx), vaddq_f32(hx, rb_f(s->v[6]))), rb_cgt(vabsq_f32(cy), vaddq_f32(hy, rb_f(s->v[7])))),
                                     rb_cgt(vabsq_f32(cz), vaddq_f32(hz, rb_f(s->v[8]))));
    return vorrq_u32(far, vorrq_u32(vorrq_u32(rb_cgt(a, ra), rb_cgt(b, rb)), rb_cgt(c, rc)));
}
/* 4 boxes: all ones where the sphere touches them. A half size with exponent 255 needs no second look: the sum is then a NaN
 * here, FLT_MAX as lifted, and either way they do not touch. */
RB_INL uint32x4_t racacit_broad_ball(const uint8_t* p, const racacit_broad_shape* s, uint32x4_t* big)
{
    float32x4_t sum = rb_f(vdupq_n_u32(0));
    for (int i = 0; i < 3; i++) {
        /* from the sphere's centre to the box: 0 along an axis on which the centre lies inside */
        const float32x4_t c = vabsq_f32(vsubq_f32(rb_load(p + 16 * i), rb_f(s->v[i]))), h = rb_load(p + 48 + 16 * i);
        const float32x4_t d = vsubq_f32(rb_f(vbslq_u32(vcgtq_f32(c, vabsq_f32(h)), rb_u(c), rb_u(h))), h);
        sum = i ? vfmaq_f32(sum, d, d) : vmulq_f32(d, d);
        *big = vmaxq_u32(*big, rb_u(c));
    }
    return vcgtq_f32(rb_f(s->r2), sum);
}

/* the same with the lifted code's operations */
RB_INL u128 rb_get(uint32x4_t v) { u128 r; vst1q_u32(r._u32, v); return r; }
RB_INL uint32x4_t rb_put(u128 v) { return vld1q_u32(v._u32); }
RB_INL u128 rb_box(const uint8_t* p) { return rb_get(racacit_broad_rev(racacit_broad_ld(p))); }
RB_FN uint32x4_t racacit_broad_seg_slow(const uint8_t* p, const racacit_broad_shape* s, int thick)
{
    u128 v[10], e[3], c[3], h[3];
    const u128 sign = rb_get(vdupq_n_u32(0x80000000u));
    uint32x4_t out = vdupq_n_u32(0);
    for (int i = 0; i < 10; i++) v[i] = rb_get(s->v[i]);
    for (int i = 0; i < 3; i++) {
        e[i] = rb_get(s->eps[i]); c[i] = spu_fs(v[i], rb_box(p + 16 * i)); h[i] = rb_box(p + 48 + 16 * i);
        if (thick) h[i] = spu_fa(h[i], v[9]);
        out = vorrq_u32(out, rb_put(spu_cgt(spu_andc(c[i], sign), spu_fa(h[i], v[6 + i]))));
    }
    for (int i = 0; i < 3; i++) {                                      /* i: the axis; j, k: the two others in turn */
        const int j = (i + 1) % 3, k = (i + 2) % 3;
        const u128 off = spu_fnms(c[k], v[3 + j], spu_fm(c[j], v[3 + k])), r = spu_fma(h[k], e[j], spu_fm(h[j], e[k]));
        out = vorrq_u32(out, rb_put(spu_cgt(spu_andc(off, sign), r)));
    }
    return out;
}
RB_FN uint32x4_t racacit_broad_ball_slow(const uint8_t* p, const racacit_broad_shape* s)
{
    const u128 sign = rb_get(vdupq_n_u32(0x80000000u));
    u128 sum = rb_get(vdupq_n_u32(0));
    for (int i = 0; i < 3; i++) {
        const u128 h = rb_box(p + 48 + 16 * i), c = spu_fs(rb_box(p + 16 * i), rb_get(s->v[i]));
        const u128 d = spu_fs(spu_selb(h, spu_andc(c, sign), spu_fcmgt(c, h)), h);
        sum = i ? spu_fma(d, d, sum) : spu_fm(d, d);
    }
    return rb_put(spu_fcgt(rb_get(s->r2), sum));
}

/* kind: 0 = thick segment (0x4650), 1 = segment (0x47E0), 2 = sphere (0x4960) */
RB_INL int racacit_broad_boxes(spu_context* SPU_RESTRICT ctx, const int kind)
{
    const u128* const g = ctx->gpr;
    const uint32_t cnt = (g[6]._u32[0] + 3) & ~3u, quads = (cnt + 127) >> 7;
    const uint32_t out = g[3]._u32[0] & SPU_LS_MASK, at = g[4]._u32[0] & SPU_LS_MASK, box = g[5]._u32[0] & SPU_LS_MASK;
    RACACIT_BROAD_CALL();
    if (!racacit_broad_ok(ctx) || cnt - 1 >= 8192 || ((out | at | box) & 15u) || at + 0x1A0 > RB_LS || box + 24 * cnt > RB_LS
        || out + 16 * quads > RB_LS || racacit_broad_meet(out, 16 * quads, box, 24 * cnt))
        return 0;
    RACACIT_BROAD_COUNT(5 + kind);
    uint8_t* const ls = SPU_LS_BASE(ctx);
    static const uint16_t bit[8] = { 128, 64, 32, 16, 8, 4, 2, 1 };
    const uint16x8_t bits = vld1q_u16(bit);
    const uint32x4_t mag = vdupq_n_u32(0x7FFFFFFFu), flip = vdupq_n_u32(kind == 2 ? 0 : ~0u);
    racacit_broad_shape s;
    uint32x4_t big = vdupq_n_u32(0);
    for (int i = 0; i < 10; i++) {
        s.v[i] = racacit_broad_rev(racacit_broad_ld(ls + at + 0x100 + 16 * i));
        if (i == 9 ? kind != 1 : (kind != 2 || i < 3)) big = vmaxq_u32(big, vandq_u32(s.v[i], mag));
    }
    s.r2 = s.eps[0] = s.eps[1] = s.eps[2] = vdupq_n_u32(0);
    if (kind == 2) s.r2 = rb_put(spu_fm(rb_get(s.v[9]), rb_get(s.v[9])));
    else {
        const float32x4_t e = rb_load(ls + 0xC240);
        for (int i = 0; i < 3; i++) { s.eps[i] = rb_u(vaddq_f32(rb_f(s.v[6 + i]), e)); big = vmaxq_u32(big, vandq_u32(s.eps[i], mag)); }
    }
    big = vmaxq_u32(big, vandq_u32(s.r2, mag));
    int slow = vmaxvq_u32(big) >= RB_E255;
    if (__builtin_expect(!slow, 1)) {
        const uint8_t* p = ls + box;
        uint8_t* q = ls + out;
#define RB_DO(p) veorq_u32(kind == 2 ? racacit_broad_ball((p), &s, &big) : racacit_broad_seg((p), &s, &big, kind == 0), flip)
        for (uint32_t i = cnt >> 3; i; i--, p += 192) {
            const uint32x4_t a = RB_DO(p), b = RB_DO(p + 96);
            *q++ = rb_byte(a, b, bits);
        }
        if (cnt & 4u) { const uint32x4_t a = RB_DO(p); *q = rb_byte(a, vdupq_n_u32(0), bits); }
#undef RB_DO
        slow = vmaxvq_u32(big) >= RB_E255;
    }
    if (__builtin_expect(slow, 0)) {
        RACACIT_BROAD_COUNT(8);
        for (uint32_t i = 0; i < cnt; i += 4) {
            const uint8_t* const p = ls + box + 24 * i;
            const uint32x4_t a = veorq_u32(kind == 2 ? racacit_broad_ball_slow(p, &s) : racacit_broad_seg_slow(p, &s, kind == 0), flip);
            const uint8_t m = rb_byte(a, vdupq_n_u32(0), bits);
            if (i & 4) ls[out + (i >> 3)] |= (uint8_t)(m >> 4); else ls[out + (i >> 3)] = m;
        }
    }
    const uint32_t used = (cnt + 7) >> 3;
    memset(ls + out + used, 0, 16 * quads - used);
    if (kind == 0) {                                     /* as lifted: the last quadword before its last turn */
        const uint32_t turn = (32 - (cnt - 128 * (quads - 1))) >> 3 & 15u;
        uint8_t q[32];
        memcpy(q, ls + out + 16 * (quads - 1), 16); memcpy(q + 16, q, 16);
        vst1q_u32(ctx->gpr[3]._u32, racacit_broad_rev(racacit_broad_ld(q + (16 - turn))));
    } else for (int i = 0; i < 4; i++) ctx->gpr[3]._u32[i] = ((g[6]._u32[i] + 3) & ~3u) + 127;
    return 1;
}
RB_FN int racacit_broad_4650(spu_context* SPU_RESTRICT ctx) { return racacit_broad_boxes(ctx, 0); }
RB_FN int racacit_broad_47e0(spu_context* SPU_RESTRICT ctx) { return racacit_broad_boxes(ctx, 1); }
RB_FN int racacit_broad_4960(spu_context* SPU_RESTRICT ctx) { return racacit_broad_boxes(ctx, 2); }
#undef RB_INL
#undef RB_FN
#undef RB_LS
#undef RB_E255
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
