#!/usr/bin/env python3
"""Native version of the bone loop the main thread waits for most (QfB c3d55ec10679 0x5AE8, ToD 7a2e3b70792b: the same loop), Android,
2026-12-28. A pass: bone matrix x parent matrix, the bone's bounding sphere through it, the sphere stored, the box of all spheres
kept as a minimum and a maximum; a bone with a zero row or a zero mask counts for neither. Lifted, every splat is a table lookup and
every float result is checked for the range the PS3's numbers have and the host's do not.

The native loop does every pass but the last with the same float operations in the same order, in the same rounding mode (toward
zero, denormals flushed: RZ109_KEEP is above it), so its results are the lifted ones bit for bit. Range: with every input under
2^30 no result can leave the normal range, so the inputs are tested, not the 26 results; a pass with a larger one, or a NaN
pattern, is left to the lifted loop with all that follow. The lifted loop does the last pass, so every register it leaves is set by
the original code. Found by its exact text (label removed). BONE_FAST=0: off. BONE_FAST_CHECK=<n>: every n-th call also runs on a
copy of the local store and is compared with the lifted loop (local store and the registers the passes carry).

usage: bone_fast_apply.py <spu_recomp.c, changed in place>   (after rz109_apply.py)"""
import hashlib, re, sys

HEAD = r'''
/* ---- bone_fast (tools/bone_fast_apply.py) ---- */
#if defined(__aarch64__)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arm_neon.h>
typedef struct { u128 r20, r21, r22, r23, r24, r25, r31; } bf_carry;
static int g_bf_on = -1, g_bf_chk; static unsigned g_bf_calls, g_bf_bad, g_bf_cmp, g_bf_left;
static SPU_THREAD_LOCAL uint8_t* t_bf_ls; static SPU_THREAD_LOCAL int t_bf_armed; static SPU_THREAD_LOCAL bf_carry t_bf_c;
static __attribute__((noinline, cold)) void bf_init(void) {
    const char* e = getenv("BONE_FAST"); const char* c = getenv("BONE_FAST_CHECK");
    g_bf_chk = c ? atoi(c) : 0; g_bf_on = !(e && e[0] == '0');
}
static __attribute__((noinline, cold)) uint8_t* bf_arm(const uint8_t* ls) {
    if (__atomic_add_fetch(&g_bf_calls, 1, __ATOMIC_RELAXED) % (unsigned)g_bf_chk) return NULL;
    if (!t_bf_ls && !(t_bf_ls = (uint8_t*)malloc(0x40000))) return NULL;
    memcpy(t_bf_ls, ls, 0x40000); return t_bf_ls;
}
static __attribute__((noinline, cold)) void bf_cmp(const uint8_t* ls, bf_carry c) {
    t_bf_armed = 0;
    const unsigned n = __atomic_add_fetch(&g_bf_cmp, 1, __ATOMIC_RELAXED);
    if (memcmp(ls, t_bf_ls, 0x40000) || memcmp(&c, &t_bf_c, sizeof c)) { const unsigned b = __atomic_add_fetch(&g_bf_bad, 1, __ATOMIC_RELAXED);
        if (b <= 20) { int i = 0; while (i < 0x40000 && ls[i] == t_bf_ls[i]) i++; fprintf(stderr, "[bone-fast] DIFF at LS 0x%05X\n", i); } }
    if (!(n & (n - 1)) || !(n & 0x3FFF)) fprintf(stderr, "[bone-fast] compared %u diff %u (%u calls left to the lifted loop)\n", n, g_bf_bad, g_bf_left);
}
#define BF_CMP() do { if (__builtin_expect(g_bf_chk, 0) && t_bf_armed) bf_cmp(ls, (bf_carry){ r20, r21, r22, r23, r24, r25, r31 }); } while (0)
static inline __attribute__((always_inline)) uint32x4_t bf_u(u128 a) { uint32x4_t r; memcpy(&r, &a, 16); return r; }
static inline __attribute__((always_inline)) float32x4_t bf_f(u128 a) { return vreinterpretq_f32_u32(bf_u(a)); }
static inline __attribute__((always_inline)) u128 bf_x(float32x4_t a) { u128 r; memcpy(&r, &a, 16); return r; }
/* a shuffle that moves whole words: no value outside the tested range, and a zero's sign cannot end up inside a number */
static inline int bf_words(u128 a) { for (int i = 0; i < 4; i++) { const uint32_t d = a._u32[i] - 0x00010203u; if (d % 0x04040404u || d / 0x04040404u > 7u) return 0; } return 1; }
static inline int bf_is(u128 a, uint32_t v) { return a._u32[0] == v && a._u32[1] == v && a._u32[2] == v && a._u32[3] == v; }
/* bone row x parent matrix: ((x X + z Z)) + ((y Y + w W)), the lifted order */
#define BF_ROW(q) vaddq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(X, (q), 0), Z, (q), 2), vfmaq_laneq_f32(vmulq_laneq_f32(Y, (q), 1), W, (q), 3))
#define BF_P0(v) ({ const uint32x4_t t_ = vreinterpretq_u32_f32(v); vbicq_u32(t_, vceqzq_u32(vshlq_n_u32(t_, 1))); })   /* -0 -> +0 */
static inline __attribute__((always_inline)) void bf_bones(uint8_t* ls, int rz, bf_carry* c, u128 end, u128 base, u128 px, u128 py, u128 pz, u128 pw,
        u128 spl, u128 spl2, u128 cx, u128 cy, u128 cz, u128 mask, u128 scale, u128 one, u128 pat_s, u128 pat_r) {
    if (__builtin_expect(g_bf_on < 0, 0)) bf_init();
    const uint32_t passes = end._u32[0] - c->r31._u32[0];
    uint32_t n = passes - 2u < 0x10000u ? passes - 1u : 0;
    if (!g_bf_on || !rz || !n) return;
    /* the lookups the loop spells as shuffles are splats of words 0 1 2, as the job's constants have it */
    if (!bf_is(spl, 0x00010203u) || !bf_is(spl2, 0x00010203u) || !bf_is(cx, 0x00010203u) || !bf_is(cy, 0x04050607u) || !bf_is(cz, 0x08090A0Bu) ||
        !bf_words(pat_s) || !bf_words(pat_r)) return;
    const uint32x4_t lim = vdupq_n_u32(0x9D000000u);      /* 2^30, sign shifted out */
    const float32x4_t X = bf_f(px), Y = bf_f(py), Z = bf_f(pz), W = bf_f(pw);
    float32x4_t mx = bf_f(c->r23), mn = bf_f(c->r24);
    { const uint32x4_t a = vmaxq_u32(vmaxq_u32(vshlq_n_u32(bf_u(px), 1), vshlq_n_u32(bf_u(py), 1)), vmaxq_u32(vshlq_n_u32(bf_u(pz), 1), vshlq_n_u32(bf_u(pw), 1)));
      const uint32x4_t b = vmaxq_u32(vshlq_n_u32(bf_u(scale), 1), vshlq_n_u32(bf_u(one), 1));
      const uint32x4_t r23 = vshlq_n_u32(bf_u(c->r23), 1), r24 = vshlq_n_u32(bf_u(c->r24), 1);
      /* the box so far: normal numbers (it starts at -+999999), under 2^100 */
      if (vmaxvq_u32(vcgeq_u32(vmaxq_u32(a, b), lim)) || vmaxvq_u32(vmaxq_u32(r23, r24)) >= 0xE3000000u || vminvq_u32(vminq_u32(r23, r24)) < 0x01000000u) return; }
    uint8_t* p = ls;
    if (__builtin_expect(g_bf_chk, 0)) { if (!(p = bf_arm(ls))) return; n++; }
    uint32_t m = c->r25._u32[0] + base._u32[0], s = c->r22._u32[0], k = c->r20._u32[0], o = c->r21._u32[0], i = 0;
    const uint32_t o0 = o;
    const uint32x4_t mk = bf_u(mask);
    for (; i < n; i++, m += 64, s += 16, k += 8) {
        const u128 a0 = spu_ls_rd(p, m), a1 = spu_ls_rd(p, m + 0x10), a2 = spu_ls_rd(p, m + 0x20), a3 = spu_ls_rd(p, m + 0x30), v = spu_ls_rd(p, s);
        const float32x4_t q0 = bf_f(a0), q1 = bf_f(a1), q2 = bf_f(a2), q3 = bf_f(a3), b = bf_f(v);
        const uint32x4_t top = vmaxq_u32(vmaxq_u32(vmaxq_u32(vshlq_n_u32(bf_u(a0), 1), vshlq_n_u32(bf_u(a1), 1)), vmaxq_u32(vshlq_n_u32(bf_u(a2), 1), vshlq_n_u32(bf_u(a3), 1))), vshlq_n_u32(bf_u(v), 1));
        if (__builtin_expect(vmaxvq_u32(top) >= 0x9D000000u, 0)) break;
        const float32x4_t R0 = BF_ROW(q0), R1 = BF_ROW(q1), R2 = BF_ROW(q2), R3 = BF_ROW(q3);
        const u128 kq = { ._u32 = { k, 0, 0, 0 } };
        const uint32x4_t kv = vandq_u32(bf_u(spu_rotqby(spu_ls_rd(p, k), kq)), mk);
        const uint32x4_t z = vpmaxq_u32(vpmaxq_u32(vshlq_n_u32(vreinterpretq_u32_f32(R0), 1), vshlq_n_u32(vreinterpretq_u32_f32(R1), 1)),
                                        vpmaxq_u32(vshlq_n_u32(vreinterpretq_u32_f32(R2), 1), kv));
        const int ok = vminvq_u32(z) != 0;
        const float32x4_t t = vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(R0, b, 0), R1, b, 1), R2, b, 2);
        const u128 tr = spu_shufb_ab(bf_x(R3), scale, pat_r), sv = spu_shufb_ab(one, v, pat_s);
        const uint32x4_t cu = BF_P0(vfmaq_f32(t, bf_f(tr), bf_f(sv)));
        const float32x4_t ce = vreinterpretq_f32_u32(cu), rad = vdupq_laneq_f32(ce, 3);
        u128 cs; memcpy(&cs, &cu, 16);
        spu_ls_wr(p, o, cs);
        if (ok) {
            const float32x4_t hi = vreinterpretq_f32_u32(BF_P0(vaddq_f32(ce, rad))), lo = vreinterpretq_f32_u32(BF_P0(vsubq_f32(ce, rad)));
            mx = vbslq_f32(vcgtq_f32(mx, hi), mx, hi); mn = vbslq_f32(vcgtq_f32(mn, lo), lo, mn);
            o += 16;
        }
    }
    if (__builtin_expect(i != n, 0)) __atomic_add_fetch(&g_bf_left, 1, __ATOMIC_RELAXED);
    bf_carry w = *c;
    for (int j = 0; j < 4; j++) { w.r20._u32[j] += 8 * i; w.r21._u32[j] += o - o0; w.r22._u32[j] += 16 * i; w.r25._u32[j] += 64 * i; w.r31._u32[j] += i; }
    w.r23 = bf_x(mx); w.r24 = bf_x(mn);
    if (p != ls) { if (i == n) { t_bf_c = w; t_bf_armed = 1; } return; }
    *c = w;
}
#endif
'''
CALL = r'''#if defined(__aarch64__)
    { bf_carry bf_c = { r20, r21, r22, r23, r24, r25, r31 };
      bf_bones(ls, rz109_rz, &bf_c, r32, r33, r28, r27, r26, r29, r19, r30, r36, r35, r34, r37, r38, r42, r56, r57);
      r20 = bf_c.r20; r21 = bf_c.r21; r22 = bf_c.r22; r23 = bf_c.r23; r24 = bf_c.r24; r25 = bf_c.r25; r31 = bf_c.r31; }
#endif'''
CMP = '#if defined(__aarch64__)\n    BF_CMP();\n#endif'
KNOWN = set('''7e1d572e8f725f42'''.split())

def loops(lines):
    """one-block loops of the promoted copy (its registers are locals): label line, goto line, hash of the text without the label"""
    for i, l in enumerate(lines):
        m = re.match(r'^loc_(\w+):\s*$', l)
        if not m: continue
        for j in range(i + 1, min(i + 260, len(lines))):
            s = lines[j].strip()
            if 'goto loc_%s;' % m.group(1) in s:
                body = [x.strip() for x in lines[i + 1:j]]
                if 'r14 = spu_fma(r6, r9, r17);' in body and 'r17 = spu_a(r25, r33);' in body:
                    yield i, j, hashlib.sha1('\n'.join(body + [s.replace(m.group(1), 'L')]).encode()).hexdigest()[:16], m.group(1)
                break
            if re.match(r'^(loc_\w+:|\})\s*$', lines[j]): break

def main():
    src = open(sys.argv[1], encoding='latin1', newline='').read()
    nl = '\r\n' if '\r\n' in src else '\n'; lines = src.replace('\r\n', '\n').split('\n')
    if '--hash' in sys.argv:
        for i, j, h, L in loops(lines): print(L, h, j - i)
        return
    if 'bone_fast' in src: print('already applied'); return
    at = [(i, j) for i, j, h, L in loops(lines) if h in KNOWN]
    if not at: print('no known loop'); return
    pre = {i for i, _ in at}; post = {j for _, j in at}; out = []
    for i, l in enumerate(lines):
        if i in pre: out.append(CALL)
        out.append(l)
        if i in post: out.append(CMP)
        if l.strip() == '#include "spu_helpers.h"': out.extend(HEAD.split('\n'))
    open(sys.argv[1], 'w', encoding='latin1', newline='').write(nl.join('\n'.join(out).split('\n')))
    print('ok: %d loops' % len(at))
main()
