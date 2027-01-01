#!/usr/bin/env python3
"""Native versions of the two loops of the triangle job (QfB 0e9b352c5302, ToD d6470883a345: the same code), Android, 2026-12-29.
  0x5908 vertices: three signed halfwords -> floats (stored), x the matrix (stored) with the clip bits of -1/+1 beside it
  0x5BB8 triangles: three indices, the winding of the three vertices and their clip bits; the ones that stay are stored closed up
The lifted triangle loop never took its batched path: the vertex's fourth word is a marker (0xFFFF0011), and the check for numbers
the host cannot hold looks at all four, so every float operation went through the redo (QfB: 5.5 % + 4.3 % of the job lanes).

Every pass but the last: the lifted loop's memory accesses in its order (the indices are closed up in place, so it matters), its
float operations in its order and rounding (toward zero, denormals flushed: RZ109_KEEP is above it). Range: with inputs under 2^60
no result leaves the normal range; triangles with a larger one are left to the lifted loop with all that follow, vertices are
halfwords, so there the matrix is looked at once. The shuffles are read from the registers (any index pattern) or have to be the
job's own, else the lifted loop does it all. It always does the last pass, so every register it leaves is set by the original code.
Found by their exact text (label removed). TRIM_FAST=0: off. TRIM_FAST_CHECK=<n>: every n-th call also runs on a copy of the local
store and is compared with the lifted loop (local store and the registers the passes carry).

usage: trim_fast_apply.py <spu_recomp.c, changed in place>   (after rz109_apply.py)"""
import hashlib, re, sys

HEAD = r'''
/* ---- trim_fast (tools/trim_fast_apply.py) ---- */
#if defined(__aarch64__) || defined(TRIM_FAST_TEST)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arm_neon.h>
typedef struct { u128 r5, r6, r8, r9, r10, r11, r26, r27, r28, r30, r31, r32, r33, r35; } tv_carry;
typedef struct { u128 r3, r4, r6, r9, r10, r11, r28, r29, r30, r31, r35, r36, r43, r44; } tt_carry;
static int g_tf_on = -1, g_tf_chk; static unsigned g_tf_calls, g_tf_bad, g_tf_cmp, g_tf_left;
static SPU_THREAD_LOCAL uint8_t* t_tf_ls; static SPU_THREAD_LOCAL int t_tf_armed; static SPU_THREAD_LOCAL union { tv_carry v; tt_carry t; } t_tf_c;
static __attribute__((noinline, cold)) void tf_init(void) {
    const char* e = getenv("TRIM_FAST"); const char* c = getenv("TRIM_FAST_CHECK");
    g_tf_chk = c ? atoi(c) : 0; g_tf_on = !(e && e[0] == '0');
}
static __attribute__((noinline, cold)) uint8_t* tf_arm(const uint8_t* ls) {
    if (__atomic_add_fetch(&g_tf_calls, 1, __ATOMIC_RELAXED) % (unsigned)g_tf_chk) return NULL;
    if (!t_tf_ls && !(t_tf_ls = (uint8_t*)malloc(0x40000))) return NULL;
    memcpy(t_tf_ls, ls, 0x40000); return t_tf_ls;
}
static __attribute__((noinline, cold)) void tf_cmp(const uint8_t* ls, const void* c, size_t n, int loop) {
    t_tf_armed = 0;
    const unsigned k = __atomic_add_fetch(&g_tf_cmp, 1, __ATOMIC_RELAXED);
    if (memcmp(ls, t_tf_ls, 0x40000) || memcmp(c, &t_tf_c, n)) { const unsigned b = __atomic_add_fetch(&g_tf_bad, 1, __ATOMIC_RELAXED);
        if (b <= 20) { int i = 0, j = 0; while (i < 0x40000 && ls[i] == t_tf_ls[i]) i++; while (j < (int)n && ((const uint8_t*)c)[j] == ((const uint8_t*)&t_tf_c)[j]) j++;
            fprintf(stderr, "[trim-fast] DIFF loop %d at LS 0x%05X, register %d of the carry\n", loop, i, j / 16); } }
    if (!(k & (k - 1)) || !(k & 0x3FFF)) fprintf(stderr, "[trim-fast] compared %u diff %u (%u calls left to the lifted loop)\n", k, g_tf_bad, g_tf_left);
}
#define TF_CMP_V() do { if (__builtin_expect(g_tf_chk, 0) && t_tf_armed) { const tv_carry c_ = { r5, r6, r8, r9, r10, r11, r26, r27, r28, r30, r31, r32, r33, r35 }; \
    tf_cmp(ls, &c_, sizeof c_, 1); } } while (0)
#define TF_CMP_T() do { if (__builtin_expect(g_tf_chk, 0) && t_tf_armed) { tt_carry c_ = { r3, r4, r6, r9, r10, r11, r28, r29, r30, r31, r35, r36, r43, r44 }; \
    c_.r36._u32[2] = c_.r36._u32[3] = 0; tf_cmp(ls, &c_, sizeof c_, 2); } } while (0)     /* r36: the marker's product is not a number, and nothing reads it */
#define TF_I static inline __attribute__((always_inline))
TF_I uint32x4_t tf_u(u128 a) { uint32x4_t r; memcpy(&r, &a, 16); return r; }
TF_I float32x4_t tf_f(u128 a) { return vreinterpretq_f32_u32(tf_u(a)); }
TF_I u128 tf_x(uint32x4_t a) { u128 r; memcpy(&r, &a, 16); return r; }
TF_I uint32x4_t tf_rev(uint32x4_t a) { return vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(a))); }
TF_I uint32x4_t tf_ld(const uint8_t* ls, uint32_t a) { uint32x4_t r; memcpy(&r, ls + (a & 0x3FFF0u), 16); return r; }     /* the bytes as they lie there */
TF_I void tf_st(uint8_t* ls, uint32_t a, uint32x4_t v) { memcpy(ls + (a & 0x3FFF0u), &v, 16); }
TF_I uint32x4_t tf_tb(uint32x4_t a, uint32x4_t b, uint8x16_t p) { const uint8x16x2_t t = { { vreinterpretq_u8_u32(a), vreinterpretq_u8_u32(b) } }; return vreinterpretq_u32_u8(vqtbl2q_u8(t, p)); }
TF_I uint32x4_t tf_p0(float32x4_t v) { const uint32x4_t t = vreinterpretq_u32_f32(v); return vbicq_u32(t, vceqzq_u32(vshlq_n_u32(t, 1))); }   /* -0 -> +0 */
TF_I int tf_is(u128 a, uint32_t v) { return a._u32[0] == v && a._u32[1] == v && a._u32[2] == v && a._u32[3] == v; }
TF_I int tf_eq(u128 a, uint32x4_t v) { return vminvq_u32(vceqq_u32(tf_u(a), v)) != 0; }
TF_I void tf_add(u128* a, uint32_t v) { for (int i = 0; i < 4; i++) a->_u32[i] += v; }
#define TF_TOP(v) vshlq_n_u32((v), 1)                      /* sign out: magnitudes compare as integers */
#define TF_LIM 0xBB000000u                                 /* 2^60 */

TF_I void tf_verts(uint8_t* ls, int rz, tv_carry* c, u128 out, u128 raw, u128 step, u128 my, u128 mx, u128 pm, u128 po, u128 src, u128 r17, u128 pz, u128 py, u128 px,
        u128 one, u128 zero, u128 mz, u128 mw) {
    if (__builtin_expect(g_tf_on < 0, 0)) tf_init();
    const uint32_t st = step._u32[0], cnt = c->r6._u32[0];
    if (!g_tf_on || !rz || st - 1u > 0xFFFu || cnt > 0x100000u || cnt < 2 * st || cnt % st) return;
    uint32_t n = cnt / st - 1;
    const uint32_t lo = c->r5._u32[0] & 0xFFu;
    if (!tf_is(px, 0x00010203u) || !tf_is(py, 0x04050607u) || !tf_is(pz, 0x08090A0Bu) || !tf_is(r17, 0x03030303u) || !tf_is(c->r33, lo * 0x01010101u)) return;
    { uint32x4_t t = vmaxq_u32(vmaxq_u32(TF_TOP(tf_u(mx)), TF_TOP(tf_u(my))), vmaxq_u32(TF_TOP(tf_u(mz)), TF_TOP(tf_u(mw))));
      t = vmaxq_u32(vmaxq_u32(t, vmaxq_u32(TF_TOP(tf_u(one)), TF_TOP(tf_u(zero)))), vmaxq_u32(vmaxq_u32(TF_TOP(tf_u(c->r30)), TF_TOP(tf_u(c->r35))), TF_TOP(tf_u(c->r11))));
      if (vmaxvq_u32(t) >= TF_LIM) return; }
    /* the patterns, from the registers: src (+ the address's low bits), pm (the clip masks' bytes, one bit each), po (position and bits) */
    uint8_t sp[16], op[16], oc[16]; uint32_t wl[4] = { 0 }, wg[4] = { 0 }, kb = 0;
    for (int j = 0; j < 16; j++) {
        const uint8_t s = src._u8[j], m = pm._u8[j ^ 3], o = po._u8[j ^ 3];
        if (s > 16 && !(s >= 0x80 && s <= 0xB0)) return;
        sp[j] = s;
        const uint32_t bit = 0x8000u >> j;
        if (m >= 0xC0) { if (m < 0xE0) kb |= bit; } else if (m < 0x80) { if ((m & 0x1F) < 16) wl[(m & 0x1F) >> 2] |= bit; else wg[((m & 0x1F) - 16) >> 2] |= bit; }
        op[j] = o < 0x80 ? (uint8_t)((o & 0x1F) ^ 3) : 0x80; oc[j] = o >= 0xE0 ? 0x80 : o >= 0xC0 ? 0xFF : 0; }
    for (int j = 0; j < 4; j++) if (c->r31._u32[j] + 1u > 1u || c->r32._u32[j] + 1u > 1u) return;
    const uint8x16_t SP = vld1q_u8(sp), OP = vld1q_u8(op); const uint32x4_t OC = vreinterpretq_u32_u8(vld1q_u8(oc)), WL = vld1q_u32(wl), WG = vld1q_u32(wg);
    const float32x4_t X = tf_f(mx), Y = tf_f(my), Z = tf_f(mz), W = tf_f(mw), hi = tf_f(one), z0 = tf_f(zero);
    uint8_t* p = ls;
    if (__builtin_expect(g_tf_chk, 0)) { if (!(p = tf_arm(ls))) return; n++; }
    uint32_t a = c->r5._u32[0], o = c->r28._u32[0];
    const uint32_t oa = out._u32[0], ra = raw._u32[0];
    uint32x4_t q0 = tf_rev(tf_u(c->r26)), q1 = tf_rev(tf_u(c->r27)), T = tf_u(c->r8), f0 = tf_u(c->r9), f1 = tf_u(c->r10), lt = tf_u(c->r31), gt = tf_u(c->r32);
    float32x4_t f2 = tf_f(c->r11), zz = tf_f(c->r30), part = tf_f(c->r35);
    for (uint32_t i = 0; i < n; i++, o += 16) {
        tf_st(p, ra + o, tf_rev(f0));
        const uint32_t bits = kb + vaddvq_u32(vorrq_u32(vandq_u32(lt, WL), vandq_u32(gt, WG)));
        const uint32x4_t po4 = vorrq_u32(tf_tb(T, vsetq_lane_u32(bits, vdupq_n_u32(0), 0), OP), OC);
        f0 = f1; f1 = vreinterpretq_u32_f32(f2);
        T = tf_p0(vfmaq_f32(part, Z, zz));
        part = vfmaq_laneq_f32(vfmaq_laneq_f32(W, X, f2, 0), Y, f2, 1);
        zz = vdupq_laneq_f32(f2, 2);
        f2 = vcvtq_n_f32_s32(vreinterpretq_s32_u32(tf_tb(q0, q1, vaddq_u8(SP, vdupq_n_u8((uint8_t)(a & 15u))))), 16);
        a += st; q1 = tf_ld(p, a + 0x10); q0 = tf_ld(p, a);
        lt = vcgtq_f32(z0, vreinterpretq_f32_u32(T)); gt = vcgtq_f32(vreinterpretq_f32_u32(T), hi);
        tf_st(p, oa + o, po4);
    }
    tv_carry w = *c;
    for (int j = 0; j < 4; j++) { w.r5._u32[j] += step._u32[j] * n; w.r6._u32[j] -= step._u32[j] * n; w.r28._u32[j] += 16 * n; }
    w.r8 = tf_x(T); w.r9 = tf_x(f0); w.r10 = tf_x(f1); w.r11 = tf_x(vreinterpretq_u32_f32(f2)); w.r26 = tf_x(tf_rev(q0)); w.r27 = tf_x(tf_rev(q1));
    w.r30 = tf_x(vreinterpretq_u32_f32(zz)); w.r31 = tf_x(lt); w.r32 = tf_x(gt); w.r33 = tf_x(vdupq_n_u32((a & 0xFFu) * 0x01010101u)); w.r35 = tf_x(tf_p0(part));
    if (p != ls) { t_tf_c.v = w; t_tf_armed = 1; return; }
    *c = w;
}

TF_I void tf_tris(uint8_t* ls, int rz, tt_carry* c, u128 verts, u128 p1, u128 p0, u128 back, u128 tab2, u128 tab1, u128 want, u128 swap, u128 src, u128 r20, u128 pw) {
    if (__builtin_expect(g_tf_on < 0, 0)) tf_init();
    const uint32_t cnt = c->r6._u32[0];
    if (!g_tf_on || !rz || cnt < 12u || cnt > 0x100000u || cnt % 6u) return;
    uint32_t n = cnt / 6u - 1, a = c->r4._u32[0], o = c->r3._u32[0];
    const uint32_t t1 = tab1._u32[0] & 0x3FFF0u, t2 = tab2._u32[0] & 0x3FFF0u, wn = want._u32[0];
    const uint32x4_t sh = vshlq_n_u32(tf_u(c->r10), 4);
    if (!tf_is(p1, 0x04050607u) || !tf_is(p0, 0x00010203u) || !tf_is(pw, 0x0C0D0E0Fu) || !tf_is(r20, 0x03030303u) || !tf_is(back, 0xFFFFFFFAu) || !tf_is(want, wn) ||
        swap._u32[0] != 0x04050607u || swap._u32[1] != 0x00010203u || t1 > 0x3FF80u || t2 > 0x3FF80u || (o & 1u) ||
        !tf_is(c->r29, (a & 0xFFu) * 0x01010101u) || !tf_eq(c->r28, sh) || !tf_eq(c->r44, vextq_u32(sh, sh, 1)) || !tf_eq(c->r35, vextq_u32(sh, sh, 2))) return;
    uint8_t sp[16];
    for (int j = 0; j < 16; j++) { const uint8_t s = src._u8[j]; if (s > 16 && !(s >= 0x80 && s <= 0xB0)) return; sp[j] = s; }
    { uint8x16_t t = vdupq_n_u8(0); for (int j = 0; j < 128; j += 16) t = vmaxq_u8(t, vmaxq_u8(vld1q_u8(ls + t1 + j), vld1q_u8(ls + t2 + j))); if (vmaxvq_u8(t) > 31) return; }
    { const uint32x4_t t = TF_TOP(tf_u(c->r36)); if (vgetq_lane_u32(t, 0) >= 0xFF000000u || vgetq_lane_u32(t, 1) >= 0xFF000000u) return; }
    uint8_t* p = ls;
    if (__builtin_expect(g_tf_chk, 0)) { if (!(p = tf_arm(ls))) return; n++; }
    const uint8x16_t SP = vld1q_u8(sp); const uint32x4_t WN = vdupq_n_u32(__builtin_bswap32(wn)), VB = vdupq_n_u32(verts._u32[0]), AM = vdupq_n_u32(0x3FFF0u);
    uint32x4_t q0 = tf_rev(tf_u(c->r31)), q1 = tf_rev(tf_u(c->r30)), i0 = tf_u(c->r9), i1 = tf_u(c->r10), pend = tf_rev(tf_u(c->r11)), fl = tf_rev(tf_u(c->r43));
    float32x4_t w = tf_f(c->r36);
    uint32_t i = 0;
    const uint32_t o0 = o;
    for (; i < n; i++) {
        const uint64x2_t va = vreinterpretq_u64_u32(vandq_u32(vaddq_u32(vshlq_n_u32(i1, 4), VB), AM));
        const uint64_t v01 = vgetq_lane_u64(va, 0); const uint32_t v2 = (uint32_t)vgetq_lane_u64(va, 1);
        uint32x4_t b0, b1, b2; memcpy(&b0, p + (uint32_t)v01, 16); memcpy(&b1, p + (v01 >> 32), 16); memcpy(&b2, p + v2, 16);
        const uint32x4_t f0 = tf_rev(b0), f1 = tf_rev(b1), f2 = tf_rev(b2);
        const uint32x2_t top = vget_low_u32(TF_TOP(vorrq_u32(vorrq_u32(f0, f1), f2)));       /* the or of the magnitudes: at most twice the largest exponent field's reach */
        if (__builtin_expect(vget_lane_u32(vpmax_u32(top, top), 0) >= TF_LIM, 0)) {
            const uint32x4_t m = TF_TOP(vmaxq_u32(vmaxq_u32(vbicq_u32(f0, vdupq_n_u32(0x80000000u)), vbicq_u32(f1, vdupq_n_u32(0x80000000u))), vbicq_u32(f2, vdupq_n_u32(0x80000000u))));
            if (vgetq_lane_u32(m, 0) >= TF_LIM || vgetq_lane_u32(m, 1) >= TF_LIM) break; }
        const uint32_t row = (o & 15u) << 3;
        const uint32x4_t keep = vandq_u32(vdupq_laneq_u32(vcgtq_f32(w, vrev64q_f32(w)), 0), vdupq_laneq_u32(vceqq_u32(fl, WN), 3));
        const uint32x4_t ix = tf_rev(i0), m = tf_tb(ix, pend, vreinterpretq_u8_u32(tf_ld(p, t1 + row))), ov = tf_tb(ix, m, vreinterpretq_u8_u32(tf_ld(p, t2 + row)));
        i0 = i1; i1 = tf_tb(q0, q1, vaddq_u8(SP, vdupq_n_u8((uint8_t)(a & 15u))));
        a += 6; q0 = tf_ld(p, a); q1 = tf_ld(p, a + 0x10);
        tf_st(p, o, m);
        pend = vbslq_u32(keep, ov, m); o += vgetq_lane_u32(keep, 0) & 6u;
        fl = vandq_u32(vandq_u32(b0, b1), b2);
        w = vmulq_f32(vsubq_f32(vreinterpretq_f32_u32(f1), vreinterpretq_f32_u32(f0)), vrev64q_f32(vsubq_f32(vreinterpretq_f32_u32(f2), vreinterpretq_f32_u32(f0))));
    }
    if (__builtin_expect(i != n, 0)) __atomic_add_fetch(&g_tf_left, 1, __ATOMIC_RELAXED);
    tt_carry r = *c;
    const uint32x4_t s1 = vshlq_n_u32(i1, 4);
    tf_add(&r.r3, o - o0); tf_add(&r.r4, 6 * i); tf_add(&r.r6, 0u - 6 * i);
    r.r9 = tf_x(i0); r.r10 = tf_x(i1); r.r11 = tf_x(tf_rev(pend)); r.r28 = tf_x(s1); r.r44 = tf_x(vextq_u32(s1, s1, 1)); r.r35 = tf_x(vextq_u32(s1, s1, 2));
    r.r29 = tf_x(vdupq_n_u32((a & 0xFFu) * 0x01010101u)); r.r31 = tf_x(tf_rev(q0)); r.r30 = tf_x(tf_rev(q1)); r.r36 = tf_x(tf_p0(w)); r.r43 = tf_x(tf_rev(fl));
    if (p != ls) { if (i == n) { r.r36._u32[2] = r.r36._u32[3] = 0; t_tf_c.t = r; t_tf_armed = 1; } return; }
    *c = r;
}
#endif
'''
COND = '#if defined(__aarch64__) || defined(TRIM_FAST_TEST)\n'
CALL = {'5908': COND + r'''    { tv_carry tf_c = { r5, r6, r8, r9, r10, r11, r26, r27, r28, r30, r31, r32, r33, r35 };
      tf_verts(ls, rz109_rz, &tf_c, r3, r4, r7, r12, r13, r14, r15, r16, r17, r18, r19, r20, r21, r22, r23, r29);
      r5 = tf_c.r5; r6 = tf_c.r6; r8 = tf_c.r8; r9 = tf_c.r9; r10 = tf_c.r10; r11 = tf_c.r11; r26 = tf_c.r26; r27 = tf_c.r27; r28 = tf_c.r28;
      r30 = tf_c.r30; r31 = tf_c.r31; r32 = tf_c.r32; r33 = tf_c.r33; r35 = tf_c.r35; }
#endif''', '5BB8': COND + r'''    { tt_carry tf_c = { r3, r4, r6, r9, r10, r11, r28, r29, r30, r31, r35, r36, r43, r44 };
      tf_tris(ls, rz109_rz, &tf_c, r5, r12, r13, r14, r15, r16, r17, r18, r19, r20, r21);
      r3 = tf_c.r3; r4 = tf_c.r4; r6 = tf_c.r6; r9 = tf_c.r9; r10 = tf_c.r10; r11 = tf_c.r11; r28 = tf_c.r28; r29 = tf_c.r29; r30 = tf_c.r30;
      r31 = tf_c.r31; r35 = tf_c.r35; r36 = tf_c.r36; r43 = tf_c.r43; r44 = tf_c.r44; }
#endif'''}
CMP = {'5908': COND + '    TF_CMP_V();\n#endif', '5BB8': COND + '    TF_CMP_T();\n#endif'}
KNOWN = {'bad3c06800812e74': '5908', '365e18fc5a0c4e68': '5BB8'}

def loops(lines):
    """one-block loops of the promoted copy (its registers are locals): label line, goto line, hash of the text without the label"""
    for i, l in enumerate(lines):
        m = re.match(r'^loc_(\w+):\s*$', l)
        if not m: continue
        for j in range(i + 1, min(i + 260, len(lines))):
            s = lines[j].strip()
            if 'goto loc_%s;' % m.group(1) in s:
                body = [x.strip() for x in lines[i + 1:j]]
                if 'r2 = spu_rotqbii(r8, 0);' in body and 'r36 = spu_gbb(r39);' in body or 'r3 = spu_mpya(r32, r14, r3);' in body and 'r41 = spu_ceq(r38, r17);' in body:
                    yield i, j, hashlib.sha1('\n'.join(body + [s.replace(m.group(1), 'L')]).encode()).hexdigest()[:16], m.group(1)
                break
            if re.match(r'^(loc_\w+:|\})\s*$', lines[j]): break

def main():
    src = open(sys.argv[1], encoding='latin1', newline='').read()
    nl = '\r\n' if '\r\n' in src else '\n'; lines = src.replace('\r\n', '\n').split('\n')
    if '--hash' in sys.argv:
        for i, j, h, L in loops(lines): print(L, h, j - i)
        return
    if 'trim_fast' in src: print('already applied'); return
    at = [(i, j, KNOWN[h]) for i, j, h, L in loops(lines) if h in KNOWN]
    if not at: print('no known loop'); return
    pre = {i: k for i, _, k in at}; post = {j: k for _, j, k in at}; out = []
    for i, l in enumerate(lines):
        if i in pre: out.append(CALL[pre[i]])
        out.append(l)
        if i in post: out.append(CMP[post[i]])
        if l.strip() == '#include "spu_helpers.h"': out.extend(HEAD.split('\n'))
    open(sys.argv[1], 'w', encoding='latin1', newline='').write(nl.join('\n'.join(out).split('\n')))
    print('ok: %d loops' % len(at))
main()
