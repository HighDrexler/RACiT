/* Into the Nexus: the game's hottest SPU loops written for the host's vector unit.
 *
 * scripts/android/spu_passes.py puts the calls into the lifted jobs; each function here does what the lifted loop does,
 * to the same bytes of local store and the same result register, or returns 0 having changed nothing, and the lifted loop
 * runs. They run inside an SPU job, so the FPCR (MXCSR on the PC) is the SPU's: toward zero, denormals to zero. The float
 * steps are the original's, fused where it fuses, in its order: a triangle on the edge of being culled falls the same way.
 *
 * NEXUS_SPU_NATIVE=0 leaves them out. NEXUS_SPU_NATIVE_CHECK=1 (the Windows test build) runs the lifted loop as well and
 * compares all of local store and the result: "[spu-native] checked" in the log every 100,000 calls, and what differed.
 *
 * job_C7CA00 is the PS3 SDK's Edge Geometry (three lanes of it a frame, the job the main thread waits for most):
 *   0x120  its vertex transform: int16 x y z at a stride of 20 bytes -> { clip code, x, y, w }
 *   0x3C0  its triangle culling: outside one clip plane, or facing away -> dropped; the kept indices are packed
 * spu_0001 is the game's sound mixer:
 *   0xF708 the compiler library's double division (the SPU has none): ~3,600 instructions, 11,000 times a second */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spu_context.h"
#include "spu_helpers.h"
#if defined(__aarch64__)
#include <arm_neon.h>
#else
#include "neon_shim.h"
#endif

#define AI static inline __attribute__((always_inline))
#define LS_BYTES 0x40000u

typedef struct { uint8_t c[24]; uint8_t bytes; uint8_t pad[7]; } pack_row;
/* [half][which of the half's four triangles stay, bit 0 the first]: table-lookup controls and the bytes they make */
static const pack_row __attribute__((aligned(64))) s_pack[2][16] = { {
    { { 255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255 }, 0, },
    { { 0,1,2,3,4,5,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255 }, 6, },
    { { 6,7,8,9,10,11,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255 }, 6, },
    { { 0,1,2,3,4,5,6,7,8,9,10,11,255,255,255,255,255,255,255,255,255,255,255,255 }, 12, },
    { { 12,13,14,15,16,17,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255 }, 6, },
    { { 0,1,2,3,4,5,12,13,14,15,16,17,255,255,255,255,255,255,255,255,255,255,255,255 }, 12, },
    { { 6,7,8,9,10,11,12,13,14,15,16,17,255,255,255,255,255,255,255,255,255,255,255,255 }, 12, },
    { { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,255,255,255,255,255,255 }, 18, },
    { { 18,19,20,21,22,23,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255 }, 6, },
    { { 0,1,2,3,4,5,18,19,20,21,22,23,255,255,255,255,255,255,255,255,255,255,255,255 }, 12, },
    { { 6,7,8,9,10,11,18,19,20,21,22,23,255,255,255,255,255,255,255,255,255,255,255,255 }, 12, },
    { { 0,1,2,3,4,5,6,7,8,9,10,11,18,19,20,21,22,23,255,255,255,255,255,255 }, 18, },
    { { 12,13,14,15,16,17,18,19,20,21,22,23,255,255,255,255,255,255,255,255,255,255,255,255 }, 12, },
    { { 0,1,2,3,4,5,12,13,14,15,16,17,18,19,20,21,22,23,255,255,255,255,255,255 }, 18, },
    { { 6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,255,255,255,255,255,255 }, 18, },
    { { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23 }, 24, },
}, {
    { { 255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255 }, 0, },
    { { 8,9,10,11,12,13,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255 }, 6, },
    { { 14,15,16,17,18,19,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255 }, 6, },
    { { 8,9,10,11,12,13,14,15,16,17,18,19,255,255,255,255,255,255,255,255,255,255,255,255 }, 12, },
    { { 20,21,22,23,24,25,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255 }, 6, },
    { { 8,9,10,11,12,13,20,21,22,23,24,25,255,255,255,255,255,255,255,255,255,255,255,255 }, 12, },
    { { 14,15,16,17,18,19,20,21,22,23,24,25,255,255,255,255,255,255,255,255,255,255,255,255 }, 12, },
    { { 8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,255,255,255,255,255,255 }, 18, },
    { { 26,27,28,29,30,31,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255 }, 6, },
    { { 8,9,10,11,12,13,26,27,28,29,30,31,255,255,255,255,255,255,255,255,255,255,255,255 }, 12, },
    { { 14,15,16,17,18,19,26,27,28,29,30,31,255,255,255,255,255,255,255,255,255,255,255,255 }, 12, },
    { { 8,9,10,11,12,13,14,15,16,17,18,19,26,27,28,29,30,31,255,255,255,255,255,255 }, 18, },
    { { 20,21,22,23,24,25,26,27,28,29,30,31,255,255,255,255,255,255,255,255,255,255,255,255 }, 12, },
    { { 8,9,10,11,12,13,20,21,22,23,24,25,26,27,28,29,30,31,255,255,255,255,255,255 }, 18, },
    { { 14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,255,255,255,255,255,255 }, 18, },
    { { 8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31 }, 24, },
} };

/* An operand with exponent 255 as the SPU multiplies it (spu_helpers.h, SPU_XF_APPROX): the largest number. */
AI float32x4_t big_n(float32x4_t v)
{
    const uint32x4_t u = vreinterpretq_u32_f32(v), e = vandq_u32(u, vdupq_n_u32(0x7F800000u));
    const uint32x4_t m = vceqzq_u32(veorq_u32(e, vdupq_n_u32(0x7F800000u)));
    return vreinterpretq_f32_u32(vbslq_u32(m, vaddq_u32(vandq_u32(u, vdupq_n_u32(0x80000000u)), vdupq_n_u32(0x7F7FFFFFu)), u));
}

/* 0x120: r3 the vertices, r4 where the results go, r5 how many (four at a time), r6-r9 the matrix rows for x y z w */
static int xform(uint8_t* ls, uint32_t in, uint32_t out, int32_t count, const u128* m6)
{
    const int32_t n = (count + 3) >> 2;
    in &= ~3u;
    if (n <= 0 || n > 0x1000 || in >= LS_BYTES || out >= LS_BYTES || (out & 15) || in + 80u * (uint32_t)n > LS_BYTES || out + 64u * (uint32_t)n > LS_BYTES) return 0;
    const float32x4_t ax = vld1q_f32(m6[0]._f32), ay = vld1q_f32(m6[1]._f32), az = vld1q_f32(m6[2]._f32), aw = vld1q_f32(m6[3]._f32);
    const float32x4_t mx = big_n(ax), my = big_n(ay), mz = big_n(az), mw = big_n(aw);
    const float32x4_t tx = vdupq_laneq_f32(ax, 3), ty = vdupq_laneq_f32(ay, 3), tz = vdupq_laneq_f32(az, 3), tw = vdupq_laneq_f32(aw, 3);
    const uint32x4_t sign = vdupq_n_u32(0x80000000u);
    static const uint8_t code_b[16] __attribute__((aligned(16))) = { 3, 19, 35, 255, 7, 23, 39, 255, 11, 27, 43, 255, 15, 31, 47, 255 };
    const uint8x16_t code_c = vld1q_u8(code_b);
    const uint8_t* p = ls + in;
    uint8_t* q = ls + out;
    for (int32_t i = 0; i < n; i++, p += 80, q += 64) {
        const uint16x4_t v0 = vreinterpret_u16_u8(vld1_u8(p)), v1 = vreinterpret_u16_u8(vld1_u8(p + 20));
        const uint16x4_t v2 = vreinterpret_u16_u8(vld1_u8(p + 40)), v3 = vreinterpret_u16_u8(vld1_u8(p + 60));
        const uint16x4_t a = vzip1_u16(v0, v2), b = vzip1_u16(v1, v3), c = vzip2_u16(v0, v2), d = vzip2_u16(v1, v3);
#define F(v) vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_u8(vrev16_u8(vreinterpret_u8_u16(v)))))
        const float32x4_t x = F(vzip1_u16(a, b)), y = F(vzip2_u16(a, b)), z = F(vzip1_u16(c, d));
#undef F
#define ROW(m, t) vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(t, x, m, 0), y, m, 1), z, m, 2)
        const float32x4_t cx = ROW(mx, tx), cy = ROW(my, ty), cz = ROW(mz, tz), cw = ROW(mw, tw);
#undef ROW
        /* one byte an axis: 0x80 below -w (z: below 0), 0x7F above w */
        const uint8x16x3_t f = { {
            vreinterpretq_u8_u32(vbslq_u32(sign, vreinterpretq_u32_f32(vaddq_f32(cx, cw)), vcgtq_f32(cx, cw))),
            vreinterpretq_u8_u32(vbslq_u32(sign, vreinterpretq_u32_f32(vaddq_f32(cy, cw)), vcgtq_f32(cy, cw))),
            vreinterpretq_u8_u32(vbslq_u32(sign, vreinterpretq_u32_f32(cz), vcgtq_f32(cz, cw))) } };
        const uint32x4_t code = vreinterpretq_u32_u8(vqtbl3q_u8(f, code_c));
#define BE(v) vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(vreinterpretq_u32_f32(v))))
        const uint32x4_t bx = BE(cx), by = BE(cy), bw = BE(cw);
#undef BE
        const uint32x4_t e0 = vzip1q_u32(code, by), e1 = vzip1q_u32(bx, bw), e2 = vzip2q_u32(code, by), e3 = vzip2q_u32(bx, bw);
        vst1q_u8(q, vreinterpretq_u8_u32(vzip1q_u32(e0, e1)));
        vst1q_u8(q + 16, vreinterpretq_u8_u32(vzip2q_u32(e0, e1)));
        vst1q_u8(q + 32, vreinterpretq_u8_u32(vzip1q_u32(e2, e3)));
        vst1q_u8(q + 48, vreinterpretq_u8_u32(vzip2q_u32(e2, e3)));
    }
    return 1;
}

/* Four vertices { code, x, y, w } as four rows; the code stays in memory order (only zero or not matters). */
AI void rows(const uint8_t* a, const uint8_t* b, const uint8_t* c, const uint8_t* d, uint32x4_t* code, float32x4_t* x, float32x4_t* y, float32x4_t* w)
{
#define L(p) vreinterpretq_u32_u8(vld1q_u8(p))
    const uint32x4_t p = L(a), q = L(b), r = L(c), s = L(d);
#undef L
    const uint32x4_t e = vzip1q_u32(p, r), f = vzip1q_u32(q, s), g = vzip2q_u32(p, r), h = vzip2q_u32(q, s);
#define H(v) vreinterpretq_f32_u32(vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(v))))
    *code = vzip1q_u32(e, f); *x = H(vzip2q_u32(e, f)); *y = H(vzip1q_u32(g, h)); *w = H(vzip2q_u32(g, h));
#undef H
}

/* Four triangles whose corners are v[k0..k0+11]: ~0 where one stays. */
#define TRI4(V, k, flav, keep) do { \
        uint32x4_t ca_, cb_, cc_; float32x4_t ax_, ay_, aw_, bx_, by_, bw_, cx_, cy_, cw_; \
        rows(V((k) + 0), V((k) + 3), V((k) + 6), V((k) + 9), &ca_, &ax_, &ay_, &aw_); \
        rows(V((k) + 1), V((k) + 4), V((k) + 7), V((k) + 10), &cb_, &bx_, &by_, &bw_); \
        rows(V((k) + 2), V((k) + 5), V((k) + 8), V((k) + 11), &cc_, &cx_, &cy_, &cw_); \
        const float32x4_t p_ = vfmaq_f32(vnegq_f32(vmulq_f32(bw_, cy_)), by_, cw_); \
        const float32x4_t q_ = vfmaq_f32(vnegq_f32(vmulq_f32(bx_, cw_)), bw_, cx_); \
        const float32x4_t r_ = vfmaq_f32(vnegq_f32(vmulq_f32(by_, cx_)), bx_, cy_); \
        const float32x4_t d_ = vfmaq_f32(vfmaq_f32(vmulq_f32(p_, ax_), q_, ay_), r_, aw_); \
        keep = vbicq_u32(vceqzq_u32(vandq_u32(vandq_u32(ca_, cb_), cc_)), veorq_u32(vcltzq_s32(vreinterpretq_s32_f32(d_)), flav)); \
    } while (0)

/* 0x3C0: r3 where the kept indices go, r4 the indices, r5 the vertices, r6 how many indices, r7 below zero: the other side */
static int cull(uint8_t* ls, uint32_t out, uint32_t in, uint32_t verts, uint32_t count, const u128* flavour, uint32_t* result)
{
    const uint32_t n = (count + 23) / 24;
    if (!count || count > 0x8000 || out >= LS_BYTES || in >= LS_BYTES || verts >= LS_BYTES || (verts & 15) ||
        out + 48 * n + 64 > LS_BYTES || in + 48 * n + 64 > LS_BYTES) return 0;
    const uint32x4_t fl = vcltzq_s32(vreinterpretq_s32_u32(vld1q_u32(flavour->_u32)));
    const uint32x4_t fl0 = vzip1q_u32(fl, fl), fl1 = vzip2q_u32(fl, fl);
    static const uint16_t bit_t[8] __attribute__((aligned(16))) = { 1, 2, 4, 8, 16, 32, 64, 128 };
    const uint16x8_t bits = vld1q_u16(bit_t);
    const uint8_t *vb = ls + verts, *p = ls + in;
    uint8_t *o = ls + out, *last = o;
    const uint32_t end = in + 2 * count, room = (LS_BYTES - verts) >> 4;   /* every index below this reads inside local store */
    memset(ls + end, 0, (end & ~15u) + 64 - end);                           /* a last group that is not full: triangles 0 0 0 */
    for (uint32_t i = 0; i < n; i++, p += 48) {
        const uint8x16_t i0 = vld1q_u8(p), i1 = vld1q_u8(p + 16), i2 = vld1q_u8(p + 32);
        const uint16x8_t h0 = vreinterpretq_u16_u8(vrev16q_u8(i0)), h1 = vreinterpretq_u16_u8(vrev16q_u8(i1)), h2 = vreinterpretq_u16_u8(vrev16q_u8(i2));
        uint32x4_t k0, k1;
        last = o;
        if (__builtin_expect(vmaxvq_u16(vmaxq_u16(vmaxq_u16(h0, h1), h2)) < room, 1)) {
#define X(h, l) vgetq_lane_u64(vreinterpretq_u64_u16(h), l)
            const uint64_t w[6] = { X(h0, 0), X(h0, 1), X(h1, 0), X(h1, 1), X(h2, 0), X(h2, 1) };
#undef X
#define V(k) (vb + ((w[(k) >> 2] >> (16 * ((k) & 3)) & 0xFFFF) << 4))
            TRI4(V, 0, fl0, k0);
            TRI4(V, 12, fl1, k1);
#undef V
        } else {                                                            /* the addresses wrap, as the SPU's do */
            uint8_t t[24][16];
            for (int k = 0; k < 24; k++) memcpy(t[k], ls + ((verts + 16u * (uint32_t)(p[2 * k] << 8 | p[2 * k + 1])) & (LS_BYTES - 1)), 16);
#define V(k) t[k]
            TRI4(V, 0, fl0, k0);
            TRI4(V, 12, fl1, k1);
#undef V
        }
        const unsigned m = vaddvq_u16(vandq_u16(vuzp1q_u16(vreinterpretq_u16_u32(k0), vreinterpretq_u16_u32(k1)), bits));
        const pack_row *a = &s_pack[0][m & 15], *b = &s_pack[1][m >> 4];
        const uint8x16x2_t ta = { { i0, i1 } }, tb = { { i1, i2 } };
        const uint8x16_t a0 = vqtbl2q_u8(ta, vld1q_u8(a->c)), b0 = vqtbl2q_u8(tb, vld1q_u8(b->c));
        const uint8x8_t a1 = vqtbl2_u8(ta, vld1_u8(a->c + 16)), b1 = vqtbl2_u8(tb, vld1_u8(b->c + 16));
        vst1q_u8(o, a0); vst1_u8(o + 16, a1); o += a->bytes;
        vst1q_u8(o, b0); vst1_u8(o + 16, b1); o += b->bytes;
    }
    const uint32_t oe = (uint32_t)(o - ls), we = ((uint32_t)(last - ls) & ~15u) + 64, lim = out + 2 * count;
    memset(o, 0, we - oe);
    *result = ((oe > lim ? lim : oe) - out) >> 1;
    return 1;
}

static int s_on = 1;
#if !defined(__ANDROID__)
/* the test build: the lifted loop runs after the native one on a copy, and the two are compared */
static int s_check;
static _Thread_local struct { uint8_t* ls; uint32_t r3; int pending; } t_chk;
static void note(int which, int bad, uint32_t at, spu_context* ctx)
{
    static long long n[2], wrong[2];
    static const char* const name[2] = { "vertex transform", "triangle culling" };
    const long long k = __atomic_add_fetch(&n[which], 1, __ATOMIC_RELAXED);
    if (bad && __atomic_add_fetch(&wrong[which], 1, __ATOMIC_RELAXED) <= 20)
        fprintf(stderr, "[spu-native] %s: DIFFERS from the lifted loop at %05X (r3 %08X, native %08X)\n", name[which], at, ctx->gpr[3]._u32[0], t_chk.r3);
    if (k % 100000 == 0 || k == 1000) fprintf(stderr, "[spu-native] %s: checked %lld calls, %lld differed\n", name[which], k, wrong[which]);
}
void nexus_spu_native_after(spu_context* ctx, int which)
{
    if (!t_chk.pending) return;
    t_chk.pending = 0;
    uint32_t at = 0;
    const int bad = memcmp(t_chk.ls, ctx->ls, LS_BYTES) != 0;
    if (bad) while (t_chk.ls[at] == ctx->ls[at]) at++;
    note(which, bad || (which == 1 && t_chk.r3 != ctx->gpr[3]._u32[0]), at, ctx);
}
static uint8_t* copy_ls(spu_context* ctx)
{
    if (!t_chk.ls) t_chk.ls = (uint8_t*)malloc(LS_BYTES + 64);
    memcpy(t_chk.ls, ctx->ls, LS_BYTES);
    return t_chk.ls;
}
__attribute__((constructor)) static void settings(void)
{
    const char *a = getenv("NEXUS_SPU_NATIVE"), *b = getenv("NEXUS_SPU_NATIVE_CHECK");
    if (a) s_on = atoi(a);
    if (b) s_check = atoi(b);
}
#else
__attribute__((constructor)) static void settings(void) { const char* a = getenv("NEXUS_SPU_NATIVE"); if (a) s_on = atoi(a); }
#endif

/* __divdf3(r3, r4), doubles in the preferred slots: to the nearest, ties to even, with integers, so the job's rounding mode
 * (toward zero) does not come into it. 0: an infinity, a NaN, a denormal or a result outside the normal range. The lifted
 * routine leaves the high half of the frame it built in r3's other half; nothing reads that.
 * Checked against the lifted routine: tests/spu_ddiv_test.c. */
int nexus_spu_native_ddiv(spu_context* ctx)
{
    const uint64_t a = (uint64_t)ctx->gpr[3]._u32[0] << 32 | ctx->gpr[3]._u32[1], b = (uint64_t)ctx->gpr[4]._u32[0] << 32 | ctx->gpr[4]._u32[1];
    const uint64_t sign = (a ^ b) & 0x8000000000000000ull, hid = 1ull << 52;
    const uint32_t ea = (uint32_t)(a >> 52) & 0x7FFu, eb = (uint32_t)(b >> 52) & 0x7FFu;
    uint64_t r;
    if (!s_on || eb - 1u >= 0x7FEu) return 0;
    if (!(a << 1)) r = sign;
    else {
        if (ea - 1u >= 0x7FEu) return 0;
        uint64_t ma = (a & (hid - 1u)) | hid;
        const uint64_t mb = (b & (hid - 1u)) | hid;
        int32_t e = (int32_t)(ea - eb) + 1023;
        if (ma < mb) { ma <<= 1; e--; }
        if (e < 1 || e > 0x7FD) return 0;
        const unsigned __int128 n = (unsigned __int128)ma << 53;
        const uint64_t q = (uint64_t)(n / mb), rest = (uint64_t)n - q * mb;         /* q: 53 bits and the next one */
        const uint64_t m = (q >> 1) + ((q & 1u) & (uint64_t)((rest != 0) | (q >> 1 & 1u)));
        r = sign | (((uint64_t)e << 52) + (m - hid));                               /* a carry out of m moves the exponent */
    }
    ctx->gpr[3]._u32[0] = (uint32_t)(r >> 32); ctx->gpr[3]._u32[1] = (uint32_t)r;
    return 1;
}

int nexus_spu_native_xform(spu_context* ctx)
{
    if (!s_on || ctx->int_enable) return 0;
#if !defined(__ANDROID__)
    if (s_check) { t_chk.pending = xform(copy_ls(ctx), ctx->gpr[3]._u32[0], ctx->gpr[4]._u32[0], ctx->gpr[5]._s32[0], &ctx->gpr[6]); return 0; }
#endif
    return xform(ctx->ls, ctx->gpr[3]._u32[0], ctx->gpr[4]._u32[0], ctx->gpr[5]._s32[0], &ctx->gpr[6]);
}

int nexus_spu_native_cull(spu_context* ctx)
{
    if (!s_on || ctx->int_enable) return 0;
#if !defined(__ANDROID__)
    if (s_check) { t_chk.pending = cull(copy_ls(ctx), ctx->gpr[3]._u32[0], ctx->gpr[4]._u32[0], ctx->gpr[5]._u32[0], ctx->gpr[6]._u32[0], &ctx->gpr[7], &t_chk.r3); return 0; }
#endif
    uint32_t r;
    if (!cull(ctx->ls, ctx->gpr[3]._u32[0], ctx->gpr[4]._u32[0], ctx->gpr[5]._u32[0], ctx->gpr[6]._u32[0], &ctx->gpr[7], &r)) return 0;
    ctx->gpr[3]._u32[0] = r;
    return 1;
}
