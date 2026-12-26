/* racacit_native_cull.h -- Android 0.2.0.45 (2026-12-06): plain forms of job_AFA200's two hot loops.
 * Included by game/spu/job_AFA200/spu_recomp.c through scripts/android_native_cull.py (idempotent; run it again
 * after the lifter or the android_spu_fast passes rewrite that file).
 *
 * job_AFA200 is the game's SPU triangle culler: about a quarter of all SPU lane time in the heaviest scene
 * (SAVE_2, galacton_ship), ~8 ms of CPU a frame on the Thor. Its two inner loops are software-pipelined for the
 * SPU's 128 registers: 0x120 (vertex transform + clip codes, 4 vertices a pass) and 0x3D0 (triangle
 * backface/frustum test + index compaction, 8 triangles a pass). Lifted one to one they keep ~60 values live
 * across a pass against NEON's 32 registers, so clang spills ~100 times a pass (0x120: 316 ARM instructions for
 * 4 vertices, 95 of them stack loads/stores).
 *
 * Below are the same SPU operations (the same spu_* helpers, so the same bits under the job's FPCR and
 * SPU_XF_APPROX) in plain order, one group at a time. They were recovered by a symbolic run of the lifted loop
 * (prologue + 8-10 passes, every value a hash-consed node; one steady-state pass's stores and pointer updates
 * printed as C) and checked against the lifted code on random local stores (game/tests/test_native_cull.c:
 * all 256 KB of local store, r3 and pc equal).
 *
 * What is reproduced: every local-store write, r3 (0x3D0's result) and pc / the trampoline (SPU_RET at the hook).
 * No other register is read after either routine returns before it is written again (liveness over both
 * callers, 2026-12-06), so the leftover r2..r79 values of the lifted loops are not made.
 *
 * When it runs: the pipelined code reads a group's inputs (0x120: 3 groups early; 0x3D0: the indices 2-3
 * groups and the vertices 1 group before the group's turn), so the plain order gives the same bytes only when no
 * store lands where an earlier read was already done. The native path runs only when the output range overlaps
 * neither the input range nor (0x3D0) any vertex the indices name, no range wraps the 256 KB local store,
 * interrupts are off and the counts are in range; otherwise the lifted code runs, as before.
 * RACACIT_NATIVE_CULL=0 turns it off (the A/B switch).
 *
 * 2026-12-24: second forms, written for NEON by hand (racacit_cull_120_v, racacit_cull_3d0_v): the job's shuffle
 * tables only gather halfwords and swap lanes, so the vertices are read and transposed directly, in the order
 * of the triangles, and the kept indices are packed 4 triangles at a time. The arithmetic is the same operation
 * for operation (fma order included). They check the tables, the matrix and the vertices they rely on and hand
 * over to the plain forms below when something else is there. RACACIT_NATIVE_CULL=1 = the plain forms only. */
#ifndef RACACIT_NATIVE_CULL_H
#define RACACIT_NATIVE_CULL_H

#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

static int racacit_cull_on(void)
{
    static int s_on = -1;
    int v = __atomic_load_n(&s_on, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0, 0)) {
        const char* e = getenv("RACACIT_NATIVE_CULL");
        v = (e && e[0] == '0') ? 0 : (e && e[0] == '1') ? 1 : 2;
        __atomic_store_n(&s_on, v, __ATOMIC_RELAXED);
    }
    return v;
}

/* The 16-byte-aligned local-store range [lo, hi) touched by quadword accesses at a + [0, span] (each access
 * masked to the local store and aligned down, as spu_ls_read128/write128 do); 0 when it wraps past 256 KB. */
static inline int racacit_cull_span(uint32_t a, uint32_t span, uint32_t* lo, uint32_t* hi)
{
    a &= SPU_LS_MASK;
    *lo = a & ~15u;
    *hi = ((a + span) & ~15u) + 16u;
    return *hi <= (uint32_t)SPU_LS_SIZE;
}

#if defined(__ARM_NEON) || defined(RACACIT_CULL_SHIM)
#define RACACIT_CULL_V 1
#ifndef RACACIT_CULL_COUNT                /* game/tests/test_native_cull.c counts for itself */
extern uint32_t g_racacit_cull_n[16][16]; /* spu_channels.c, a line per lane: calls done by the NEON forms of 0x120, 0x3D0; calls made ("[native]" in the log) */
#define RACACIT_CULL_ROW (g_racacit_cull_n[((uint64_t)(uintptr_t)ctx * 0x9E3779B97F4A7C15ull) >> 60])
#define RACACIT_CULL_COUNT(i) ((void)((i) < 2 ? RACACIT_CULL_ROW[(i) & 1]++ : 0))
#define RACACIT_CULL_CALL(i) ((void)RACACIT_CULL_ROW[2 + (i)]++)
#endif
/* A quadword of the job's constants, as the 16 bytes in the local store, equal to want? */
static inline __attribute__((always_inline)) int racacit_cull_same(const uint8_t* ls, uint32_t a, const uint8_t* want, uint32_t len)
{
    return memcmp(ls + a, want, len) == 0;
}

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
/* Packing 4 triangles (24 bytes of indices; bytes 0-15 in the first register, 8-23 in the second, so byte b >= 16 is
 * table index b + 8): by the 4-bit mask of kept ones, the first in bit 3; 0xFF gives 0. Then the bytes kept. */
#define RC_T(b) (b) < 16 ? (b) : (b) + 8
#define RC_6(t) RC_T(6*(t)), RC_T(6*(t)+1), RC_T(6*(t)+2), RC_T(6*(t)+3), RC_T(6*(t)+4), RC_T(6*(t)+5)
#define RC_0 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF
#define RC_8 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF
static const uint8_t s_racacit_pack4[16][32] __attribute__((aligned(64))) = {
 { RC_0, RC_0, RC_0, RC_0, RC_8 },                         { RC_6(3), RC_0, RC_0, RC_0, RC_8 },
 { RC_6(2), RC_0, RC_0, RC_0, RC_8 },                      { RC_6(2), RC_6(3), RC_0, RC_0, RC_8 },
 { RC_6(1), RC_0, RC_0, RC_0, RC_8 },                      { RC_6(1), RC_6(3), RC_0, RC_0, RC_8 },
 { RC_6(1), RC_6(2), RC_0, RC_0, RC_8 },                   { RC_6(1), RC_6(2), RC_6(3), RC_0, RC_8 },
 { RC_6(0), RC_0, RC_0, RC_0, RC_8 },                      { RC_6(0), RC_6(3), RC_0, RC_0, RC_8 },
 { RC_6(0), RC_6(2), RC_0, RC_0, RC_8 },                   { RC_6(0), RC_6(2), RC_6(3), RC_0, RC_8 },
 { RC_6(0), RC_6(1), RC_0, RC_0, RC_8 },                   { RC_6(0), RC_6(1), RC_6(3), RC_0, RC_8 },
 { RC_6(0), RC_6(1), RC_6(2), RC_0, RC_8 },                { RC_6(0), RC_6(1), RC_6(2), RC_6(3), RC_8 } };
#undef RC_T
#undef RC_6
#undef RC_0
#undef RC_8
static const uint8_t s_racacit_pack4_len[16] = { 0, 6, 6, 12, 6, 12, 12, 18, 6, 12, 12, 18, 12, 18, 18, 24 };

typedef struct { uint32x4_t c, x, y, w; } racacit_v4;
/* Four vertices (clip word, x, y, w; big-endian as in the local store) by index, transposed. The clip words stay
 * as they are (only zero or not matters). */
static inline __attribute__((always_inline)) racacit_v4 racacit_cull_v4(const uint8_t* vb, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    const uint32x4_t A = vreinterpretq_u32_u8(vld1q_u8(vb + 16u * (size_t)a)), B = vreinterpretq_u32_u8(vld1q_u8(vb + 16u * (size_t)b));
    const uint32x4_t C = vreinterpretq_u32_u8(vld1q_u8(vb + 16u * (size_t)c)), D = vreinterpretq_u32_u8(vld1q_u8(vb + 16u * (size_t)d));
    const uint32x4_t l0 = vzip1q_u32(A, C), l1 = vzip1q_u32(B, D), h0 = vzip2q_u32(A, C), h1 = vzip2q_u32(B, D);
    racacit_v4 r;
    r.c = vzip1q_u32(l0, l1);
    r.x = vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(vzip2q_u32(l0, l1))));
    r.y = vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(vzip1q_u32(h0, h1))));
    r.w = vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(vzip2q_u32(h0, h1))));
    return r;
}
/* An operand of a multiply: exponent 255 reads as +-FLT_MAX (spu_xf_smax_n). Without any such number among the
 * vertices no result in between has one either (rounding toward zero stops at FLT_MAX), so it is left out. */
static inline __attribute__((always_inline)) float32x4_t racacit_cull_op(uint32x4_t v, const int clamp)
{
    if (clamp) {
        const int32x4_t p = vminq_s32(vreinterpretq_s32_u32(v), vdupq_n_s32(0x7F7FFFFF));
        v = vminq_u32(vreinterpretq_u32_s32(p), vdupq_n_u32(0xFF7FFFFFu));
    }
    return vreinterpretq_f32_u32(v);
}
/* 4 triangles (12 big-endian indices at p): a lane is all ones where the triangle is kept. */
static inline __attribute__((always_inline)) uint32x4_t racacit_cull_tri4(const uint8_t* vb, const uint8_t* p, uint32x4_t flip, const int clamp)
{
    uint64_t i0, i1, i2;
    memcpy(&i0, p, 8); memcpy(&i1, p + 8, 8); memcpy(&i2, p + 16, 8);
    i0 = __builtin_bswap64(i0); i1 = __builtin_bswap64(i1); i2 = __builtin_bswap64(i2);
#define RC_I(x, n) (uint32_t)(((x) >> (48 - 16 * (n))) & 0xFFFFu)
    const racacit_v4 P = racacit_cull_v4(vb, RC_I(i0, 0), RC_I(i0, 3), RC_I(i1, 2), RC_I(i2, 1));
    const racacit_v4 Q = racacit_cull_v4(vb, RC_I(i0, 1), RC_I(i1, 0), RC_I(i1, 3), RC_I(i2, 2));
    const racacit_v4 R = racacit_cull_v4(vb, RC_I(i0, 2), RC_I(i1, 1), RC_I(i2, 0), RC_I(i2, 3));
#undef RC_I
    const float32x4_t px = racacit_cull_op(P.x, clamp), py = racacit_cull_op(P.y, clamp), pw = racacit_cull_op(P.w, clamp);
    const float32x4_t qx = racacit_cull_op(Q.x, clamp), qy = racacit_cull_op(Q.y, clamp), qw = racacit_cull_op(Q.w, clamp);
    const float32x4_t rx = racacit_cull_op(R.x, clamp), ry = racacit_cull_op(R.y, clamp), rw = racacit_cull_op(R.w, clamp);
    /* fms(a, b, c) = a * b - c, one rounding */
    const float32x4_t a = vfmaq_f32(vnegq_f32(vmulq_f32(qw, ry)), qy, rw);
    const float32x4_t b = vfmaq_f32(vnegq_f32(vmulq_f32(qx, rw)), qw, rx);
    const float32x4_t c = vfmaq_f32(vnegq_f32(vmulq_f32(qy, rx)), qx, ry);
    const float32x4_t d = vfmaq_f32(vfmaq_f32(vmulq_f32(a, px), b, py), c, pw);
    /* culled: all three outside one plane, or the sign of d (its top bit) against r7's */
    const uint32x4_t out = vtstq_u32(vandq_u32(vandq_u32(P.c, Q.c), R.c), vandq_u32(vandq_u32(P.c, Q.c), R.c));
    const uint32x4_t back = veorq_u32(vreinterpretq_u32_s32(vshrq_n_s32(vreinterpretq_s32_f32(d), 31)), flip);
    return vmvnq_u32(vorrq_u32(out, back));
}
/* Appends the kept ones' indices at out; returns the new end. */
static inline __attribute__((always_inline)) uint8_t* racacit_cull_pack4(uint8_t* out, const uint8_t* p, uint32x4_t keep, uint32x4_t bits)
{
    const uint32_t m = vaddvq_u32(vandq_u32(keep, bits));
    uint8x16x2_t src;
    src.val[0] = vld1q_u8(p); src.val[1] = vld1q_u8(p + 8);
    const uint8_t* t = s_racacit_pack4[m];
    const uint8x16_t o0 = vqtbl2q_u8(src, vld1q_u8(t)), o1 = vqtbl2q_u8(src, vld1q_u8(t + 16));
    vst1q_u8(out, o0);
    vst1_u8(out + 16, vget_low_u8(o1));
    return out + s_racacit_pack4_len[m];
}
static inline __attribute__((always_inline)) uint8_t* racacit_cull_3d0_loop(const uint8_t* vb, const uint8_t* in, uint8_t* out, int32_t n, u128 r7, const int clamp)
{
    static const uint32_t s_bits[4] = { 8, 4, 2, 1 };
    const uint32x4_t bits = vld1q_u32(s_bits);
    const uint32x4_t neg = vreinterpretq_u32_s32(vshrq_n_s32(vld1q_s32(r7._s32), 31));
    const uint32x4_t f0 = vzip1q_u32(neg, neg), f1 = vzip2q_u32(neg, neg);
    uint8_t* start = out;
    for (int32_t k = 0; k < n; k++, in += 48) {
        start = out;
        const uint32x4_t k0 = racacit_cull_tri4(vb, in, f0, clamp);
        const uint32x4_t k1 = racacit_cull_tri4(vb, in + 24, f1, clamp);
        out = racacit_cull_pack4(out, in, k0, bits);
        out = racacit_cull_pack4(out, in + 24, k1, bits);
    }
    /* the last group's four quadwords, as the job writes them: zero after the kept indices */
    uint8_t* end = (uint8_t*)start - ((uintptr_t)start & 15u) + 64;
    memset(out, 0, (size_t)(end - out));
    return out;
}
/* 0x3D0 with the checks of racacit_cull_3d0 done (the padding is written, ilo.. and olo.. do not overlap). */
static inline __attribute__((always_inline)) int racacit_cull_3d0_v(spu_context* SPU_RESTRICT ctx, int32_t n, uint32_t olo, uint32_t ohi, u128 r58)
{
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const uint32_t vb = ctx->gpr[5]._u32[0] & SPU_LS_MASK, out0 = ctx->gpr[3]._u32[0] & SPU_LS_MASK;
    const uint8_t* const in = ls + (ctx->gpr[4]._u32[0] & SPU_LS_MASK);
    if ((vb & 15u) || ((uintptr_t)ls & 15u) || !racacit_cull_same(ls, 0x3CC0, s_racacit_c3d0_k, 0x70)
        || !racacit_cull_same(ls, 0x1CC0 + 0x01 * 32, s_racacit_c3d0_t[0], 0x20) || !racacit_cull_same(ls, 0x1CC0 + 0x55 * 32, s_racacit_c3d0_t[1], 0x20)
        || !racacit_cull_same(ls, 0x1CC0 + 0xFF * 32, s_racacit_c3d0_t[2], 0x20))
        return 0;
    /* the last vertex any index names: all of them lie in the local store and outside the output */
    uint16x8_t m = vdupq_n_u16(0);
    for (int32_t k = 0; k < n; k++) {
        const uint8_t* p = in + 48 * (size_t)k;
        m = vmaxq_u16(m, vreinterpretq_u16_u8(vrev16q_u8(vld1q_u8(p))));
        m = vmaxq_u16(m, vreinterpretq_u16_u8(vrev16q_u8(vld1q_u8(p + 16))));
        m = vmaxq_u16(m, vreinterpretq_u16_u8(vrev16q_u8(vld1q_u8(p + 32))));
    }
    const uint32_t nv = (uint32_t)vmaxvq_u16(m) + 1u, vend = vb + 16u * nv;
    if (vend > (uint32_t)SPU_LS_SIZE || (vb < ohi && olo < vend)) return 0;
    /* any exponent 255 among x, y, w? (big-endian words: the exponent is the low 7 bits and bit 15) */
    int clamp = 1;
    if (nv <= 24u * (uint32_t)n) {
        const uint32x4_t e = vdupq_n_u32(0x807Fu);
        uint32x4_t a = vdupq_n_u32(0xFFFFFFFFu), b = a;
        const uint8_t* v = ls + vb;
        uint32_t i = 0;
        for (; i + 2 <= nv; i += 2, v += 32) {
            a = vminq_u32(a, vbicq_u32(e, vreinterpretq_u32_u8(vld1q_u8(v))));
            b = vminq_u32(b, vbicq_u32(e, vreinterpretq_u32_u8(vld1q_u8(v + 16))));
        }
        if (i < nv) a = vminq_u32(a, vbicq_u32(e, vreinterpretq_u32_u8(vld1q_u8(v))));
        a = vminq_u32(a, b);
        clamp = vgetq_lane_u32(a, 1) == 0 || vgetq_lane_u32(a, 2) == 0 || vgetq_lane_u32(a, 3) == 0;
    }
    RACACIT_CULL_COUNT(1);
    if (clamp) RACACIT_CULL_COUNT(2);
    const u128 r3 = ctx->gpr[3];
    const uint8_t* const end = clamp ? racacit_cull_3d0_loop(ls + vb, in, ls + out0, n, ctx->gpr[7], 1)
                                     : racacit_cull_3d0_loop(ls + vb, in, ls + out0, n, ctx->gpr[7], 0);
    /* r3 as the plain form works it out: its first word moves by the bytes kept, the others stay */
    u128 R3 = r3;
    R3._u32[0] += (uint32_t)(end - (ls + out0));
    const u128 r46 = spu_a(r58, r3);
    ctx->gpr[3] = spu_rotmai(spu_sf(spu_ai(r3, 0), spu_selb(R3, r46, spu_cgt(R3, r46))), -1);
    return 1;
}

/* 0x120 with the checks of racacit_cull_120 done. */
static inline __attribute__((always_inline)) int racacit_cull_120_v(spu_context* SPU_RESTRICT ctx, int32_t n)
{
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const uint32_t ia = ctx->gpr[3]._u32[0] & SPU_LS_MASK, oa = ctx->gpr[4]._u32[0] & SPU_LS_MASK & ~15u;
    if ((ia & 3u) || !racacit_cull_same(ls, 0x1A80 + ((ia & 12u) << 5), s_racacit_c120_pat[(ia >> 2) & 3u], 0x60)
        || !racacit_cull_same(ls, 0x1C80, s_racacit_c120_out, 0x40) || !racacit_cull_same(ls, 0x3CE0, s_racacit_c3d0_k + 0x20, 0x20))
        return 0;
    const float32x4_t m6 = vld1q_f32(ctx->gpr[6]._f32), m7 = vld1q_f32(ctx->gpr[7]._f32);
    const float32x4_t m8 = vld1q_f32(ctx->gpr[8]._f32), m9 = vld1q_f32(ctx->gpr[9]._f32);
    {   /* no exponent 255 in the matrix: then every result below is an ordinary number too */
        const uint32x4_t e = vdupq_n_u32(0x7F800000u);
        const uint32x4_t a = vminq_u32(vbicq_u32(e, vreinterpretq_u32_f32(m6)), vbicq_u32(e, vreinterpretq_u32_f32(m7)));
        const uint32x4_t b = vminq_u32(vbicq_u32(e, vreinterpretq_u32_f32(m8)), vbicq_u32(e, vreinterpretq_u32_f32(m9)));
        if (vminvq_u32(vminq_u32(a, b)) == 0) return 0;
    }
    RACACIT_CULL_COUNT(0);
    const float32x4_t t6 = vdupq_laneq_f32(m6, 3), t7 = vdupq_laneq_f32(m7, 3), t8 = vdupq_laneq_f32(m8, 3), t9 = vdupq_laneq_f32(m9, 3);
    const uint32x4_t hi16 = vdupq_n_u32(0xFFFF0000u), hi24 = vdupq_n_u32(0xFFFFFF00u);
    const uint8_t* in = ls + ia;
    uint8_t* out = ls + oa;
    for (int32_t k = 0; k < n; k++, in += 80, out += 64) {
        const uint16x8_t q0 = vreinterpretq_u16_u8(vrev16q_u8(vcombine_u8(vld1_u8(in), vld1_u8(in + 20))));
        const uint16x8_t q1 = vreinterpretq_u16_u8(vrev16q_u8(vcombine_u8(vld1_u8(in + 40), vld1_u8(in + 60))));
        const uint32x4_t xz = vreinterpretq_u32_u16(vuzp1q_u16(q0, q1)), yy = vreinterpretq_u32_u16(vuzp2q_u16(q0, q1));
        /* the halfword at the top of a word, as a number of 16.16 */
        const float32x4_t X = vcvtq_n_f32_s32(vreinterpretq_s32_u32(vshlq_n_u32(xz, 16)), 16);
        const float32x4_t Y = vcvtq_n_f32_s32(vreinterpretq_s32_u32(vshlq_n_u32(yy, 16)), 16);
        const float32x4_t Z = vcvtq_n_f32_s32(vreinterpretq_s32_u32(vandq_u32(xz, hi16)), 16);
        const float32x4_t xp = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(t6, X, m6, 0), Y, m6, 1), Z, m6, 2);
        const float32x4_t yp = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(t7, X, m7, 0), Y, m7, 1), Z, m7, 2);
        const float32x4_t zp = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(t8, X, m8, 0), Y, m8, 1), Z, m8, 2);
        const float32x4_t wp = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(t9, X, m9, 0), Y, m9, 1), Z, m9, 2);
        /* the clip word's bytes: x, y, z each with 0x7F where past w and 0x80 where x + w, y + w, z are negative */
        const uint32x4_t cx = vsriq_n_u32(vreinterpretq_u32_f32(vaddq_f32(xp, wp)), vcgtq_f32(xp, wp), 1);
        const uint32x4_t cy = vsriq_n_u32(vreinterpretq_u32_f32(vaddq_f32(yp, wp)), vcgtq_f32(yp, wp), 1);
        const uint32x4_t cz = vsriq_n_u32(vreinterpretq_u32_f32(zp), vcgtq_f32(zp, wp), 1);
        const uint32x4_t cc = vandq_u32(vsriq_n_u32(vsriq_n_u32(cx, cy, 8), cz, 16), hi24);
        const uint32x4_t c = vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(cc)));
        const uint32x4_t x = vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_f32(xp)));
        const uint32x4_t y = vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_f32(yp)));
        const uint32x4_t w = vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_f32(wp)));
        const uint32x4_t cy0 = vzip1q_u32(c, y), cy1 = vzip2q_u32(c, y), xw0 = vzip1q_u32(x, w), xw1 = vzip2q_u32(x, w);
        vst1q_u8(out, vreinterpretq_u8_u32(vzip1q_u32(cy0, xw0)));
        vst1q_u8(out + 16, vreinterpretq_u8_u32(vzip2q_u32(cy0, xw0)));
        vst1q_u8(out + 32, vreinterpretq_u8_u32(vzip1q_u32(cy1, xw1)));
        vst1q_u8(out + 48, vreinterpretq_u8_u32(vzip2q_u32(cy1, xw1)));
    }
    return 1;
}
#endif /* RACACIT_CULL_V */

#ifndef RACACIT_CULL_CALL
#define RACACIT_CULL_CALL(i) ((void)0)
#endif
/* ---- 0x120: transform n groups of 4 vertices (16-bit fixed point, 80 bytes a group at r3) by the 4x4 matrix in
 * r6..r9, write x, y, z, w and the clip codes (64 bytes a group at r4). n = (r5 + 3) >> 2. ---- */
static int racacit_cull_120(spu_context* SPU_RESTRICT ctx)
{
    RACACIT_CULL_CALL(0);
    if (ctx->int_enable || !racacit_cull_on()) return 0;
    const u128 r3 = ctx->gpr[3], r4 = ctx->gpr[4], r5 = ctx->gpr[5];
    const int32_t n = (int32_t)spu_rotmai(spu_ai(r5, 3), -2)._u32[0];
    if (n < 1 || n > 4096) return 0;          /* 0: the lifted loop runs 2^26 passes; never seen */
    uint32_t ilo, ihi, olo, ohi;
    if (!racacit_cull_span(r3._u32[0], 80u * (uint32_t)(n - 1) + 0x40u, &ilo, &ihi)
        || !racacit_cull_span(r4._u32[0], 64u * (uint32_t)(n - 1) + 0x30u, &olo, &ohi)
        || (ilo < ohi && olo < ihi))
        return 0;
#if defined(RACACIT_CULL_V)
    if (racacit_cull_on() == 2 && racacit_cull_120_v(ctx, n)) return 1;
#endif
    const uint32_t r3w = r3._u32[0], r4w = r4._u32[0];

    /* invariants: the matrix columns splatted, the unpack patterns picked by r3 & 12, the output patterns */
    const u128 c0 = spu_ila(0x10203), c1 = spu_orbi(c0, 4), c2 = spu_orbi(c0, 8), c3 = spu_orbi(c0, 12);
    const u128 m6_0 = spu_shufb_aa(ctx->gpr[6], c0), m6_1 = spu_shufb_aa(ctx->gpr[6], c1),
               m6_2 = spu_shufb_aa(ctx->gpr[6], c2), m6_3 = spu_shufb_aa(ctx->gpr[6], c3);
    const u128 m7_0 = spu_shufb_aa(ctx->gpr[7], c0), m7_1 = spu_shufb_aa(ctx->gpr[7], c1),
               m7_2 = spu_shufb_aa(ctx->gpr[7], c2), m7_3 = spu_shufb_aa(ctx->gpr[7], c3);
    const u128 m8_0 = spu_shufb_aa(ctx->gpr[8], c0), m8_1 = spu_shufb_aa(ctx->gpr[8], c1),
               m8_2 = spu_shufb_aa(ctx->gpr[8], c2), m8_3 = spu_shufb_aa(ctx->gpr[8], c3);
    const u128 m9_0 = spu_shufb_aa(ctx->gpr[9], c0), m9_1 = spu_shufb_aa(ctx->gpr[9], c1),
               m9_2 = spu_shufb_aa(ctx->gpr[9], c2), m9_3 = spu_shufb_aa(ctx->gpr[9], c3);
    const uint32_t pa = spu_a(spu_ila(0x1A80), spu_shli(spu_andi(r3, 12), 5))._u32[0];
    const u128 p0 = spu_ls_read128(ctx, pa + 0x00), p1 = spu_ls_read128(ctx, pa + 0x10),
               p2 = spu_ls_read128(ctx, pa + 0x20), p3 = spu_ls_read128(ctx, pa + 0x30),
               p4 = spu_ls_read128(ctx, pa + 0x40), p5 = spu_ls_read128(ctx, pa + 0x50);
    const u128 k3ce0 = spu_ls_read128(ctx, 0x3CE0), k3cf0 = spu_ls_read128(ctx, 0x3CF0);
    const u128 k1c80 = spu_ls_read128(ctx, 0x1C80), k1c90 = spu_ls_read128(ctx, 0x1C90);
    const u128 k1ca0 = spu_ls_read128(ctx, 0x1CA0), k1cb0 = spu_ls_read128(ctx, 0x1CB0);
    const u128 sign = spu_ilhu(0x8000);

    for (int32_t k = 0; k < n; k++) {
        const uint32_t ia = r3w + 80u * (uint32_t)k, oa = r4w + 64u * (uint32_t)k;
        const u128 i0 = spu_ls_read128(ctx, ia + 0x00), i1 = spu_ls_read128(ctx, ia + 0x10),
                   i2 = spu_ls_read128(ctx, ia + 0x20), i3 = spu_ls_read128(ctx, ia + 0x30),
                   i4 = spu_ls_read128(ctx, ia + 0x40);
        const u128 s024 = spu_shufb(spu_shufb(i0, i2, p0), i4, p2);
        const u128 s13 = spu_shufb(i1, i3, p1);
        const u128 X = spu_csflt(spu_shufb(s024, s13, p3), 139);
        const u128 Y = spu_csflt(spu_shufb(s024, s13, p4), 139);
        const u128 Z = spu_csflt(spu_shufb(s024, s13, p5), 139);
        const u128 xp = spu_fma(Z, m6_2, spu_fma(Y, m6_1, spu_fma(X, m6_0, m6_3)));
        const u128 yp = spu_fma(Z, m7_2, spu_fma(Y, m7_1, spu_fma(X, m7_0, m7_3)));
        const u128 zp = spu_fma(Z, m8_2, spu_fma(Y, m8_1, spu_fma(X, m8_0, m8_3)));
        const u128 wp = spu_fma(Z, m9_2, spu_fma(Y, m9_1, spu_fma(X, m9_0, m9_3)));
        const u128 cx = spu_selb(spu_fcgt(xp, wp), spu_fa(xp, wp), sign);
        const u128 cy = spu_selb(spu_fcgt(yp, wp), spu_fa(yp, wp), sign);
        const u128 cz = spu_selb(spu_fcgt(zp, wp), zp, sign);
        const u128 clip = spu_shufb(spu_shufb(cx, cy, k1c80), cz, k1c90);
        const u128 xw0 = spu_shufb(xp, wp, k3ce0), yc0 = spu_shufb(yp, clip, k3ce0);
        const u128 xw1 = spu_shufb(xp, wp, k3cf0), yc1 = spu_shufb(spu_ori(yp, 0), clip, k3cf0);
        spu_ls_write128(ctx, oa + 0x10, spu_shufb(xw0, yc0, k1cb0));
        spu_ls_write128(ctx, oa + 0x00, spu_shufb(xw0, yc0, k1ca0));
        spu_ls_write128(ctx, oa + 0x20, spu_shufb(xw1, yc1, k1ca0));
        spu_ls_write128(ctx, oa + 0x30, spu_shufb(xw1, yc1, k1cb0));
    }
    return 1;
}

/* Smallest (vertex quadword address - olo) mod 256 KB over the 24 vertices one 0x3D0 group names: a, b, c are
 * its three index words rotated by 20 (lane j = the j-th vertex pair); each lane names two vertices, at r5 + x
 * and r5 + rotl(x, 16), as the lifted loads do (spu_ls_read128 masks and aligns). */
#if defined(__ARM_NEON)
static inline __attribute__((always_inline)) uint32x4_t racacit_cull_vmin(uint32x4_t acc, u128 x, uint32x4_t kv, uint32x4_t mv)
{
    const uint32x4_t v = vld1q_u32(x._u32);
    const uint32x4_t w = vreinterpretq_u32_u16(vrev32q_u16(vreinterpretq_u16_u32(v)));
    acc = vminq_u32(acc, vandq_u32(vaddq_u32(v, kv), mv));
    return vminq_u32(acc, vandq_u32(vaddq_u32(w, kv), mv));
}
#else
static inline uint32_t racacit_cull_vmin(uint32_t acc, u128 x, uint32_t K)
{
    for (int j = 0; j < 4; j++) {
        const uint32_t v = x._u32[j], w = (v << 16) | (v >> 16);
        const uint32_t d0 = (v + K) & 0x3FFF0u, d1 = (w + K) & 0x3FFF0u;
        if (d0 < acc) acc = d0;
        if (d1 < acc) acc = d1;
    }
    return acc;
}
#endif

/* spu_gbh without the shared helper's 8-step scalar loop (~25 ARM instructions a group): the low bit of SPU
 * halfword H (our _u16[H ^ 1]) goes to bit 7 - H of word 0, so _u16[i] shifts by s_racacit_gbh_shift[i]; the rest is zero. The
 * PC build runs the same shift table in C (test_native_cull.c compares it with the lifted spu_gbh). */
static const int16_t s_racacit_gbh_shift[8] = { 6, 7, 4, 5, 2, 3, 0, 1 };
static inline u128 racacit_cull_gbh(u128 a)
{
    u128 r = spu_zero();
#if defined(__ARM_NEON)
    const uint16x8_t b = vandq_u16(vld1q_u16(a._u16), vdupq_n_u16(1));
    r._u32[0] = vaddvq_u16(vshlq_u16(b, vld1q_s16(s_racacit_gbh_shift)));
#else
    uint32_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint32_t)(a._u16[i] & 1u) << s_racacit_gbh_shift[i];
    r._u32[0] = v;
#endif
    return r;
}

/* ---- 0x3D0: test n groups of 8 triangles (16-bit indices, 48 bytes a group at r4; vertices from 0x120 at r5,
 * r6 = index count, r7 = cull sign) and append the kept triangles' indices at r3; returns the count written
 * in r3. The prologue first zeroes the 64 bytes after the index list (the last group's padding). ---- */
static int racacit_cull_3d0(spu_context* SPU_RESTRICT ctx)
{
    RACACIT_CULL_CALL(1);
    if (ctx->int_enable || !racacit_cull_on()) return 0;
    const u128 r3 = ctx->gpr[3], r4 = ctx->gpr[4], r5 = ctx->gpr[5], r6 = ctx->gpr[6], r7 = ctx->gpr[7];
    const int32_t n = (int32_t)spu_rotmai(spu_mpyu(spu_ai(r6, 23), spu_ila(0xAAAB)), -20)._u32[0];
    if (n < 1 || n > 4096) return 0;          /* 0: the lifted loop runs 2^32 passes; never seen */
    const u128 r58 = spu_shli(r6, 1);
    const u128 r53 = spu_a(r58, r4);          /* end of the index list */
    uint32_t plo, phi, ilo, ihi, olo, ohi;
    /* the padding must miss the tables the lifted prologue reads before it (0x3CC0) or after; the input
     * (read up to 3 groups early) must miss the output; each group advances the output by at most 48 bytes */
    if (!racacit_cull_span(r53._u32[0], 0x30u, &plo, &phi) || (plo < 0x3D30u && 0x3CC0u < phi)
        || !racacit_cull_span(r4._u32[0], 48u * (uint32_t)n, &ilo, &ihi)
        || !racacit_cull_span(r3._u32[0], 48u * (uint32_t)n, &olo, &ohi)
        || (ilo < ohi && olo < ihi))
        return 0;
    const uint32_t r4w = r4._u32[0], r5w = r5._u32[0];

    {   /* the prologue's padding, exactly (idempotent: the lifted code may run it again after a fallback below) */
        const u128 zero = spu_il(0);
        const u128 keep = spu_rotqmby(spu_il(-1), spu_sfi(spu_andi(r53, 15), 0));
        const u128 head = spu_selb(spu_ls_read128(ctx, r53._u32[0] + 0x0), zero, keep);
        spu_ls_write128(ctx, r53._u32[0] + 0x10, zero);
        spu_ls_write128(ctx, r53._u32[0] + 0x20, zero);
        spu_ls_write128(ctx, r53._u32[0] + 0x30, zero);
        spu_ls_write128(ctx, r53._u32[0] + 0x0, head);
    }
#if defined(RACACIT_CULL_V)
    if (racacit_cull_on() == 2 && racacit_cull_3d0_v(ctx, n, olo, ohi, r58)) return 1;
#endif
    {   /* the vertices are read one group early: none may lie in the output range */
        const u128 v104 = spu_a(spu_shufb_aa(spu_andi(r4, 15), spu_ilh(0x303)), spu_ls_read128(ctx, 0x3CC0));
        const uint32_t K = r5w - olo;
#if defined(__ARM_NEON)
        const uint32x4_t kv = vdupq_n_u32(K), mv = vdupq_n_u32(0x3FFF0u);
        uint32x4_t acc = vdupq_n_u32(0xFFFFFFFFu);
#else
        uint32_t acc = 0xFFFFFFFFu;
#endif
        for (int32_t k = 0; k < n; k++) {
            const uint32_t ib = r4w + 48u * (uint32_t)k;
            const u128 q0 = spu_ls_read128(ctx, ib + 0x00), q1 = spu_ls_read128(ctx, ib + 0x10),
                       q2 = spu_ls_read128(ctx, ib + 0x20), q3 = spu_ls_read128(ctx, ib + 0x30);
#if defined(__ARM_NEON)
            acc = racacit_cull_vmin(acc, spu_roti(spu_shufb(q0, q1, v104), 20), kv, mv);
            acc = racacit_cull_vmin(acc, spu_roti(spu_shufb(q2, q3, v104), 20), kv, mv);
            acc = racacit_cull_vmin(acc, spu_roti(spu_shufb(q1, q2, v104), 20), kv, mv);
#else
            acc = racacit_cull_vmin(acc, spu_roti(spu_shufb(q0, q1, v104), 20), K);
            acc = racacit_cull_vmin(acc, spu_roti(spu_shufb(q2, q3, v104), 20), K);
            acc = racacit_cull_vmin(acc, spu_roti(spu_shufb(q1, q2, v104), 20), K);
#endif
        }
#if defined(__ARM_NEON)
        if (vminvq_u32(acc) < ohi - olo) return 0;
#else
        if (acc < ohi - olo) return 0;
#endif
    }

    /* The loop, one group at a time: the symbolic run's names (tNNNN), the lifted loop's operations. */
    /* invariants (the prologue's, in the order the symbolic run met them) */
    const u128 v85 = spu_andi(r4, 15);
    const u128 v86 = spu_ilh(771);
    const u128 v91 = spu_shufb_aa(v85, v86);
    const u128 v90 = spu_ls_read128(ctx, 0x3cc0);
    const u128 v104 = spu_a(v91, v90);
    const u128 v180 = spu_ila(0x1cc0);
    const u128 v186 = spu_ai(v180, 16);
    const u128 v113 = spu_ls_read128(ctx, 0x3ce0);
    const u128 v115 = spu_ls_read128(ctx, 0x3cd0);
    const u128 v105 = spu_fsmbi(255);
    const u128 v103 = spu_ls_read128(ctx, 0x3d20);
    const u128 v88 = spu_il(0);
    const u128 v121 = spu_ls_read128(ctx, 0x3cf0);
    const u128 v119 = spu_ls_read128(ctx, 0x3d00);
    const u128 v107 = spu_ls_read128(ctx, 0x3d10);
    const u128 v167 = spu_ila(0xffff);
    const u128 v188 = spu_cgt(v88, r7);
    const u128 v164 = spu_ilh(254);
    const u128 v81 = spu_il(-1);
    const u128 v158 = spu_ilh(0xfe00);
    const u128 v176 = spu_il(6);
    u128 R3 = r3;
    for (int32_t k = 0; k < n; k++) {
        const uint32_t ib = r4w + 48u * (uint32_t)k;   /* this group's 24 indices (8 triangles) */
        const u128 t1050 = spu_ls_read128(ctx, ib + 0x20);
        const u128 t1053 = spu_ls_read128(ctx, ib + 0x30);
        const u128 t1065 = spu_shufb(t1050, t1053, v104);
        const u128 t1141 = spu_ori(t1065, 0);
        const u128 t1325 = spu_ori(t1141, 0);
        const u128 t1041 = spu_ls_read128(ctx, ib + 0x10);
        const u128 t1067 = spu_shufb(t1041, t1050, v104);
        const u128 t1077 = spu_roti(t1067, 20);
        const u128 t1128 = spu_rotqbyi(t1077, 8);
        const u128 t1140 = spu_ls_read128(ctx, r5w + t1128._u32[0]);
        const u128 t1072 = spu_roti(t1065, 20);
        const u128 t1096 = spu_rotqbyi(t1072, 4);
        const u128 t1124 = spu_ls_read128(ctx, r5w + t1096._u32[0]);
        const u128 t1176 = spu_shufb(t1140, t1124, v113);
        const u128 t855 = spu_ls_read128(ctx, ib + 0x30 - 48);
        const u128 t1013 = spu_ai(t855, 0);
        const u128 t1059 = spu_shufb(t1013, t1041, v104);
        const u128 t1066 = spu_roti(t1059, 20);
        const u128 t1118 = spu_ls_read128(ctx, r5w + t1066._u32[0]);
        const u128 t1080 = spu_rotqbyi(t1066, 12);
        const u128 t1134 = spu_ls_read128(ctx, r5w + t1080._u32[0]);
        const u128 t1152 = spu_shufb(t1118, t1134, v115);
        const u128 t1225 = spu_selb(t1176, t1152, v105);
        const u128 t1145 = spu_roti(t1128, 16);
        const u128 t1169 = spu_ls_read128(ctx, r5w + t1145._u32[0]);
        const u128 t1157 = spu_roti(t1096, 16);
        const u128 t1183 = spu_ls_read128(ctx, r5w + t1157._u32[0]);
        const u128 t1216 = spu_shufb(t1169, t1183, v113);
        const u128 t1153 = spu_roti(t1066, 16);
        const u128 t1203 = spu_ls_read128(ctx, r5w + t1153._u32[0]);
        const u128 t1162 = spu_roti(t1080, 16);
        const u128 t1206 = spu_ls_read128(ctx, r5w + t1162._u32[0]);
        const u128 t1222 = spu_shufb(t1203, t1206, v115);
        const u128 t1232 = spu_selb(t1216, t1222, v105);
        const u128 t1235 = spu_and(t1225, t1232);
        const u128 t1086 = spu_rotqbyi(t1077, 12);
        const u128 t1099 = spu_ls_read128(ctx, r5w + t1086._u32[0]);
        const u128 t1082 = spu_rotqbyi(t1072, 8);
        const u128 t1091 = spu_ls_read128(ctx, r5w + t1082._u32[0]);
        const u128 t1146 = spu_shufb(t1099, t1091, v113);
        const u128 t1076 = spu_rotqbyi(t1066, 4);
        const u128 t1102 = spu_ls_read128(ctx, r5w + t1076._u32[0]);
        const u128 t1111 = spu_ls_read128(ctx, r5w + t1077._u32[0]);
        const u128 t1158 = spu_shufb(t1102, t1111, v115);
        const u128 t1207 = spu_selb(t1146, t1158, v105);
        const u128 t1249 = spu_and(t1235, t1207);
        const u128 t1301 = spu_clgti(t1249, 0);
        const u128 t1175 = spu_roti(t1086, 16);
        const u128 t1194 = spu_ls_read128(ctx, r5w + t1175._u32[0]);
        const u128 t1155 = spu_roti(t1082, 16);
        const u128 t1197 = spu_ls_read128(ctx, r5w + t1155._u32[0]);
        const u128 t1255 = spu_shufb(t1194, t1197, v113);
        const u128 t1173 = spu_roti(t1076, 16);
        const u128 t1200 = spu_ls_read128(ctx, r5w + t1173._u32[0]);
        const u128 t1159 = spu_roti(t1077, 16);
        const u128 t1186 = spu_ls_read128(ctx, r5w + t1159._u32[0]);
        const u128 t1253 = spu_shufb(t1200, t1186, v115);
        const u128 t1285 = spu_selb(t1255, t1253, v105);
        const u128 t1105 = spu_ls_read128(ctx, r5w + t1072._u32[0]);
        const u128 t1084 = spu_rotqbyi(t1072, 12);
        const u128 t1094 = spu_ls_read128(ctx, r5w + t1084._u32[0]);
        const u128 t1150 = spu_shufb(t1105, t1094, v113);
        const u128 t1078 = spu_rotqbyi(t1066, 8);
        const u128 t1114 = spu_ls_read128(ctx, r5w + t1078._u32[0]);
        const u128 t1088 = spu_rotqbyi(t1077, 4);
        const u128 t1108 = spu_ls_read128(ctx, r5w + t1088._u32[0]);
        const u128 t1166 = spu_shufb(t1114, t1108, v115);
        const u128 t1177 = spu_selb(t1150, t1166, v105);
        const u128 t1290 = spu_and(t1285, t1177);
        const u128 t1143 = spu_roti(t1072, 16);
        const u128 t1172 = spu_ls_read128(ctx, r5w + t1143._u32[0]);
        const u128 t1147 = spu_roti(t1084, 16);
        const u128 t1189 = spu_ls_read128(ctx, r5w + t1147._u32[0]);
        const u128 t1241 = spu_shufb(t1172, t1189, v113);
        const u128 t1122 = spu_roti(t1078, 16);
        const u128 t1137 = spu_ls_read128(ctx, r5w + t1122._u32[0]);
        const u128 t1112 = spu_roti(t1088, 16);
        const u128 t1131 = spu_ls_read128(ctx, r5w + t1112._u32[0]);
        const u128 t1243 = spu_shufb(t1137, t1131, v115);
        const u128 t1293 = spu_selb(t1241, t1243, v105);
        const u128 t1298 = spu_and(t1290, t1293);
        const u128 t1307 = spu_clgti(t1298, 0);
        const u128 t1314 = spu_shufb(t1301, t1307, v103);
        const u128 t1228 = spu_selb(t1222, t1216, v105);
        const u128 t1126 = spu_shufb(t1102, t1111, v121);
        const u128 t1119 = spu_shufb(t1099, t1091, v119);
        const u128 t1181 = spu_selb(t1126, t1119, v105);
        const u128 t1220 = spu_shufb(t1203, t1206, v121);
        const u128 t1218 = spu_shufb(t1169, t1183, v119);
        const u128 t1233 = spu_selb(t1220, t1218, v105);
        const u128 t1179 = spu_selb(t1158, t1146, v105);
        const u128 t1242 = spu_fm(t1233, t1179);
        const u128 t1283 = spu_fms(t1228, t1181, t1242);
        const u128 t1148 = spu_shufb(t1118, t1134, v121);
        const u128 t1259 = spu_shufb(t1140, t1124, v119);
        const u128 t1269 = spu_shufb(t1148, t1259, v107);
        const u128 t1236 = spu_shufb(t1220, t1218, v107);
        const u128 t1234 = spu_shufb(t1126, t1119, v107);
        const u128 t1246 = spu_fm(t1228, t1234);
        const u128 t1268 = spu_fms(t1236, t1179, t1246);
        const u128 t1279 = spu_selb(t1148, t1259, v105);
        const u128 t1244 = spu_fm(t1236, t1181);
        const u128 t1258 = spu_fms(t1233, t1234, t1244);
        const u128 t1184 = spu_selb(t1152, t1176, v105);
        const u128 t1273 = spu_fm(t1258, t1184);
        const u128 t1287 = spu_fma(t1268, t1279, t1273);
        const u128 t1304 = spu_fma(t1283, t1269, t1287);
        const u128 t1318 = spu_cgt(v88, t1304);
        const u128 t1192 = spu_selb(t1166, t1150, v105);
        const u128 t1154 = spu_shufb(t1137, t1131, v121);
        const u128 t1212 = spu_shufb(t1172, t1189, v119);
        const u128 t1223 = spu_selb(t1154, t1212, v105);
        const u128 t1144 = spu_shufb(t1114, t1108, v121);
        const u128 t1121 = spu_shufb(t1105, t1094, v119);
        const u128 t1195 = spu_selb(t1144, t1121, v105);
        const u128 t1252 = spu_selb(t1243, t1241, v105);
        const u128 t1260 = spu_fm(t1195, t1252);
        const u128 t1277 = spu_fms(t1192, t1223, t1260);
        const u128 t1214 = spu_shufb(t1200, t1186, v121);
        const u128 t1245 = spu_shufb(t1194, t1197, v119);
        const u128 t1267 = spu_shufb(t1214, t1245, v107);
        const u128 t1156 = spu_shufb(t1144, t1121, v107);
        const u128 t1231 = spu_shufb(t1154, t1212, v107);
        const u128 t1237 = spu_fm(t1192, t1231);
        const u128 t1256 = spu_fms(t1156, t1252, t1237);
        const u128 t1254 = spu_selb(t1214, t1245, v105);
        const u128 t1227 = spu_fm(t1156, t1223);
        const u128 t1240 = spu_fms(t1195, t1231, t1227);
        const u128 t1262 = spu_selb(t1253, t1255, v105);
        const u128 t1266 = spu_fm(t1240, t1262);
        const u128 t1281 = spu_fma(t1256, t1254, t1266);
        const u128 t1295 = spu_fma(t1277, t1267, t1281);
        const u128 t1313 = spu_cgt(v88, t1295);
        const u128 t1323 = spu_selb(t1318, t1313, v167);
        const u128 t1327 = spu_xor(t1323, v188);
        const u128 t1333 = spu_nor(t1314, t1327);
        const u128 t1340 = racacit_cull_gbh(t1333);
        const u128 t1347 = spu_shli(t1340, 5);
        const u128 t1362 = spu_ls_read128(ctx, v186._u32[0] + t1347._u32[0]);
        const u128 t1330 = spu_andi(R3, 15);
        const u128 t1336 = spu_sfi(t1330, 0);
        const u128 t1378 = spu_rotqby(t1362, t1336);
        const u128 t1389 = spu_shufb_aa(t1325, t1378);
        const u128 t1359 = spu_ls_read128(ctx, v180._u32[0] + t1347._u32[0]);
        const u128 t1376 = spu_rotqby(t1359, t1336);
        const u128 t1385 = spu_rothi(t1376, 8);
        const u128 t1396 = spu_selb(t1376, t1385, v164);
        const u128 t1402 = spu_cgtb(v88, t1396);
        const u128 t1407 = spu_selb(t1389, v88, t1402);
        const u128 t1372 = spu_rotqmby(v81, t1336);
        const u128 t1411 = spu_selb(t1407, v88, t1372);
        const u128 t1261 = spu_rotqbii(t1067, 0);
        const u128 t1399 = spu_selb(t1376, t1385, v158);
        const u128 t1408 = spu_shufb(t1261, t1325, t1399);
        const u128 t1415 = spu_selb(t1408, t1407, t1372);
        const u128 t1272 = spu_ls_read128(ctx, R3._u32[0] + 0x0);
        const u128 t1167 = spu_ori(t1059, 0);
        const u128 t1363 = spu_ori(t1167, 0);
        const u128 t1406 = spu_shufb(t1363, t1261, t1396);
        const u128 t1413 = spu_selb(t1406, t1389, t1402);
        const u128 t1417 = spu_selb(t1272, t1413, t1372);
        const u128 t1419 = spu_selb(t1413, t1408, t1372);
        const u128 t1388 = spu_cntb(t1340);
        spu_ls_write128(ctx, R3._u32[0] + 0x30, t1411);
        spu_ls_write128(ctx, R3._u32[0] + 0x20, t1415);
        spu_ls_write128(ctx, R3._u32[0] + 0x0, t1417);
        spu_ls_write128(ctx, R3._u32[0] + 0x10, t1419);
        R3 = spu_mpya(t1388, v176, R3);
    }

    /* the routine's exit: r3 = (min(out, r3 + 2 * r6) - r3) / 2, the index count written */
    const u128 r46 = spu_a(r58, r3);
    ctx->gpr[3] = spu_rotmai(spu_sf(spu_ai(r3, 0), spu_selb(R3, r46, spu_cgt(R3, r46))), -1);
    return 1;
}

#endif /* RACACIT_NATIVE_CULL_H */
