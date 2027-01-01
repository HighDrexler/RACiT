#!/usr/bin/env python3
"""Native versions of four small loops of the animation job (QfB d477fb4f8559 0x4088 / 0x4140 / 0x4280 / 0x4328, ToD 00b730f78d78).
From the Windows trees (2026-12-21); Android, 2026-12-28: + 0x4280, and the check mode costs no thread-local read when it is off.

They move or blend one 16-bit value at a time, and as lifted quadword code each value costs a load, a rotate, an insert mask, a
shuffle and a store. The native loop does every pass but the last on the same addresses in the same order; the lifted loop then
does the last pass, so every register it leaves is set by the original code. A loop is found by its exact text (label removed).
ANIM_FAST=0: off. ANIM_FAST_CHECK=<n>: every n-th call also runs on a copy of the local store, compared with the lifted loop.

usage: anim_fast_apply.py <spu_recomp.c, changed in place>   (after rz109_apply.py)"""
import hashlib, re, sys

HEAD = r'''
/* ---- anim_fast (tools/anim_fast_apply.py) ---- */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int g_af_on = -1, g_af_chk; static unsigned g_af_calls, g_af_bad, g_af_cmp;
static SPU_THREAD_LOCAL uint8_t* t_af_ls; static SPU_THREAD_LOCAL int t_af_armed;
static __attribute__((noinline, cold)) void af_init(void) {
    const char* e = getenv("ANIM_FAST"); const char* c = getenv("ANIM_FAST_CHECK");
    g_af_chk = c ? atoi(c) : 0; g_af_on = !(e && e[0] == '0');
}
/* check mode: run on a copy and leave the real work to the lifted loop */
static __attribute__((noinline, cold)) uint8_t* af_arm(const uint8_t* ls) {
    if (__atomic_add_fetch(&g_af_calls, 1, __ATOMIC_RELAXED) % (unsigned)g_af_chk) return NULL;
    if (!t_af_ls && !(t_af_ls = (uint8_t*)malloc(0x40000))) return NULL;
    memcpy(t_af_ls, ls, 0x40000); t_af_armed = 1; return t_af_ls;
}
static __attribute__((noinline, cold)) void af_cmp(const uint8_t* ls, int id) {
    t_af_armed = 0;
    unsigned n = __atomic_add_fetch(&g_af_cmp, 1, __ATOMIC_RELAXED);
    if (memcmp(ls, t_af_ls, 0x40000)) { unsigned b = __atomic_add_fetch(&g_af_bad, 1, __ATOMIC_RELAXED);
        if (b <= 20) { int i = 0; while (ls[i] == t_af_ls[i]) i++; fprintf(stderr, "[anim-fast] DIFF loop %d at LS 0x%05X\n", id, i); } }
    if (!(n & (n - 1)) || !(n & 0x3FFF)) fprintf(stderr, "[anim-fast] compared %u diff %u (loop %d)\n", n, g_af_bad, id);
}
#define AF_CMP(id) do { if (__builtin_expect(g_af_chk, 0) && t_af_armed) af_cmp(ls, (id)); } while (0)
#define AF_HW(p, a) (*(uint16_t __attribute__((may_alias))*)((p) + ((a) & 0x3FFFEu)))
#define AF_ADV(r, d, n) do { for (int i_ = 0; i_ < 4; i_++) (r)->_u32[i_] += (d) * (uint32_t)(n); } while (0)
/* passes to do natively, 0 = leave it all to the lifted loop */
static inline uint32_t af_n(uint32_t from, uint32_t to) { const uint32_t n = to - from; return n - 2u < 0x10000u ? n - 1u : 0; }

/* loop 1 (0x4140) halves = 4: src halfwords 0 2 4 6 -> dst + 2 6 10 14; loop 2 (0x4088): 0 2 4 and a constant */
static inline __attribute__((always_inline)) void af_copy(uint8_t* ls, u128* dst, u128* src, u128* cnt, u128 end, u128 stride, int halves, u128 k) {
    if (__builtin_expect(g_af_on < 0, 0)) af_init();
    uint32_t n = af_n(cnt->_u32[0], end._u32[0]), d = dst->_u32[0], s = src->_u32[0];
    const uint32_t st = stride._u32[0], ss = halves == 4 ? 8 : 6;
    if (!g_af_on || !n || ((d | s | st) & 1)) return;
    uint8_t* p = ls;
    if (__builtin_expect(g_af_chk, 0)) { if (!(p = af_arm(ls))) return; n++; }
    const uint16_t kv = __builtin_bswap16((uint16_t)k._u32[0]);
    for (uint32_t i = 0; i < n; i++, d += st, s += ss) {
        /* the lifted code reads the target's quadword (dst & ~15), not the halfword: the insert position is (dst + 2) & 15 in the
         * quadword of dst + 2, so every store below is exactly the halfword at that address */
        AF_HW(p, d + 2) = AF_HW(p, s); AF_HW(p, d + 6) = AF_HW(p, s + 2); AF_HW(p, d + 10) = AF_HW(p, s + 4);
        AF_HW(p, d + 14) = halves == 4 ? AF_HW(p, s + 6) : kv;
        SPU_LOOP_BARRIER();
    }
    if (p != ls) return;
    for (int i = 0; i < 4; i++) dst->_u32[i] += stride._u32[i] * n;
    AF_ADV(src, ss, n); AF_ADV(cnt, 1, n);
}
/* loop 3 (0x4328): out[idx[i]] = h[i] + 4a[i] + trunc(4 (b[i] - a[i]) t), 16-bit; a, b signed bytes */
static inline __attribute__((always_inline)) void af_blend(uint8_t* ls, u128* ir, u128 end, u128 a, u128 b, u128 h, u128 idx, u128 mask, u128 out, u128 t) {
    if (__builtin_expect(g_af_on < 0, 0)) af_init();
    uint32_t n = af_n(ir->_u32[0], end._u32[0]), i = ir->_u32[0];
    float tf; memcpy(&tf, &t._u32[0], 4);
    if (!g_af_on || !n || ((h._u32[0] | idx._u32[0]) & 1) || mask._u32[0] > 0xFFFFu || (t._u32[0] & 0x7FFFFFFFu) > 0x42800000u) return;
    uint8_t* p = ls;
    if (__builtin_expect(g_af_chk, 0)) { if (!(p = af_arm(ls))) return; n++; }
    const double td = tf; const uint32_t A = a._u32[0], B = b._u32[0], H = h._u32[0], X = idx._u32[0], O = out._u32[0], M = mask._u32[0];
    for (uint32_t e = i + n; i != e; i++) {
        const uint32_t hv = __builtin_bswap16(AF_HW(p, 2 * i + H));
        const int32_t va = (int16_t)(hv + 4u * (uint32_t)(int32_t)(int8_t)p[(i + A) & 0x3FFFFu]);
        const int32_t vb = (int16_t)(hv + 4u * (uint32_t)(int32_t)(int8_t)p[(i + B) & 0x3FFFFu]);
        const int32_t v = va + (int32_t)((double)(vb - va) * td);     /* exact product (17 x 24 bits), truncated like fm + cflts */
        AF_HW(p, O + (__builtin_bswap16(AF_HW(p, 2 * i + X)) & M)) = __builtin_bswap16((uint16_t)v);
        SPU_LOOP_BARRIER();
    }
    if (p != ls) return;
    AF_ADV(ir, 1, n);
}
/* loop 4 (0x4280): out[idx[i]] = a[i] + trunc((b[i] - a[i]) t), signed halfwords; ir = byte offset (+2 a pass), cnt = the count */
static inline __attribute__((always_inline)) void af_blend16(uint8_t* ls, u128* ir, u128* cnt, u128 end, u128 a, u128 b, u128 idx, u128 mask, u128 out, u128 t) {
    if (__builtin_expect(g_af_on < 0, 0)) af_init();
    uint32_t n = af_n(cnt->_u32[0], end._u32[0]), i = ir->_u32[0];
    float tf; memcpy(&tf, &t._u32[0], 4);
    if (!g_af_on || !n || ((i | a._u32[0] | b._u32[0] | idx._u32[0]) & 1) || mask._u32[0] > 0xFFFFu || (t._u32[0] & 0x7FFFFFFFu) > 0x42800000u) return;
    uint8_t* p = ls;
    if (__builtin_expect(g_af_chk, 0)) { if (!(p = af_arm(ls))) return; n++; }
    const double td = tf; const uint32_t A = a._u32[0], B = b._u32[0], X = idx._u32[0], O = out._u32[0], M = mask._u32[0];
    for (uint32_t k = 0; k < n; k++, i += 2) {
        const int32_t va = (int16_t)__builtin_bswap16(AF_HW(p, i + A)), vb = (int16_t)__builtin_bswap16(AF_HW(p, i + B));
        const int32_t v = va + (int32_t)((double)(vb - va) * td);
        AF_HW(p, O + (__builtin_bswap16(AF_HW(p, i + X)) & M)) = __builtin_bswap16((uint16_t)v);
        SPU_LOOP_BARRIER();
    }
    if (p != ls) return;
    AF_ADV(ir, 2, n); AF_ADV(cnt, 1, n);
}
'''
CALL = {
    '4140': '    af_copy(ls, &r16, &r17, &r18, r19, r20, 4, r19);',
    '4088': '    af_copy(ls, &r14, &r15, &r16, r17, r18, 3, r19);',
    '4328': '    af_blend(ls, &r10, r8, r15, r14, r13, r7, r16, r12, r9);',
    '4280': '    af_blend16(ls, &r10, &r12, r7, r15, r14, r13, r16, r11, r8);',
}
ID = {'4140': 1, '4088': 2, '4328': 3, '4280': 4}
KNOWN = {'20ef6697f9159161': '4140', '9951602d6ddd460f': '4088', 'b7fb7762515dc4d4': '4328', '356c8b700dd72d71': '4280'}

def loops(lines):
    """promoted one-block loops: (label line, goto line, hash of the text between)"""
    for i, l in enumerate(lines):
        m = re.match(r'^loc_(\w+):\s*$', l)
        if not m: continue
        for j in range(i + 1, min(i + 80, len(lines))):
            s = lines[j].strip()
            if 'goto loc_%s;' % m.group(1) in s:
                yield i, j, hashlib.sha1('\n'.join(x.strip() for x in lines[i + 1:j] + [s.replace(m.group(1), 'L')]).encode()).hexdigest()[:16], m.group(1)
                break
            if not re.match(r'^(r\d+ = spu_\w+\(.*\);|spu_ls_wr\(.*\);)$', s): break

def main():
    src = open(sys.argv[1], encoding='latin1', newline='').read()
    if '--hash' in sys.argv:
        for i, j, h, L in loops(src.replace('\r\n', '\n').split('\n')):
            if L.lstrip('0') in CALL or h in KNOWN: print(L, h)
        return
    if 'anim_fast' in src: print('already applied'); return
    nl = '\r\n' if '\r\n' in src else '\n'; lines = src.replace('\r\n', '\n').split('\n')
    pre, post, n = {}, {}, 0
    for i, j, h, L in loops(lines):
        if h in KNOWN: k = KNOWN[h]; pre[i] = CALL[k]; post[j] = '    AF_CMP(%d);' % ID[k]; n += 1; print('loop', L, '=', k)
    if not n: print('no known loop'); return
    out = []
    for i, l in enumerate(lines):
        if i in pre: out.append(pre[i])
        out.append(l)
        if i in post: out.append(post[i])
        if l.strip() == '#include "spu_helpers.h"': out.extend(HEAD.split('\n'))
    open(sys.argv[1], 'w', encoding='latin1', newline='').write(nl.join(out)); print('ok:', n, 'loops')

if __name__ == '__main__': main()
