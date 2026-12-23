#!/usr/bin/env python3
"""The Windows lift, with the register pass, made to compile for arm64.

usage: python -I arm64_lift.py <windows lift dir> <out dir> [--header <ACiT Android ppu_recomp.h>]

scripts/dev/ppu_regs.py writes x86 intrinsics into every lifted file (its HELPERS block: float to int,
vperm, lvlx, lvrx) and includes <immintrin.h>. Nothing else in the lift is x86-only. This wraps those two
places in `#if defined(__aarch64__) ... #else`, so the result still builds for Windows too, and puts the
arm64 form of the memory gate (one compare, slow path kept out of the way of the guest registers:
ppu_loader.cpp, PPU_SLOW_STUB) into ppu_recomp.h, with the stack-pointer reads the register pass uses. Then
ppu_near.py takes the tests out that an earlier load through the same pointer made, and ppu_native.py puts native code in
for a few hot places.

Only files whose text changes are written (a rebuild is an hour of generated code). Anything that does not
look as expected stops the run before a file is written.
"""
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ppu_native                                                           # noqa: E402
import ppu_near                                                             # noqa: E402

INC_OLD = ("#include <immintrin.h>\n#if defined(PPU_FASTMEM)\n#define PPU_STK_READ8 ppu_stk_read8\n")
INC_NEW = ("#if defined(__aarch64__)\n#include <arm_neon.h>\n#else\n#include <immintrin.h>\n#endif\n"
           "#if defined(PPU_FASTMEM) || defined(PPU_INL_ARM)\n#define PPU_STK_READ8 ppu_stk_read8\n")

CVT_FROM = "/* x86 converts out of range (and NaN) to the most negative number; PPC only overflow upwards differs */\n"
CVT_TO = "#define ppu_fadd ppu_fadd_d\n"
CVT_ARM = r'''#if defined(__aarch64__)
/* arm64 saturates both ways as the PPC does; only a NaN differs (0 here, the most negative number there).
 * fcvtns rounds to nearest even, which is what the game runs with (rn = the FPSCR default). */
static inline uint32_t ppu_f2i32_c(double v, int rn)
{
    if (!PPU_LIKELY(v == v)) return 0x80000000u;
    return rn ? (uint32_t)vcvtnd_s32_f64_c(v) : (uint32_t)vcvtd_s32_f64_c(v);
}
static inline uint64_t ppu_f2i64_c(double v, int rn)
{
    if (!PPU_LIKELY(v == v)) return 0x8000000000000000ULL;
    return rn ? (uint64_t)vcvtnd_s64_f64(v) : (uint64_t)vcvtd_s64_f64(v);
}
#else
'''
# (no scalar f64 -> s32 intrinsic in arm_neon.h)
CVT_PRE = r'''#if defined(__aarch64__)
static inline int32_t vcvtnd_s32_f64_c(double v) { int32_t r; __asm__("fcvtns %w0, %d1" : "=r"(r) : "w"(v)); return r; }
static inline int32_t vcvtd_s32_f64_c(double v)  { int32_t r; __asm__("fcvtzs %w0, %d1" : "=r"(r) : "w"(v)); return r; }
#endif
'''
SHUF_FROM = "static inline void ppu_vperm(uint8_t* d, const uint8_t* a, const uint8_t* b, const uint8_t* c)\n{\n    const __m128i"
SHUF_ARM = r'''#if defined(__aarch64__)
/* tbl gives 0 for an index past its table; lvrx wants nothing (0) for the bytes before the line's start */
static inline void ppu_vperm(uint8_t* d, const uint8_t* a, const uint8_t* b, const uint8_t* c)
{
    const uint8x16x2_t t = {{ vld1q_u8(a), vld1q_u8(b) }};
    vst1q_u8(d, vqtbl2q_u8(t, vandq_u8(vld1q_u8(c), vdupq_n_u8(31))));
}
static const uint8_t ppu_iota[16] __attribute__((aligned(16))) = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static inline void ppu_lvlx(uint8_t* d, const uint8_t* m, uint32_t sh)
{ vst1q_u8(d, vqtbl1q_u8(vld1q_u8(m), vaddq_u8(vld1q_u8(ppu_iota), vdupq_n_u8((uint8_t)sh)))); }
static inline void ppu_lvrx(uint8_t* d, const uint8_t* m, uint32_t sh)
{ vst1q_u8(d, vqtbl1q_u8(vld1q_u8(m), vaddq_u8(vld1q_u8(ppu_iota), vdupq_n_u8((uint8_t)(sh - 16))))); }
#else
'''
SHUF_END = "static inline void ppu_lvrx(uint8_t* d, const uint8_t* m, uint32_t sh)\n{\n    const __m128i k = "


class Bad(SystemExit):
    pass


def once(s, what, name):
    if s.count(what) != 1:
        raise Bad(f"{name}: expected once, found {s.count(what)} times:\n{what[:200]}")
    return s.index(what)


def convert_cpp(s, name):
    i = once(s, INC_OLD, name)
    s = s[:i] + INC_NEW + s[i + len(INC_OLD):]
    a = once(s, CVT_FROM, name)
    b = s.index(CVT_TO, a)
    s = s[:a] + CVT_PRE + CVT_ARM + s[a:b] + "#endif\n" + s[b:]
    a = once(s, SHUF_FROM, name)
    e = once(s, SHUF_END, name)
    e = s.index("\n}\n", e) + 3
    s = s[:a] + SHUF_ARM + s[a:e] + "#endif\n" + s[e:]
    left = re.sub(r"#if defined\(__aarch64__\).*?#endif\n", "", s, flags=re.S)
    if re.search(r"\b_mm_|\b__m128i\b|__builtin_ia32", left):
        raise Bad(f"{name}: x86 code outside the known helpers")
    return s


# The main thread's wait for an SPU job (func_006CDDDC: a spin of 1 ms, then 30 us sleeps, until the job's fence
# is done). One way in and one way out of the loop, so Android's host code can time it and move the thread off the
# top core meanwhile (game/android_host.inc racacit_fence_wait). Phases: 0 begin, 1 each round, 2 done.
FENCE = "void func_006CDDDC(ppu_context* ctx) {"
FENCE_DECL = "extern \"C\" void racacit_fence_wait(int phase);\n"     # on Windows (a test build): game/frame_pace.cpp


def fence_hooks(s, name):
    a = once(s, FENCE, name)
    e = s.index("\n}\n", a)
    fn = s[a:e]
    for label, call in (("loc_006CDE70:\n", "        racacit_fence_wait(0);\nloc_006CDE70:\n"),
                        ("loc_006CDE80:\n", "        racacit_fence_wait(1);\nloc_006CDE80:\n"),
                        ("loc_006CDEF4:\n", "loc_006CDEF4:\n        racacit_fence_wait(2);\n")):
        i = once(fn, label, name + " func_006CDDDC")
        fn = fn[:i] + call + fn[i + len(label):]
    if fn.count("goto loc_006CDEF4;") != 1 or fn.count("goto loc_006CDE70;") != 2:
        raise Bad(name + ": func_006CDDDC's wait loop is not the one the hooks were written for")
    return s[:a] + FENCE_DECL + fn + s[e:]


# The main thread's other two long waits (Thor profile of 2026-12-22, prison_transport: 43 % and 10 % of its time).
# - The job queue's spins: the functions of the job-sync module (0x0058F424..0x00594A18) that hold a run of the Cell's
#   priority hint, which patch_lift_nexus.py made ppu_spin_hint(). Here each becomes racacit_queue_spin(), and every way
#   out of such a function says the spin is over.
# - func_00611568 polls the last visibility test's timer with 30 us sleeps: racacit_count_wait, 1 each round, 2 when over.
# Only calls are added, no branches: the functions keep their recorded profile. Host side: android_host.inc, and
# frame_pace.cpp on Windows.
QSPIN_LO, QSPIN_HI = 0x0058F424, 0x00594A18
QSPIN_DECL = """extern "C" { extern volatile int g_racacit_qspin; void racacit_queue_spin(void); void racacit_queue_spin_over(void); void racacit_count_wait(int phase); }
static inline void racacit_queue_spin_end(void) { if (__builtin_expect(g_racacit_qspin, 0)) racacit_queue_spin_over(); }
"""
QSPIN_N = 19            # functions
COUNTS = "void func_00611568(ppu_context* ctx) {"


def wait_hooks(out):
    n = 0
    for name in sorted(out):
        s, pos, did = out[name], 0, 0
        while True:
            m = re.compile(r"^void func_([0-9A-F]{8})\(ppu_context\* ctx\) \{", re.M).search(s, pos)
            if not m:
                break
            pos = m.end()
            queue = QSPIN_LO <= int(m[1], 16) <= QSPIN_HI
            if not queue and m[0] != COUNTS:
                continue
            e = s.index("\n}\n", m.start())
            fn = s[m.start():e]
            if queue:
                if "ppu_spin_hint();" not in fn:
                    continue
                fn = fn.replace("ppu_spin_hint();", "racacit_queue_spin();")
                fn = re.sub(r"\breturn;", "{ racacit_queue_spin_end(); return; }", fn)
                fn = re.sub(r"\bPPU_TAIL\(", "racacit_queue_spin_end(); PPU_TAIL(", fn)
                n += 1
            else:
                for label, phase in (("loc_00611630:\n", 1), ("loc_00611678:\n", 2), ("loc_006116E4:\n", 2)):
                    i = once(fn, label, name + " func_00611568") + len(label)
                    fn = fn[:i] + f"        racacit_count_wait({phase});\n" + fn[i:]
                if len(re.findall(r"goto loc_006116E4;", fn)) < 2 or "goto loc_00611630;" not in fn:
                    raise Bad(name + ": func_00611568's wait loop is not the one the hooks were written for")
                n += 1000
            s = s[:m.start()] + fn + s[e:]
            pos = m.start() + len(fn)
            did = 1
        if did:
            i = s.index("\n", s.index('#include "ppu_recomp.h"')) + 1
            out[name] = s[:i] + QSPIN_DECL + s[i:]
    if n != 1000 + QSPIN_N:
        raise Bad(f"the main thread's waits: {n % 1000} queue spin functions and {n // 1000} count waits found, {QSPIN_N} and 1 expected")
    return n


GATE_FROM = "/* PPU_RECOMP_INLINE_VM (defined for the lifted translation units only): the"
GATE_TO = "\n/* Syscall handler */"
STK = r'''#if defined(PPU_INL_ARM)
/* Loads off the stack pointer (scripts/dev/ppu_regs.py writes these): a thread's stack is ordinary memory. */
static inline uint8_t  ppu_stk_read8 (uint64_t a) { return *(volatile uint8_t*)(PPU_INL_B + (uint32_t)a); }
static inline uint16_t ppu_stk_read16(uint64_t a) { const uint16_t v = *(volatile ppu_vu16*)(PPU_INL_B + (uint32_t)a); return __builtin_bswap16(v); }
static inline uint32_t ppu_stk_read32(uint64_t a) { const uint32_t v = *(volatile ppu_vu32*)(PPU_INL_B + (uint32_t)a); return __builtin_bswap32(v); }
static inline uint64_t ppu_stk_read64(uint64_t a) { const uint64_t v = *(volatile ppu_vu64*)(PPU_INL_B + (uint32_t)a); return __builtin_bswap64(v); }
/* scripts/android/ppu_near.py writes these: pointer and field apart, so the field goes into the load's own offset. brd: the
 * first load through a pointer asks whether that is ordinary memory; nrd: one before it did. A pointer below 32 KB with a
 * negative field reads the guard in front of the guest space (game/main.cpp, zeros), one just under the top reads memory. */
#if defined(PPU_FASTMEM) && !defined(PPU_NEAR_OFF)
#define PPU_NEAR_TOP 0xDFFF0000u
#define PPU_NEAR_P(b, o) (PPU_INL_B + (uint32_t)(b) + (int64_t)(o))
#define PPU_NEAR_RD(T, N, SWAP) \
    static inline __attribute__((always_inline)) T ppu_nrd##N(uint64_t b, int32_t o) { \
        const T v = *(volatile T __attribute__((aligned(1)))*)PPU_NEAR_P(b, o); return SWAP(v); } \
    static inline __attribute__((always_inline)) T ppu_brd##N(uint64_t b, int32_t o) { \
        if (__builtin_expect((uint32_t)b > PPU_NEAR_TOP, 0)) { \
            register uint64_t x0 __asm__("x0") = b + (int64_t)o; \
            __asm__ volatile("bl ppu_slow_r" #N : "+r"(x0) : : PPU_SLOW_CLOBBERS); \
            return (T)x0; } \
        return ppu_nrd##N(b, o); }
PPU_NEAR_RD(uint8_t, 8, PPU_NOSWAP)
PPU_NEAR_RD(uint16_t, 16, __builtin_bswap16)
PPU_NEAR_RD(uint32_t, 32, __builtin_bswap32)
PPU_NEAR_RD(uint64_t, 64, __builtin_bswap64)
/* a float comes from memory into the vector register it is used in, not by way of a general one */
typedef volatile float __attribute__((aligned(1))) ppu_vf32;
static inline __attribute__((always_inline)) float ppu_f_rev(float f)
{ return vget_lane_f32(vreinterpret_f32_u8(vrev32_u8(vreinterpret_u8_f32(vset_lane_f32(f, vdup_n_f32(0), 0)))), 0); }
static inline __attribute__((always_inline)) float ppu_f_at(const uint8_t* p) { return ppu_f_rev(*(const ppu_vf32*)p); }
static inline __attribute__((always_inline)) float ppu_nrdf(uint64_t b, int32_t o) { return ppu_f_at(PPU_NEAR_P(b, o)); }
static inline __attribute__((always_inline)) float ppu_brdf(uint64_t b, int32_t o) {
    if (__builtin_expect((uint32_t)b > PPU_NEAR_TOP, 0)) { const uint32_t t = ppu_brd32(b, o); float f; memcpy(&f, &t, 4); return f; }
    return ppu_nrdf(b, o); }
static inline __attribute__((always_inline)) float ppu_stk_readf(uint64_t a) { return ppu_f_at(PPU_INL_B + (uint32_t)a); }
static inline __attribute__((always_inline)) void ppu_bwrf(uint64_t b, int32_t o, float v) {
    const uint32_t e = (uint32_t)b + (uint32_t)o;
    if (PPU_INL_WBAD(e)) { uint32_t t; memcpy(&t, &v, 4); ppu_inl_write32(e, t); return; }
    *(ppu_vf32*)(PPU_INL_B + e) = ppu_f_rev(v); }
#else
#define PPU_NEAR_RD(T, N, SWAP) \
    static inline T ppu_brd##N(uint64_t b, int32_t o) { return ppu_inl_read##N(b + (int64_t)o); } \
    static inline T ppu_nrd##N(uint64_t b, int32_t o) { return ppu_inl_read##N(b + (int64_t)o); }
PPU_NEAR_RD(uint8_t, 8, PPU_NOSWAP)
PPU_NEAR_RD(uint16_t, 16, __builtin_bswap16)
PPU_NEAR_RD(uint32_t, 32, __builtin_bswap32)
PPU_NEAR_RD(uint64_t, 64, __builtin_bswap64)
static inline float ppu_f_of(uint32_t t) { float f; memcpy(&f, &t, 4); return f; }
static inline float ppu_brdf(uint64_t b, int32_t o) { return ppu_f_of(ppu_inl_read32(b + (int64_t)o)); }
static inline float ppu_nrdf(uint64_t b, int32_t o) { return ppu_f_of(ppu_inl_read32(b + (int64_t)o)); }
static inline float ppu_stk_readf(uint64_t a) { return ppu_f_of(ppu_stk_read32(a)); }
static inline void ppu_bwrf(uint64_t b, int32_t o, float v) { uint32_t t; memcpy(&t, &v, 4); ppu_inl_write32(b + (int64_t)o, t); }
#endif
#define PPU_NEAR_WR(N) \
    static inline __attribute__((always_inline)) void ppu_bwr##N(uint64_t b, int32_t o, uint##N##_t v) { ppu_inl_write##N(b + (int64_t)o, v); }
PPU_NEAR_WR(8) PPU_NEAR_WR(16) PPU_NEAR_WR(32) PPU_NEAR_WR(64)
#endif
'''


def convert_header(s, android):
    def gate(t, name):
        a = once(t, GATE_FROM, name)
        return a, once(t, GATE_TO, name)
    a, b = gate(s, "ppu_recomp.h")
    c, d = gate(android, "the Android ppu_recomp.h")
    g = android[c:d]
    k = once(g, "/*STK*/", "the Android gate")
    g = "#include <arm_neon.h>\n" + g[:k] + STK + g[k + len("/*STK*/"):]
    # The Windows build of this tree keeps its own gate; arm64 gets Android's.
    s = s[:a] + "#if defined(__aarch64__)\n" + g + "#else /* the Windows gate */\n" + s[a:b] + ppu_near.WINDOWS + "#endif /* __aarch64__ */\n" + s[b:]
    old = "    uint64_t reserve_addr;  /* lwarx/stwcx. reservation address */\n    uint64_t reserve_value; /* lwarx/stwcx. reservation value   */\n"
    i = once(s, old, "ppu_recomp.h")
    new = ("    /* volatile: ppu_stwcx32 reads them through g_active_ctx, which lifted code (ctx restrict) does not hand it */\n"
           + old.replace("    uint64_t", "    volatile uint64_t"))
    return s[:i] + new + s[i + len(old):]


def main():
    a = sys.argv[1:]
    here = os.path.dirname(os.path.abspath(__file__))
    hdr = os.path.join(here, "ppu_gate_arm64.h")
    if "--header" in a:
        i = a.index("--header")
        hdr = a[i + 1]
        del a[i:i + 2]
    src, dst = a
    rd = lambda p: open(p, "rb").read().decode("latin-1").replace("\r\n", "\n")
    out = {}
    files = sorted(glob.glob(os.path.join(src, "ppu_recomp_*.cpp")))
    if not files:
        raise Bad("no lifted files in " + src)
    for f in files:
        out[os.path.basename(f)] = ppu_near.convert(convert_cpp(rd(f), os.path.basename(f)))
    waits = [n for n, t in out.items() if FENCE in t]
    if len(waits) != 1:
        raise Bad(f"func_006CDDDC (the job wait) found in {len(waits)} files")
    out[waits[0]] = fence_hooks(out[waits[0]], waits[0])
    wait_hooks(out)
    nat = ppu_native.apply(out)
    out["ppu_recomp.h"] = convert_header(rd(os.path.join(src, "ppu_recomp.h")), rd(hdr))
    os.makedirs(dst, exist_ok=True)
    n = 0
    for name, s in out.items():
        p = os.path.join(dst, name)
        b = s.encode("latin-1")
        if not os.path.exists(p) or open(p, "rb").read() != b:
            open(p, "wb").write(b)
            n += 1
    for p in glob.glob(os.path.join(dst, "*.cpp")):
        if os.path.basename(p) not in out:
            raise Bad("not from this lift, remove it: " + p)
    print(f"{len(out)} files, {n} written; {nat} native places;", ", ".join("%s %d" % x for x in ppu_near.stats.items()))


if __name__ == "__main__":
    main()
