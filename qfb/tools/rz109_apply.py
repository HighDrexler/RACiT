#!/usr/bin/env python3
"""rz109: generalizza il bracket RZ di wid102 a QUALUNQUE modulo job SPU lifted (spu_recomp.c).

Per ogni funzione (variante piana e `_p`) cerca i cicli (label `loc_X:` + salto all'indietro `goto loc_X;`), tiene quelli
"puri di calcolo" con abbastanza operazioni float e li racchiude in RZ109_ENTER / RZ109_LEAVE:
 - ENTER imposta MXCSR = RZ|DAZ|FTZ (0xFFC0) e g_spu_rz = 1 (solo se non gia' attivo); LEAVE ripristina.
 - il TU va compilato con -DSPU_RZ_FP_TLS (spu_helpers.h): fa/fs/fm/fma/fms/fnms diventano le operazioni float dell'host
   (bit-esatte: RZ+DAZ+FTZ = troncamento SPU con denormali azzerati; esp.255/overflow -> percorso esatto, -0 -> +0).
Ciclo ammesso solo se: ogni istruzione e' un'assegnazione `rN = spu_xxx(...)` (nessun DP: dfa/dfm/dfma/frds/fesd/dfc*..),
 spu_ls_wr/spu_ls_rd, SPU_LOOP_BARRIER, `if (cond) [{ SPU_LOOP_BARRIER(); ] goto L; [}]` con L dentro il ciclo; niente
 return, chiamate, spu_wrch/rdch, SPU_TAIL*, goto fuori dal ciclo (salterebbe LEAVE); nessun salto dall'esterno dentro il ciclo.
Soglia: >= MINOPS operazioni float statiche (default 6).
MODO FUNZIONE (default attivo, --no-func lo spegne): una funzione con >= FMINOPS (default 10) op float, senza chiamate
 (spu_link/spu_drain_call), senza DP, senza canali/stop/salti indiretti, viene racchiusa per intero: ENTER dopo il prologo,
 LEAVE davanti a OGNI uscita (SPU_RET, SPU_RET_REG, SPU_TAIL, SPU_TAILP). Ha la precedenza sui cicli della stessa funzione.
RACiT Android 0.3.14 -- anche le funzioni che escono con un salto per trampolino (`ctx->pc = X; g_spu_trampoline_fn = F;
 return;`, diretto o spu_indirect_branch: la funzione seguente gira DOPO il return, fuori dal bracket) e quelle con chiamate
 (`spu_link ... spu_drain_call` su una riga): LEAVE davanti a ogni salto, LEAVE prima della chiamata e RZ109_REENTER dopo (il
 chiamato gira col modo normale). Solo se l'ultima istruzione della funzione e' un'uscita (niente caduta dalla fine col modo RZ).
 Il hot job di 121861c7c1ae (0x4980, 16 op float, ritorno per bi) e altre ~300 funzioni prendevano il percorso esatto.
Toggle a runtime: RZ109=0 (tutto spento), RZ109_SKIP=<id[,id]> (id = parte del nome modulo, es. 62d6c136e85b).
--check: ogni operazione float del TU in modalita' RZ e' confrontata col percorso ESATTO (spu__rz_exact): stampa
 [rz109-chk] DIFF ... e ogni 2^20 op "ops=.. diff=..". (anche a fine processo: contatore globale per modulo, atexit)

--sticky (RACiT Android 0.3.44): see STICKY below; replaces the brackets, no LEAVE.

uso: rz109_apply.py [--check] [--sticky] [--min N] [--survey] <spu_recomp.c in> [out]
  --survey: stampa solo i cicli trovati/scartati (nessun output file)."""
import re, sys, os, collections

DP_RE = re.compile(r'\bspu_(df\w*|frds|fesd|dftsv)\s*\(')
FLOAT_RE = re.compile(r'\bspu_(fa|fs|fm|fma|fms|fnms)\(')
FUNC_START = re.compile(r'^(?:SPU_PN\s+)?void\s+(\w+)\(spu_context\* ctx\)\s*\{\s*$')
LABEL_RE = re.compile(r'^\s*(loc_\w+):\s*$')
GOTO_RE = re.compile(r'goto\s+(loc_\w+)\s*;')
ASSIGN_OK = re.compile(r'^\s*r\d+\s*=\s*spu_\w+\(.*\);\s*$')
STMT_OK = [
    re.compile(r'^\s*spu_ls_wr\(.*\);\s*$'),
    re.compile(r'^\s*SPU_LOOP_BARRIER\(\);\s*$'),
    re.compile(r'^\s*if\s*\(.*\)\s*\{\s*(SPU_LOOP_BARRIER\(\);\s*)?goto\s+loc_\w+;\s*\}\s*$'),
    re.compile(r'^\s*if\s*\(.*\)\s*goto\s+loc_\w+;\s*$'),
    re.compile(r'^\s*goto\s+loc_\w+;\s*$'),
    re.compile(r'^\s*(loc_\w+):\s*$'),
]

HEAD = r'''
/* ---- rz109: bracket RZ attorno ai cicli/funzioni di calcolo (vedi tools/rz109_apply.py). NIENTE -DSPU_RZ_FP_TLS: le operazioni
 * fa/fs/fm/fma/fms/fnms sono ridefinite SOLO dentro le funzioni con bracket; il resto del TU tiene il percorso esatto inline. ---- */
#ifdef SPU_RZ_FP_TLS
#error "rz109: non compilare con SPU_RZ_FP_TLS"
#endif
#if defined(__aarch64__)
#include "../platform/x86_sse_portable.h"   /* arm64: the same _mm_* results; MXCSR 0xFFC0 = FPCR RZ + FZ */
#else
#include <immintrin.h>
#endif
#include <stdlib.h>
#include <string.h>
extern SPU_THREAD_LOCAL int g_spu_rz;
void spu_rz_slow_note(void);
static int g_rz109_on = -1, g_rz109_wide = 0;
static void rz109_init_(void) {
    const char* e_ = getenv("RZ109"); int on = !(e_ && e_[0] == '0');
    const char* w_ = getenv("RZ109_WIDE");
    const char* s_ = getenv("RZ109_SKIP");
    if (on && s_ && s_[0]) { const char* me_ = "__MODID__"; const char* p_ = s_;
        while (*p_) { const char* q_ = p_; while (*q_ && *q_ != ',' && *q_ != ';') q_++;
            size_t n_ = (size_t)(q_ - p_); if (n_ >= 4 && n_ <= 12 && (size_t)n_ <= strlen(me_)) { char t_[16]; memcpy(t_, p_, n_); t_[n_] = 0; if (strstr(me_, t_)) on = 0; }
            p_ = *q_ ? q_ + 1 : q_; } }
    g_rz109_wide = on && !(w_ && w_[0] == '0');
    g_rz109_on = on;
}
/* RACiT Android 0.3.14b: no thread-local state in the brackets. Every bracketed function declares `int rz109_rz` (its float
 * ops test it, a register); ENTER reads the control register itself: already 0xFFC0 (an outer bracket, or a thread that
 * runs in RZ mode throughout) = nothing to switch and nothing to restore, as `g_spu_rz` set used to say. On a dlopen'ed
 * Android library every thread-local access is a TLSDESC resolver call, and the ops re-read g_spu_rz after each cold call. */
#define RZ109_SWITCH_(K) do { const unsigned c_ = _mm_getcsr(); if (c_ != 0xFFC0u) { rz109_csr##K = c_; _mm_setcsr(0xFFC0u); rz109_act##K = 1; } \
                              rz109_rz = 1; } while (0)
#define RZ109_ENTER(K) unsigned rz109_csr##K = 0; int rz109_act##K = 0; \
    do { if (__builtin_expect(g_rz109_on < 0, 0)) rz109_init_(); \
         if (g_rz109_on) RZ109_SWITCH_(K); } while (0)
#define RZ109_LEAVE(K) do { if (rz109_act##K) { _mm_setcsr(rz109_csr##K); rz109_act##K = 0; rz109_rz = 0; } } while (0)
/* RACiT Android 0.3.14: the brackets the wider rules add (functions that leave by a trampoline hop or make calls, and those
 * with 6-9 float ops) enter through ENTERW: RZ109_WIDE=0 turns just those off (a check, not a baseline: their float ops then
 * take the exact path through a call). REENTER = back into RZ after a call made from such a function (LEAVE before it). */
#define RZ109_ENTERW(K) unsigned rz109_csr##K = 0; int rz109_act##K = 0; \
    do { if (__builtin_expect(g_rz109_on < 0, 0)) rz109_init_(); \
         if (g_rz109_wide) RZ109_SWITCH_(K); } while (0)
#define RZ109_REENTER(K) do { if (g_rz109_wide) RZ109_SWITCH_(K); } while (0)
/* percorso esatto originale (inline) e versione RZ: stessi bit (spu_helpers.h SPU_RZ_FP_TLS, copiata qui con prefisso rz109_) */
static inline u128 rz109_o_fa(u128 a, u128 b) { return spu_fa(a, b); }
static inline u128 rz109_o_fs(u128 a, u128 b) { return spu_fs(a, b); }
static inline u128 rz109_o_fm(u128 a, u128 b) { return spu_fm(a, b); }
static inline u128 rz109_o_fma(u128 a, u128 b, u128 c) { return spu_fma(a, b, c); }
static inline u128 rz109_o_fms(u128 a, u128 b, u128 c) { return spu_fms(a, b, c); }
static inline u128 rz109_o_fnms(u128 a, u128 b, u128 c) { return spu_fnms(a, b, c); }
/* percorso esatto chiamato da un thread in RZ: MXCSR di default attorno (l'esatto usa double a round-to-nearest) */
static inline __attribute__((noinline, cold)) u128 rz109_redo(int op, u128 a, u128 b, u128 c) {
    spu_rz_slow_note(); unsigned old = _mm_getcsr(); _mm_setcsr(0x1F80u); u128 r;
    switch (op) { case 0: r = rz109_o_fa(a, b); break; case 1: r = rz109_o_fs(a, b); break; case 2: r = rz109_o_fm(a, b); break;
                  case 3: r = rz109_o_fma(a, b, c); break; case 4: r = rz109_o_fms(a, b, c); break; default: r = rz109_o_fnms(a, b, c); break; }
    _mm_setcsr(old); return r;
}
static inline __attribute__((always_inline)) __m128 rz109_ld(u128 a) { return _mm_loadu_ps((const float*)a._u32); }
#if defined(__aarch64__)
/* RACiT Android 0.3.14: the cold paths take and return NEON vectors. A u128 passed by value travels in two general
 * registers, and with a call on the slow side of every float op the compiler kept the results in x-register pairs on the
 * fast side too: fmov round trips and stack slots around each op. Same functions, same results. preserve_all: the callee
 * saves q8-q31 and x9-x15 itself, so a call on the cold side no longer makes the caller keep its live SPU registers on the
 * stack across the whole function (with a call after every float op the compiler kept most of them in memory). */
static __attribute__((noinline, cold, preserve_all)) uint32x4_t rz109_cold_v(int op, uint32x4_t va, uint32x4_t vb, uint32x4_t vc) {
    u128 a, b, c, r; memcpy(&a, &va, 16); memcpy(&b, &vb, 16); memcpy(&c, &vc, 16);
    switch (op) { case 0: r = rz109_o_fa(a, b); break; case 1: r = rz109_o_fs(a, b); break; case 2: r = rz109_o_fm(a, b); break;
                  case 3: r = rz109_o_fma(a, b, c); break; case 4: r = rz109_o_fms(a, b, c); break; default: r = rz109_o_fnms(a, b, c); break; }
    uint32x4_t v; memcpy(&v, &r, 16); return v;
}
static inline __attribute__((always_inline)) uint32x4_t rz109_v(u128 a) { uint32x4_t v; memcpy(&v, &a, 16); return v; }
static inline __attribute__((always_inline)) u128 rz109_u(uint32x4_t v) { u128 a; memcpy(&a, &v, 16); return a; }
#define rz109_slow(op, a, b, c) rz109_u(rz109_cold_v((op), rz109_v(a), rz109_v(b), rz109_v(c)))
/* the range test as one across-lanes maximum: any |lane| (as an integer) above 0x7F7FFFFE, as the movemask of the
 * signed compare said (|lane| <= 0x7FFFFFFF, so signed and unsigned agree) */
static inline __attribute__((always_inline)) u128 rz109_fin(__m128 rf, int op, u128 a, u128 b, u128 c) {
    uint32x4_t r; memcpy(&r, &rf, 16);
    const uint32x4_t t = vandq_u32(r, vdupq_n_u32(0x7FFFFFFFu));
    if (__builtin_expect(vmaxvq_u32(t) > 0x7F7FFFFEu, 0))
        return rz109_u(spu__rz_fix(op, rz109_v(a), rz109_v(b), rz109_v(c), r));   /* only the out-of-range lanes */
    return rz109_u(vbicq_u32(r, vceqzq_u32(t)));                                    /* -0 -> +0 */
}
#else
#define rz109_slow(op, a, b, c) ((op) == 0 ? rz109_o_fa((a), (b)) : (op) == 1 ? rz109_o_fs((a), (b)) : (op) == 2 ? rz109_o_fm((a), (b)) : \
                                 (op) == 3 ? rz109_o_fma((a), (b), (c)) : (op) == 4 ? rz109_o_fms((a), (b), (c)) : rz109_o_fnms((a), (b), (c)))
static inline __attribute__((always_inline)) u128 rz109_fin(__m128 rf, int op, u128 a, u128 b, u128 c) {
    __m128i r = _mm_castps_si128(rf);
    const __m128i t = _mm_and_si128(r, _mm_set1_epi32(0x7FFFFFFF));
    if (__builtin_expect(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(t, _mm_set1_epi32(0x7F7FFFFE)))) != 0, 0)) {
        u128 h_; _mm_storeu_si128((__m128i*)h_._u32, r);
        return spu__rz_redo_lanes(op, a, b, c, h_);          /* rissa128: only the out-of-range lanes, no MXCSR switch */
    }
    r = _mm_andnot_si128(_mm_cmpeq_epi32(t, _mm_setzero_si128()), r);      /* -0 -> +0 */
    u128 v; _mm_storeu_si128((__m128i*)v._u32, r); return v;
}
#endif
@@BATCH@@
@@CHECK@@
#ifndef RZ109_FIN
#define RZ109_FIN(rf, op, a, b, c) rz109_fin((rf), (op), (a), (b), (c))
#endif
#define RZ109_FA(a, b)      (__builtin_expect(rz109_rz, 1) ? RZ109_FIN(_mm_add_ps(rz109_ld(a), rz109_ld(b)), 0, (a), (b), (b)) : rz109_slow(0, (a), (b), (b)))
#define RZ109_FS(a, b)      (__builtin_expect(rz109_rz, 1) ? RZ109_FIN(_mm_sub_ps(rz109_ld(a), rz109_ld(b)), 1, (a), (b), (b)) : rz109_slow(1, (a), (b), (b)))
#define RZ109_FM(a, b)      (__builtin_expect(rz109_rz, 1) ? RZ109_FIN(_mm_mul_ps(rz109_ld(a), rz109_ld(b)), 2, (a), (b), (b)) : rz109_slow(2, (a), (b), (b)))
#define RZ109_FMA(a, b, c)  (__builtin_expect(rz109_rz, 1) ? RZ109_FIN(_mm_fmadd_ps(rz109_ld(a), rz109_ld(b), rz109_ld(c)), 3, (a), (b), (c)) : rz109_slow(3, (a), (b), (c)))
#define RZ109_FMS(a, b, c)  (__builtin_expect(rz109_rz, 1) ? RZ109_FIN(_mm_fmsub_ps(rz109_ld(a), rz109_ld(b), rz109_ld(c)), 4, (a), (b), (c)) : rz109_slow(4, (a), (b), (c)))
#define RZ109_FNMS(a, b, c) (__builtin_expect(rz109_rz, 1) ? RZ109_FIN(_mm_fnmadd_ps(rz109_ld(a), rz109_ld(b), rz109_ld(c)), 5, (a), (b), (c)) : rz109_slow(5, (a), (b), (c)))
'''

USE_BLOCK = '''#define spu_fa(a, b)      RZ109_FA(a, b)
#define spu_fs(a, b)      RZ109_FS(a, b)
#define spu_fm(a, b)      RZ109_FM(a, b)
#define spu_fma(a, b, c)  RZ109_FMA(a, b, c)
#define spu_fms(a, b, c)  RZ109_FMS(a, b, c)
#define spu_fnms(a, b, c) RZ109_FNMS(a, b, c)'''
UNUSE_BLOCK = '''#undef spu_fa
#undef spu_fs
#undef spu_fm
#undef spu_fma
#undef spu_fms
#undef spu_fnms'''

BATCH = r'''
/* ---- RACiT QfB Android 0.3.40: one range check for a straight run of float ops (batch_segments in rz109_apply.py). The fast copy
 * runs the host ops and keeps the largest |lane| of all of them (two running maxima, so the chain stays short); above 0x7F7FFFFE at the end
 * the registers the run overwrote are put back and the run is done again with the check after every op, as before. The run has no
 * store, branch or call, so nothing of the first try is left. -0 -> +0 only where the value reaches something other than a float op
 * (a float op gives the same magnitude for either zero, and its own result is made +0 in turn).
 * A run that failed goes straight to the checked copy the next 31 times (values that stay out of range, e.g. unused w lanes).
 * g_rz109_batch (spu_drain.c): RZ109_BATCH=0 in the ini = off. ---- */
#if defined(__aarch64__)
extern int g_rz109_batch;
#define RZ109_BVAR uint32x4_t rz109_m0 = vdupq_n_u32(0), rz109_m1 = vdupq_n_u32(0);
#define RZ109_BBAD (__builtin_expect(vmaxvq_u32(vmaxq_u32(rz109_m0, rz109_m1)) > 0x7F7FFFFEu, 0))
static inline __attribute__((always_inline)) u128 rz109_bn(__m128 rf, uint32x4_t* m) {      /* the zero's sign does not matter */
    uint32x4_t r; memcpy(&r, &rf, 16);
    *m = vmaxq_u32(*m, vandq_u32(r, vdupq_n_u32(0x7FFFFFFFu)));
    return rz109_u(r);
}
static inline __attribute__((always_inline)) u128 rz109_bz(__m128 rf, uint32x4_t* m) {
    uint32x4_t r; memcpy(&r, &rf, 16);
    const uint32x4_t t = vandq_u32(r, vdupq_n_u32(0x7FFFFFFFu));
    *m = vmaxq_u32(*m, t);
    return rz109_u(vbicq_u32(r, vceqzq_u32(t)));
}
#define RZ109_B_fa(F, m, a, b)      F(_mm_add_ps(rz109_ld(a), rz109_ld(b)), &(m))
#define RZ109_B_fs(F, m, a, b)      F(_mm_sub_ps(rz109_ld(a), rz109_ld(b)), &(m))
#define RZ109_B_fm(F, m, a, b)      F(_mm_mul_ps(rz109_ld(a), rz109_ld(b)), &(m))
#define RZ109_B_fma(F, m, a, b, c)  F(_mm_fmadd_ps(rz109_ld(a), rz109_ld(b), rz109_ld(c)), &(m))
#define RZ109_B_fms(F, m, a, b, c)  F(_mm_fmsub_ps(rz109_ld(a), rz109_ld(b), rz109_ld(c)), &(m))
#define RZ109_B_fnms(F, m, a, b, c) F(_mm_fnmadd_ps(rz109_ld(a), rz109_ld(b), rz109_ld(c)), &(m))
#endif
'''

CHECK = r'''
/* ---- rz109 --check: ogni operazione float in modalita' RZ e' confrontata col percorso ESATTO (rz109_redo) ---- */
#include <stdio.h>
static long g_rz109_n, g_rz109_bad;
static void rz109_atexit_(void) { fprintf(stderr, "[rz109-chk] __MODID__ ops=%ld diff=%ld\n", g_rz109_n, g_rz109_bad); }
static inline __attribute__((noinline)) u128 rz109_chk(int op, __m128 rf, u128 a, u128 b, u128 c) {
    u128 r = rz109_fin(rf, op, a, b, c);      /* esegue anche il redo esatto se fuori intervallo (allora il confronto e' banale) */
    u128 e = rz109_redo(op, a, b, c);
    long n = __atomic_add_fetch(&g_rz109_n, 1, __ATOMIC_RELAXED);
    if (__builtin_expect(n == 1, 0)) atexit(rz109_atexit_);
    if (memcmp(&e, &r, 16)) {
        long k = __atomic_fetch_add(&g_rz109_bad, 1, __ATOMIC_RELAXED);
        if (k < 20) fprintf(stderr, "[rz109-chk] DIFF __MODID__ op=%d a=%08X %08X %08X %08X b=%08X %08X %08X %08X c=%08X %08X %08X %08X exact=%08X %08X %08X %08X rz=%08X %08X %08X %08X\n", op,
            a._u32[0], a._u32[1], a._u32[2], a._u32[3], b._u32[0], b._u32[1], b._u32[2], b._u32[3], c._u32[0], c._u32[1], c._u32[2], c._u32[3],
            e._u32[0], e._u32[1], e._u32[2], e._u32[3], r._u32[0], r._u32[1], r._u32[2], r._u32[3]);
    }
    if ((n & 0x3FFFF) == 0) fprintf(stderr, "[rz109-chk] __MODID__ ops=%ld diff=%ld\n", n, __atomic_load_n(&g_rz109_bad, __ATOMIC_RELAXED));
    return r;
}
#define RZ109_FIN(rf, op, a, b, c) rz109_chk((op), (rf), (a), (b), (c))
'''


STICKY = r'''
/* ---- RACiT Android 0.3.44: --sticky. No bracket is ever left: a function with single-precision float ops makes sure the thread is in RZ + FZ,
 * one with double-precision ops that it is in the nearest mode (rz109_apply.py sticky_function). An FPCR read is cheap, a write that changes the
 * mode drains the pipeline (Cortex-A715 Software Optimization Guide, 4.10). The run loop (spu_channels.c) puts the thread's mode back.
 * RZ109=0 / RZ109_SKIP: this module's functions ask for the nearest mode and take the exact path, whatever the last module left. ---- */
#if defined(__aarch64__)
#define RZ109_RZ_BITS ((uint64_t)0x01C00000u)          /* FPCR: FZ (24), RMode = toward zero (23:22) */
#define RZ109_MODE_RZ() do { const uint64_t f_ = xp_fpcr_get(); if (__builtin_expect((f_ & RZ109_RZ_BITS) != RZ109_RZ_BITS, 0)) xp_fpcr_set(f_ | RZ109_RZ_BITS); } while (0)
#define RZ109_MODE_RN() do { const uint64_t f_ = xp_fpcr_get(); if (__builtin_expect((f_ & RZ109_RZ_BITS) != 0, 0)) xp_fpcr_set(f_ & ~RZ109_RZ_BITS); } while (0)
#else
#define RZ109_MODE_RZ() do { if (__builtin_expect(_mm_getcsr() != 0xFFC0u, 0)) _mm_setcsr(0xFFC0u); } while (0)
#define RZ109_MODE_RN() do { if (__builtin_expect((_mm_getcsr() & 0xE040u) != 0, 0)) _mm_setcsr(0x1F80u); } while (0)
#endif
#define RZ109_KEEP()  do { if (__builtin_expect(g_rz109_on < 0, 0)) rz109_init_(); \\
                           rz109_rz = g_rz109_on; if (__builtin_expect(rz109_rz, 1)) RZ109_MODE_RZ(); else RZ109_MODE_RN(); } while (0)
#define RZ109_AGAIN() do { if (__builtin_expect(rz109_rz, 1)) RZ109_MODE_RZ(); else RZ109_MODE_RN(); } while (0)   /* after a call */
'''.replace('\\\\\n', '\\\n')


def sticky_function(lines, f0, f1):
    """-> (kind, line to enter before, [lines with a call]); kind 'rz' | 'rn' | None (no float op)"""
    dp = nf = 0; at = f0 + 1; calls = []
    for i in range(f0 + 1, f1):
        s = lines[i]
        dp += len(DP_RE.findall(s)); nf += len(FLOAT_RE.findall(s))
        if 'spu_pcheck_enter' in s or re.match(r'\s*uint8_t\* const ls = ctx->ls;', s):
            at = i + 1
        if 'spu_drain_call(' in s:
            assert s.rstrip().endswith('}'), 'call line %d: %s' % (i + 1, s[:120])
            calls.append(i)
    return ('rn' if dp else 'rz' if nf else None), at, calls


def split_funcs(lines):
    """-> lista di (nome, inizio_riga, fine_riga) (la riga di fine e' la `}` a colonna 0)"""
    out = []
    i = 0
    n = len(lines)
    while i < n:
        m = FUNC_START.match(lines[i])
        if m:
            j = i + 1
            while j < n and not lines[j].startswith('}'):
                j += 1
            out.append((m.group(1), i, j))
            i = j
        i += 1
    return out


def analyse_function(lines, f0, f1, minops):
    """-> (loops_ok, loops_rejected). loops_ok = lista (a, b, nflt) con a = riga label, b = riga dell'ultimo goto all'indietro."""
    labels = {}
    for i in range(f0, f1):
        m = LABEL_RE.match(lines[i])
        if m:
            labels[m.group(1)] = i
    gotos = []   # (riga, label)
    for i in range(f0, f1):
        for m in GOTO_RE.finditer(lines[i]):
            gotos.append((i, m.group(1)))
    back = collections.defaultdict(list)
    for (i, L) in gotos:
        if L in labels and labels[L] < i:
            back[L].append(i)
    cand = []
    for L, bl in back.items():
        a = labels[L]
        b = max(bl)
        cand.append((a, b, L))
    cand.sort(key=lambda t: (t[0], -t[1]))
    ok, rej = [], []
    for (a, b, L) in cand:
        reason = None
        nf = 0
        for i in range(a, b + 1):
            s = lines[i]
            if FLOAT_RE.search(s):
                nf += len(FLOAT_RE.findall(s))
            if DP_RE.search(s):
                reason = 'DP:' + s.strip()[:60]; break
            if ASSIGN_OK.match(s):
                # assegnazioni: nessuna chiamata a funzioni non spu_ (es. spu_wrch e' un'istruzione, non un'assegnazione)
                continue
            if any(p.match(s) for p in STMT_OK):
                continue
            if not s.strip():
                continue
            reason = 'stmt:' + s.strip()[:70]; break
        if reason is None:
            inside = set(l for l, ln in labels.items() if a <= ln <= b)
            for (i, T) in gotos:
                if a <= i <= b and T not in inside:
                    reason = 'goto fuori: ' + T; break
                if not (a <= i <= b) and T in inside:
                    reason = 'salto dall esterno in ' + T; break
        if reason is None and nf < minops:
            reason = 'pochi float (%d)' % nf
        (rej if reason else ok).append((a, b, nf) if not reason else (a, b, nf, reason))
    # tieni solo il piu' esterno tra i cicli ok annidati
    ok.sort(key=lambda t: (t[0], -t[1]))
    final = []
    for t in ok:
        if final and t[0] >= final[-1][0] and t[1] <= final[-1][1]:
            continue
        final.append(t)
    return final, rej


DENY_FUNC = re.compile(r'\b(spu_link|spu_drain_call|spu_img_restore|spu_indirect_branch|SPU_TAIL_IBP?|spu_stop|spu_wrch|spu_rdch|spu_rchcnt|'
                       r'spu_df\w*|spu_frds|spu_fesd|spu_dftsv|host_depth|stop_code|spu_halt|spu_sync|spu_syncc|spu_dsync)\b')
EXIT_RE = re.compile(r'\bSPU_(TAILP|TAIL|RET_REG|RET)\(')
HOP_RE = re.compile(r'^\s*(\{ )?(ctx->int_enable = [01]; )?ctx->pc = [^;{}]+; g_spu_trampoline_fn = \w+; return;( \})?\s*$')
HOPIF_RE = re.compile(r'^(\s*if \([^;{}]+\) \{ )((ctx->int_enable = [01]; )?ctx->pc = [^;{}]+; g_spu_trampoline_fn = \w+; return; \})\s*$')
CALL_RES = [
    re.compile(r'^\s*ctx->gpr\[\d+\] = spu_link\(0x[0-9A-F]+\); \{ int32_t _si = \(int32_t\)ctx->image_id; ctx->host_depth\+\+; '
               r'\w+\(ctx\); spu_drain_call\(ctx, 0x[0-9A-F]+\); ctx->host_depth--; spu_img_restore\(ctx, _si\); \}\s*$'),
    re.compile(r'^\s*\{ uint32_t _tg = ctx->gpr\[\d+\]\._u32\[0\]; ctx->gpr\[\d+\] = spu_link\(0x[0-9A-F]+\); int32_t _si = '
               r'\(int32_t\)ctx->image_id; ctx->pc = _tg; ctx->host_depth\+\+; spu_indirect_branch\(ctx\); spu_drain_call\(ctx, 0x[0-9A-F]+\); '
               r'ctx->host_depth--; spu_img_restore\(ctx, _si\); \}\s*$'),
]


def ends_in_exit(lines, f0, f1):
    """the last statement before the function's closing brace is an exit (braces alone skipped)"""
    for i in range(f1 - 1, f0, -1):
        s = lines[i].strip()
        if not s or s in ('{', '}'):
            continue
        return bool(HOP_RE.match(lines[i]) or (EXIT_RE.search(s) and s.endswith(';')))
    return False


def loop_floats(lines, f0, f1):
    """the most float ops inside one backward jump of the function"""
    lab = {}; best = 0
    for i in range(f0, f1):
        m = LABEL_RE.match(lines[i])
        if m:
            lab[m.group(1)] = i
    for i in range(f0, f1):
        for m in GOTO_RE.finditer(lines[i]):
            a = lab.get(m.group(1))
            if a is not None and a < i:
                best = max(best, sum(len(FLOAT_RE.findall(lines[k])) for k in range(a, i + 1)))
    return best


def func_mode(lines, f0, f1, fminops, wminops=6, loops=False):
    """-> (ok, motivo). ok = (riga_ins_ENTER, [riga uscite], nflt)"""
    nf = 0
    enter_at = f0 + 1
    exits = []
    hops, calls = [], []
    for i in range(f0 + 1, f1):
        s = lines[i]
        nf += len(FLOAT_RE.findall(s))
        if 'spu_pcheck_enter' in s:
            enter_at = i + 1
            continue
        if HOP_RE.match(s) or HOPIF_RE.match(s):
            hops.append(i); continue
        if any(c.match(s) for c in CALL_RES):
            calls.append(i); continue
        if DENY_FUNC.search(s):
            return None, 'vieta:' + DENY_FUNC.search(s).group(1)
        if re.match(r'\s*return\s*;', s) or re.search(r'[;{}\s]return\s*;', s):
            return None, 'return nudo'
        if EXIT_RE.search(s):
            exits.append(i)
        if re.match(r'\s*uint8_t\* const ls = ctx->ls;', s):
            enter_at = i + 1
    # RACiT QfB Android 0.3.40 (--loops): a loop with 2+ float ops counts too, however few they are in the text (0e9b352c5302 5908 / 5BB8,
    # 3 ops a pass, took the exact path on every pass: ~8 % of the lanes' time in the 0.3.39 play profile)
    if nf < wminops and not (loops and loop_floats(lines, f0, f1) >= 2):
        return None, 'pochi float (%d)' % nf
    if enter_at is None:
        return None, 'nessun punto ENTER'
    if not exits and not hops:
        return None, 'nessuna uscita'
    wide = bool(hops or calls or nf < fminops)
    if wide and not ends_in_exit(lines, f0, f1):
        return None, 'fine senza uscita'
    return (enter_at, exits, nf, hops, calls, wide), None


def wrap_exits(line, K):
    out = []; pos = 0
    for m in EXIT_RE.finditer(line):
        if m.start() < pos:
            continue
        j = m.end(); depth = 1
        while j < len(line) and depth:
            depth += (line[j] == '(') - (line[j] == ')'); j += 1
        k = j
        while k < len(line) and line[k] in ' 	': k += 1
        if k < len(line) and line[k] == ';':
            j = k + 1
        else:
            return None
        out.append(line[pos:m.start()]); out.append('do { RZ109_LEAVE(%d); %s } while (0);' % (K, line[m.start():j]))
        pos = j
    out.append(line[pos:])
    return ''.join(out)


PURE_RE = re.compile(r'^\s*r(\d+)\s*=\s*spu_(\w+)\((.*)\);\s*$')
BFLOAT_RE = re.compile(r'^\s*r(\d+)\s*=\s*spu_(fa|fs|fm|fma|fms|fnms)\((r\d+(?:, r\d+){1,2})\);\s*$')
REG_RE = re.compile(r'\br(\d+)\b')
BMIN = 2      # float ops in a run worth one shared check
BMAX = 32     # a longer run is cut (a failed run is repeated whole)


def batch_segments(lines, a, b):
    """runs of pure `rN = spu_xxx(...)` lines in [a, b) with >= BMIN float ops -> [(first, last)]"""
    segs = []; s = None; nf = 0; last = None
    def close():
        if s is not None and nf >= BMIN:
            segs.append((s, last))
    for i in range(a, b):
        l = lines[i]
        m = PURE_RE.match(l)
        ok = bool(m) and 'ctx' not in l and not DP_RE.search(l) and not DENY_FUNC.search(l) and l.count(';') == 1
        if ok and FLOAT_RE.search(l) and not BFLOAT_RE.match(l):
            ok = False
        if not ok:
            if not l.strip():
                continue
            close(); s = None; nf = 0; last = None
            continue
        if BFLOAT_RE.match(l):
            if s is None:
                s = i          # starts at its first float op ...
            nf += 1; last = i  # ... and ends at its last one
            if nf >= BMAX:
                close(); s = None; nf = 0; last = None
    close()
    return segs


def batch_text(lines, s, e, n):
    """the replacement lines for the run [s, e]"""
    written, save = set(), []
    for i in range(s, e + 1):
        m = PURE_RE.match(lines[i])
        for r in REG_RE.findall(m.group(3)):
            if r not in written and r not in save:
                save.append(r)
        written.add(m.group(1))
    save = [r for r in save if r in written]     # read before the run writes it: put back for the second try
    fast = []; k = 0
    for i in range(s, e + 1):
        m = BFLOAT_RE.match(lines[i])
        if not m:
            fast.append('    ' + lines[i]); continue
        rd = m.group(1); need = True
        for j in range(i + 1, e + 1):
            mj = PURE_RE.match(lines[j])
            if rd in REG_RE.findall(mj.group(3)) and not BFLOAT_RE.match(lines[j]):
                break
            if mj.group(1) == rd:
                need = False; break
        fast.append('        r%s = RZ109_B_%s(%s, rz109_m%d, %s);' % (rd, m.group(2), 'rz109_bz' if need else 'rz109_bn', k & 1, m.group(3)))
        k += 1
    out = ['#if defined(__aarch64__)', '    { static unsigned char rz109_sk; int rz109_bad = 1;',
           '      if (__builtin_expect(rz109_rz & g_rz109_batch & (rz109_sk == 0), 1)) {', '        RZ109_BVAR']
    if save:
        out.append('        const u128 ' + ', '.join('rz109_s%s = r%s' % (r, r) for r in save) + ';')
    out += fast
    out.append('        rz109_bad = RZ109_BBAD;')
    out.append('        if (__builtin_expect(rz109_bad, 0)) { rz109_sk = 31; %s}' % ''.join('r%s = rz109_s%s; ' % (r, r) for r in save))
    out.append('      } else if (rz109_sk) rz109_sk--;')
    out.append('      if (__builtin_expect(rz109_bad, 0)) {')
    out.append('#endif')
    out += lines[s:e + 1]
    out += ['#if defined(__aarch64__)', '      }', '    }', '#endif']
    return out


def main():
    args = [a for a in sys.argv[1:]]
    check = '--check' in args
    batch = '--batch' in args and not check
    loops = '--loops' in args
    survey = '--survey' in args
    sticky = '--sticky' in args
    minops = 6
    fminops = 10
    nofunc = '--no-func' in args
    if '--fmin' in args:
        k = args.index('--fmin'); fminops = int(args[k + 1]); del args[k:k + 2]
    if '--min' in args:
        k = args.index('--min'); minops = int(args[k + 1]); del args[k:k + 2]
    args = [a for a in args if not a.startswith('--')]
    src = open(args[0], encoding='latin1').read()
    modid = os.path.basename(os.path.dirname(os.path.abspath(args[0]))).replace('jobmod_', '')
    if 'RZ109_ENTER' in src or 'RZ109_KEEP' in src:
        if not survey:
            open(args[1], 'w', encoding='latin1', newline='').write(src)
        print('gia applicato'); return
    nl = '\r\n' if '\r\n' in src else '\n'
    lines = src.split('\n')
    lines = [l.rstrip('\r') for l in lines]
    funcs = split_funcs(lines)
    ins = {}   # riga -> testo da inserire PRIMA
    aft = {}   # riga -> testo da inserire DOPO
    K = 0
    tot_ok = tot_rej = 0
    nfl_total = 0
    repl = {}
    wrapf = set()
    nfun_ok = 0
    n_rn = 0
    if sticky:
        for (name, f0, f1) in funcs:
            kind, at, calls = sticky_function(lines, f0, f1)
            if not kind:
                continue
            nfun_ok += 1; K += 1
            if kind == 'rz':
                wrapf.add((f0, f1)); nfl_total += sum(len(FLOAT_RE.findall(lines[i])) for i in range(f0, f1))
            else:
                n_rn += 1
            ins.setdefault(at, []).append('    RZ109_KEEP();' if kind == 'rz' else '    RZ109_MODE_RN();')
            for ci in calls:
                aft.setdefault(ci, []).append('    RZ109_AGAIN();' if kind == 'rz' else '    RZ109_MODE_RN();')
        print('sticky: %d functions in RZ (%d float ops), %d in the nearest mode' % (nfun_ok - n_rn, nfl_total, n_rn))
    for (name, f0, f1) in ([] if sticky else funcs):
        if not nofunc:
            fm, why = func_mode(lines, f0, f1, fminops, loops=loops)
            if fm:
                K += 1; nfun_ok += 1; wrapf.add((f0, f1))
                enter_at, exits, nf, hops, calls, wide = fm
                ins.setdefault(enter_at, []).append('    RZ109_ENTER%s(%d);' % ('W' if wide else '', K))
                bad = False
                for ei in exits:
                    w = wrap_exits(lines[ei], K)
                    if w is None: bad = True; break
                    repl[ei] = w
                if bad:
                    raise SystemExit('uscita non racchiudibile in %s riga %d' % (name, ei + 1))
                for hi in hops:      # a brace block: right also as the body of an `if` without braces
                    s = lines[hi]; ind = s[:len(s) - len(s.lstrip())]
                    m = HOPIF_RE.match(s)
                    repl[hi] = ('%sRZ109_LEAVE(%d); %s' % (m.group(1), K, m.group(2))) if m else ('%s{ RZ109_LEAVE(%d); %s }' % (ind, K, s.strip()))
                for ci in calls:
                    s = lines[ci]; ind = s[:len(s) - len(s.lstrip())]
                    repl[ci] = '%s{ RZ109_LEAVE(%d); %s RZ109_REENTER(%d); }' % (ind, K, s.strip(), K)
                nfl_total += nf
                print('FUN%s %s lines %d-%d floatops=%d exits=%d hops=%d calls=%d' % ('W' if wide else '', name, f0 + 1, f1 + 1, nf, len(exits), len(hops), len(calls)))
                continue
            elif why and not why.startswith('pochi'):
                nf2 = sum(len(FLOAT_RE.findall(lines[i])) for i in range(f0, f1))
                if nf2 >= fminops:
                    print('FREJ %s floatops=%d  %s' % (name, nf2, why))
        ok, rej = analyse_function(lines, f0, f1, minops)
        for t in ok:
            K += 1; wrapf.add((f0, f1))
            ins.setdefault(t[0], []).append('    RZ109_ENTER(%d);' % K)
            aft.setdefault(t[1], []).append('    RZ109_LEAVE(%d);' % K)
            nfl_total += t[2]
            print('OK  %s lines %d-%d floatops=%d' % (name, t[0] + 1, t[1] + 1, t[2]))
        for t in rej:
            if t[2] >= minops:
                print('REJ %s lines %d-%d floatops=%d  %s' % (name, t[0] + 1, t[1] + 1, t[2], t[3]))
        tot_ok += len(ok); tot_rej += len([t for t in rej if t[2] >= minops])
    print('%s: %d funzioni, funzioni intere ok=%d, cicli ok=%d (float statici %d), scartati con >=%d float=%d' % (modid, len(funcs), nfun_ok, tot_ok, nfl_total, minops, tot_rej))
    if survey or (tot_ok == 0 and nfun_ok == 0):
        if tot_ok == 0 and nfun_ok == 0 and not survey:
            print('nessun ciclo: file NON scritto')
        return
    for (a, b) in wrapf:     # 0.3.14b: the flag the float ops test, before any statement of the function (no goto skips it)
        ins.setdefault(a + 1, []).insert(0, '    int rz109_rz = 0; (void)rz109_rz;')
    bat = {}; nbat = nbops = 0
    if batch:       # whole-function brackets of the `_p` variants (registers in locals); loops-only brackets keep the per-op check
        for (name, f0, f1) in funcs:
            if name.endswith('_p') and (f0, f1) in wrapf and (sticky or not any(f0 <= x <= f1 for x in aft)):
                for (s, e) in batch_segments(lines, f0 + 1, f1):
                    if any(x in repl or x in ins or x in aft for x in range(s, e + 1)):
                        continue
                    bat[s] = (e, batch_text(lines, s, e, nbat)); nbat += 1
                    nbops += sum(1 for x in range(s, e + 1) if BFLOAT_RE.match(lines[x]))
        print('batch: %d runs, %d float ops' % (nbat, nbops))
    skip_to = -1
    # un ciclo deve avere il LEAVE dopo l'istruzione di salto all'indietro; se la riga e' `if (c) {..goto..}` il LEAVE sta dopo.
    out = []
    starts = {a: b for (a, b) in wrapf}
    ends = set(b for (a, b) in wrapf)
    for i, l in enumerate(lines):
        if i <= skip_to:
            continue
        if i in bat:
            out.extend(bat[i][1]); skip_to = bat[i][0]
            continue
        if i in repl:
            l = repl[i]
        if i in starts:
            out.extend(USE_BLOCK.splitlines())
        if i in ins:
            out.extend(ins[i])
        out.append(l)
        if i in aft:
            out.extend(aft[i])
        if i in ends:
            out.extend(UNUSE_BLOCK.splitlines())
    text = nl.join(out)
    m = re.search(r'#include "spu_helpers.h"\r?\n', text)
    assert m, 'include spu_helpers.h non trovato'
    pre = HEAD.replace('@@BATCH@@', BATCH if bat else '').replace('@@CHECK@@', (CHECK if check else '') + (STICKY if sticky else '')).replace('__MODID__', modid).replace(chr(10), nl)
    text = text[:m.end()] + pre + text[m.end():]
    open(args[1], 'w', encoding='latin1', newline='').write(text)
    print('ok: scritto', args[1], '(%d bracket)' % K)


main()
