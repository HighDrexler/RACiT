#!/usr/bin/env python3
"""Native version of the animation job's matrix loop (0x4ED0; QfB d477fb4f8559, ToD 00b730f78d78: the same code), Android, 2026-12-29.
A pass is one bone: quaternion -> rows (0x6E70 in QfB, 0x6E80 in ToD, a call), x its scale, x the parent's matrix, stored; the bone's number goes into a list
that grows when its flag is set. Lifted, a pass writes ~80 registers back for the call and loads them again, and tests its numbers in
five places (ToD: 7 % of the job lanes, without the call).

Every pass but the last: the same operations in the same order and rounding (toward zero, denormals flushed: RZ109_KEEP is above it).
Everything a pass reads is read before it writes; where the lifted order would have read back something just written (stack rows,
list, output over the parent's matrix) the pass is left to the lifted loop, with all that follow. Range: quaternion under 2^30, rows
and parent under 2^60, so no result leaves the normal range; else also left to the lifted loop. The last pass is always the lifted
one, so every register it leaves is set by the original code. Found by the exact text of the loop and of the function it calls.
MAT_FAST=0: off. MAT_FAST_CHECK=<n>: every n-th call also runs on a copy of the local store and is compared with the lifted loop.

usage: mat_fast_apply.py <spu_recomp.c, changed in place>   (after rz109_apply.py)"""
import hashlib, re, sys

HEAD = r'''
/* ---- mat_fast (tools/mat_fast_apply.py) ---- */
#if defined(__aarch64__) || defined(MAT_FAST_TEST)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arm_neon.h>
typedef struct { u128 r82, r84, r85, r86, r88, r89; } mf_carry;
static int g_mf_on = -1, g_mf_chk; static unsigned g_mf_calls, g_mf_bad, g_mf_cmp, g_mf_left;
static SPU_THREAD_LOCAL uint8_t* t_mf_ls; static SPU_THREAD_LOCAL int t_mf_armed; static SPU_THREAD_LOCAL mf_carry t_mf_c;
static __attribute__((noinline, cold)) void mf_init(void) {
    const char* e = getenv("MAT_FAST"); const char* c = getenv("MAT_FAST_CHECK");
    g_mf_chk = c ? atoi(c) : 0; g_mf_on = !(e && e[0] == '0');
}
static __attribute__((noinline, cold)) uint8_t* mf_arm(const uint8_t* ls) {
    if (__atomic_add_fetch(&g_mf_calls, 1, __ATOMIC_RELAXED) % (unsigned)g_mf_chk) return NULL;
    if (!t_mf_ls && !(t_mf_ls = (uint8_t*)malloc(0x40000))) return NULL;
    memcpy(t_mf_ls, ls, 0x40000); return t_mf_ls;
}
static __attribute__((noinline, cold)) void mf_cmp(const uint8_t* ls, const mf_carry* c) {
    t_mf_armed = 0;
    const unsigned k = __atomic_add_fetch(&g_mf_cmp, 1, __ATOMIC_RELAXED);
    if (memcmp(ls, t_mf_ls, 0x40000) || memcmp(c, &t_mf_c, sizeof *c)) { const unsigned b = __atomic_add_fetch(&g_mf_bad, 1, __ATOMIC_RELAXED);
        if (b <= 20) { int i = 0, j = 0; while (i < 0x40000 && ls[i] == t_mf_ls[i]) i++; while (j < (int)sizeof *c && ((const uint8_t*)c)[j] == ((const uint8_t*)&t_mf_c)[j]) j++;
            fprintf(stderr, "[mat-fast] DIFF at LS 0x%05X, register %d of the carry\n", i, j / 16); } }
    if (!(k & (k - 1)) || !(k & 0x3FFF)) fprintf(stderr, "[mat-fast] compared %u diff %u (%u calls left to the lifted loop)\n", k, g_mf_bad, g_mf_left);
}
#define MF_CMP() do { if (__builtin_expect(g_mf_chk, 0) && t_mf_armed) { const mf_carry c_ = { r82, r84, r85, r86, r88, r89 }; mf_cmp(ls, &c_); } } while (0)
#define MF_I static inline __attribute__((always_inline))
MF_I uint32x4_t mf_u(u128 a) { uint32x4_t r; memcpy(&r, &a, 16); return r; }
MF_I u128 mf_x(uint32x4_t a) { u128 r; memcpy(&r, &a, 16); return r; }
MF_I uint32x4_t mf_rev(uint32x4_t a) { return vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(a))); }
MF_I uint32x4_t mf_ld(const uint8_t* ls, uint32_t a) { uint32x4_t r; memcpy(&r, ls + (a & 0x3FFF0u), 16); return mf_rev(r); }
MF_I void mf_st(uint8_t* ls, uint32_t a, uint32x4_t v) { v = mf_rev(v); memcpy(ls + (a & 0x3FFF0u), &v, 16); }
MF_I uint32x4_t mf_p0(float32x4_t v) { const uint32x4_t t = vreinterpretq_u32_f32(v); return vbicq_u32(t, vceqzq_u32(vshlq_n_u32(t, 1))); }   /* -0 -> +0 */
MF_I void mf_add(u128* a, uint32_t v) { for (int i = 0; i < 4; i++) a->_u32[i] += v; }
MF_I int mf_apart(uint32_t a, uint32_t la, uint32_t b, uint32_t lb) { return a + la <= b || b + lb <= a; }
#define MF_F(x) vreinterpretq_f32_u32(x)
#define MF_TOP(v) vshlq_n_u32((v), 1)                      /* sign out: magnitudes compare as integers */
MF_I uint32x4_t mf_row(uint32x4_t R, float32x4_t m0, float32x4_t m1, float32x4_t m2, float32x4_t m3) {
    const float32x4_t r = MF_F(R);
    return mf_p0(vaddq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(m0, r, 0), m2, r, 2), vfmaq_laneq_f32(vmulq_laneq_f32(m1, r, 1), m3, r, 3))); }

static __attribute__((noinline)) void mf_mats(const spu_context* ctx, uint8_t* ls, int rz, mf_carry* c) {
    if (__builtin_expect(g_mf_on < 0, 0)) mf_init();
    const uint32_t n0 = ctx->gpr[90]._u32[0] - c->r88._u32[0];
    if (!g_mf_on || !rz || n0 < 2u || n0 > 2048u) return;
    for (int j = 0; j < 4; j++) if (ctx->gpr[81]._u32[j] != 0x00010203u) return;
    /* the called function's constants, read from the job's own memory there: they have to be these */
    static const uint32_t K[7][5] = { { 0x7220, 0x04050607, 0x08090A0B, 0x00010203, 0x00010203 }, { 0x7230, 0x08090A0B, 0x00010203, 0x04050607, 0x00010203 }, { 0x7270, 0, 0, 0, 0x3F800000 },
        { 0x7300, 0xFFFFFFFF, 0, 0, 0 }, { 0x7320, 0, 0, 0xFFFFFFFF, 0 }, { 0x7340, 0xFFFFFFFF, 0, 0, 0xFFFFFFFF }, { 0x7360, 0, 0, 0xFFFFFFFF, 0xFFFFFFFF } };
    { uint32x4_t t = vdupq_n_u32(0); for (int k = 0; k < 7; k++) t = vorrq_u32(t, veorq_u32(mf_ld(ls, K[k][0]), vld1q_u32(&K[k][1]))); if (vmaxvq_u32(t)) return; }
    const uint32_t s0 = (ctx->gpr[1]._u32[0] + 0x20u) & 0x3FFF0u, o0 = c->r82._u32[0] & 0x3FFF0u, g0 = c->r86._u32[0] & 0x3FFF0u, k0 = (c->r86._u32[0] - 0x1900u) & 0x3FFF0u,
        q0 = c->r85._u32[0] & 0x3FFF0u, h0 = (2u * c->r89._u32[0] + ctx->gpr[87]._u32[0]) & 0x3FFF0u, hn = 2u * n0 + 32u;
    if (s0 + 64u > 0x40000u || o0 + 64u * n0 > 0x40000u || g0 + 16u * n0 > 0x40000u || k0 + 16u * n0 > 0x40000u || q0 + 64u * n0 > 0x40000u || h0 + hn > 0x40000u) return;
    if (!mf_apart(s0, 64, q0, 64u * n0) || !mf_apart(s0, 64, g0, 16u * n0) || !mf_apart(s0, 64, k0, 16u * n0) || !mf_apart(h0, hn, g0, 16u * n0) ||
        !mf_apart(s0, 64, 0x7220, 0x150) || !mf_apart(h0, hn, 0x7220, 0x150) || !mf_apart(o0, 64u * n0, 0x7220, 0x150)) return;
    uint32_t n = n0 - 1; uint8_t* p = ls;
    if (__builtin_expect(g_mf_chk, 0)) { if (!(p = mf_arm(ls))) return; n++; }
    static const uint8_t PA[16] = { 4,5,6,7, 8,9,10,11, 0,1,2,3, 0,1,2,3 }, PB[16] = { 8,9,10,11, 0,1,2,3, 4,5,6,7, 0,1,2,3 };      /* y z x x / z x y x */
    static const uint32_t L0[4] = { ~0u, 0, 0, 0 }, L1[4] = { 0, ~0u, 0, 0 }, L2[4] = { 0, 0, ~0u, 0 }, L3[4] = { 0, 0, 0, ~0u }, R3[4] = { 0, 0, 0, 0x3F800000 };
    const uint8x16_t pa = vld1q_u8(PA), pb = vld1q_u8(PB); const uint32x4_t l0 = vld1q_u32(L0), l1 = vld1q_u32(L1), l2 = vld1q_u32(L2), l3 = vld1q_u32(L3), row3 = vld1q_u32(R3);
    const uint32x4_t sel = mf_u(ctx->gpr[93]), alt = mf_u(ctx->gpr[91]), lim = vdupq_n_u32(0xBB000000u), qlim = vdupq_n_u32(0x9D000000u), ones = vdupq_n_u32(1); const float32x4_t one = vdupq_n_f32(1.0f);
    const uint32_t tab = ctx->gpr[83]._u32[0], scl = ctx->gpr[92]._u32[0] + 0x10u, list = ctx->gpr[87]._u32[0], num = c->r88._u32[0];
    uint32x4_t cnt = mf_u(c->r89); uint32_t i = 0, ia = c->r84._u32[0];
    for (; i < n; i++, ia += 8) {
        const uint32_t ib = (ia + 2u) & 0x3FFF0u, io = ((ia & 15u) + 2u) & 15u, e = (uint32_t)(int32_t)(int16_t)(p[ib + io] << 8 | p[ib + ((io + 1u) & 15u)]) << 6;
        const uint32_t m = (tab + e) & 0x3FFF0u, t = (scl + e) & 0x3FFF0u, o = o0 + 64u * i, h = (2u * vgetq_lane_u32(cnt, 0) + list) & 0x3FFFEu;
        if (__builtin_expect((m > 0x3FFC0u) | (m - s0 + 63u < 127u) | (m - o + 63u < 127u) | ((h & 0x3FFF0u) - m < 64u) | (t - s0 < 64u), 0)) break;
        const uint32x4_t Q = mf_ld(p, q0 + 64u * i), S = mf_ld(p, q0 + 64u * i + 0x20u), T = mf_ld(p, t), M = mf_ld(p, k0 + 16u * i), fl = mf_ld(p, g0 + 16u * i);
        const uint32x4_t m0 = mf_ld(p, m), m1 = mf_ld(p, m + 0x10u), m2 = mf_ld(p, m + 0x20u), m3 = mf_ld(p, m + 0x30u);
        /* 0x6E80: the rows of the quaternion */
        const float32x4_t q = MF_F(Q), d = vaddq_f32(q, q), a = MF_F(vreinterpretq_u32_u8(vqtbl1q_u8(vreinterpretq_u8_u32(Q), pa))), b = MF_F(vreinterpretq_u32_u8(vqtbl1q_u8(vreinterpretq_u8_u32(Q), pb))),
            da = vaddq_f32(a, a), db = vaddq_f32(b, b);
        const uint32x4_t u = vbicq_u32(vreinterpretq_u32_f32(vfmsq_laneq_f32(vmulq_f32(a, d), b, d, 3)), l3), v = vreinterpretq_u32_f32(vfmsq_f32(vfmsq_f32(one, a, da), b, db)),
            w = vreinterpretq_u32_f32(vfmaq_f32(vmulq_laneq_f32(a, d, 3), b, d));
        const uint32x4_t f0 = vbslq_u32(l0, v, vbslq_u32(l1, w, u)), f1 = vbslq_u32(l1, v, vbslq_u32(l2, w, u)), f2 = vbslq_u32(l2, v, vbslq_u32(l0, w, u)), f3 = vbslq_u32(sel, S, row3);
        /* x the scale, x the parent */
        const float32x4_t k = MF_F(vbslq_u32(M, alt, T));
        const uint32x4_t r0 = mf_p0(vmulq_f32(MF_F(f0), k)), r1 = mf_p0(vmulq_f32(MF_F(f1), k)), r2 = mf_p0(vmulq_f32(MF_F(f2), k)), r3 = vbslq_u32(sel, mf_p0(vmulq_f32(MF_F(f3), MF_F(T))), f3);
        const uint32x4_t top = vmaxq_u32(vmaxq_u32(vmaxq_u32(MF_TOP(r0), MF_TOP(r1)), vmaxq_u32(MF_TOP(r2), MF_TOP(r3))), vmaxq_u32(vmaxq_u32(MF_TOP(m0), MF_TOP(m1)), vmaxq_u32(MF_TOP(m2), MF_TOP(m3))));
        if (__builtin_expect(vmaxvq_u32(vorrq_u32(vcgeq_u32(top, lim), vcgeq_u32(MF_TOP(Q), qlim))), 0)) break;
        const uint32x4_t x0 = mf_row(r0, MF_F(m0), MF_F(m1), MF_F(m2), MF_F(m3)), x1 = mf_row(r1, MF_F(m0), MF_F(m1), MF_F(m2), MF_F(m3)),
            x2 = mf_row(r2, MF_F(m0), MF_F(m1), MF_F(m2), MF_F(m3)), x3 = mf_row(r3, MF_F(m0), MF_F(m1), MF_F(m2), MF_F(m3));
        mf_st(p, s0, r0); mf_st(p, s0 + 0x10u, r1); mf_st(p, s0 + 0x20u, r2); mf_st(p, s0 + 0x30u, r3);
        { const uint32_t v16 = num + i; p[h] = (uint8_t)(v16 >> 8); p[h + 1u] = (uint8_t)v16; }
        mf_st(p, o, x0); mf_st(p, o + 0x10u, x1); mf_st(p, o + 0x20u, x2); mf_st(p, o + 0x30u, x3);
        cnt = vaddq_u32(cnt, vandq_u32(fl, ones));
    }
    if (__builtin_expect(i != n, 0)) __atomic_add_fetch(&g_mf_left, 1, __ATOMIC_RELAXED);
    mf_carry r = *c;
    mf_add(&r.r82, 64u * i); mf_add(&r.r84, 8u * i); mf_add(&r.r85, 64u * i); mf_add(&r.r86, 16u * i); mf_add(&r.r88, i); r.r89 = mf_x(cnt);
    if (p != ls) { if (i == n) { t_mf_c = r; t_mf_armed = 1; } return; }
    *c = r;
}
#endif
'''
COND = '#if defined(__aarch64__) || defined(MAT_FAST_TEST)\n'
CALL = COND + r'''    { mf_carry mf_c = { r82, r84, r85, r86, r88, r89 }; mf_mats(ctx, ls, rz109_rz, &mf_c);
      r82 = mf_c.r82; r84 = mf_c.r84; r85 = mf_c.r85; r86 = mf_c.r86; r88 = mf_c.r88; r89 = mf_c.r89; }
#endif'''
CMP = COND + '    MF_CMP();\n#endif'
KNOWN = {'86b7648e3511e7ee'}

def find(lines):
    """the promoted copy's loop at loc_00004ED0 (label line, goto line) and the hash of its text with that of the function it calls"""
    out = []
    for i, l in enumerate(lines):
        if l.strip() != 'loc_00004ED0:': continue
        for j in range(i + 1, min(i + 420, len(lines))):
            if 'goto loc_00004ED0;' in lines[j]:
                if 'SPU_LOOP_BARRIER' in lines[j]: out.append((i, j))
                break
    if len(out) != 1: return None
    i, j = out[0]
    c = [m.group(1) for l in lines[i:j] for m in [re.search(r'_spu_func_(0000\w{4})_p\(ctx\); spu_drain_call', l)] if m]
    if len(c) != 1: return None
    k = [n for n, l in enumerate(lines) if re.match(r'void \w+_spu_func_%s_p\(spu_context\* ctx\) \{' % c[0], l)]
    if len(k) != 1: return None
    e = next(n for n in range(k[0], len(lines)) if lines[n].startswith('}'))
    t = '\n'.join(x.strip() for x in lines[i:j + 1] + lines[k[0]:e + 1]).replace('spu_func_' + c[0], 'spu_func_ROWS')     # QfB 0x6E70, ToD 0x6E80
    return i, j, hashlib.sha1(re.sub(r'jobmod_[0-9a-f]+_e\w+?_at[0-9A-F]{8}', 'JOB', t).encode()).hexdigest()[:16]

def main():
    src = open(sys.argv[1], encoding='latin1', newline='').read()
    nl = '\r\n' if '\r\n' in src else '\n'; lines = src.replace('\r\n', '\n').split('\n')
    if 'mat_fast' in src: print('already applied'); return
    f = find(lines)
    if '--hash' in sys.argv: print(f); return
    if not f or f[2] not in KNOWN: print('no known loop'); return
    out = []
    for i, l in enumerate(lines):
        if i == f[0]: out.append(CALL)
        out.append(l)
        if i == f[1]: out.append(CMP)
        if l.strip() == '#include "spu_helpers.h"': out.extend(HEAD.split('\n'))
    open(sys.argv[1], 'w', encoding='latin1', newline='').write(nl.join('\n'.join(out).split('\n')))
    print('ok: 1 loops')
main()
