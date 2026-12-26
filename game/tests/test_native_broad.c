/* test_native_broad.c -- checks game/spu/job_B9B580/racacit_native_broad.h against the lifted loops of job_B9B580 it stands
 * in for: random lists, boxes, segments and places, each function run twice through its own entry, with the native forms
 * off and on, then all 256 KB of local store, pc, the trampoline and r3 compared (r3: all of it, or its first word where
 * the lifted loop leaves bits of other things in the rest). Interrupts are on most of the time, as in the game, and now
 * and then one is waiting: the native forms have to step aside. Also times both forms on typical calls.
 *
 * The PC session's test (rac-acit, tests/test_native_broad.c) for the Android tree. Built as test_native_mix.c, on the PC through
 * neon_shim.h (RACACIT_CULL_SHIM) or for the device without it, with the include path of game/spu/job_B9B580.
 * Args: [trials=20000] [seed=1] [bench_reps=0] [the job's image from 0x100 on = broad_image.bin] */
#if defined(RACACIT_CULL_SHIM)
#include "neon_shim.h"
#endif
static int g_on;
static long g_took[9];                    /* 8: box tests done again with the lifted code's operations */
#define RACACIT_BROAD_SWITCH g_on
#define RACACIT_BROAD_COUNT(i) (g_took[i]++)
#include "../spu/job_B9B580/spu_recomp.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The runtime symbols the module references; none is reached by the functions under test. */
uint32_t g_spu_depth_guard_limit = 0xFFFFFFFFu;
volatile int g_spu_direct = 0;
int g_spu_tr_active = 0;
volatile long g_spu_xf_exact[8];
int g_spu_xf_stats_on = 0;
void spu_cold_entry_note(const char* region, uint32_t entry) { (void)region; (void)entry; }
static void die(const char* what) { fprintf(stderr, "unexpected call: %s\n", what); exit(3); }
#define DIE(name, args) void name args { die(#name); }
void spu_depth_guard(spu_context* ctx) { (void)ctx; }
void spu_register_function(uint32_t addr, void (*fn)(spu_context*)) { (void)addr; (void)fn; }
uint32_t spu_rchcnt(spu_context* ctx, uint32_t ch) { (void)ctx; (void)ch; die("spu_rchcnt"); return 0; }
u128 (spu_rdch)(spu_context* ctx, uint32_t ch) { (void)ctx; (void)ch; die("spu_rdch"); return spu_zero(); }
DIE(spu_drain_call_full, (spu_context* ctx, uint32_t pc))
DIE(spu_halt, (spu_context* ctx))
DIE((spu_img_restore), (spu_context* ctx, int32_t id))
DIE(spu_stop, (spu_context* ctx))
DIE((spu_wrch), (spu_context* ctx, uint32_t ch, u128 v))
DIE((spu_wrch_go), (spu_context* ctx, uint32_t ch, u128 v))
DIE(spu_indirect_branch, (spu_context* ctx))

/* toward zero, flush to zero: the SPU threads' mode */
#if defined(__aarch64__)
#define MODE() __asm__ volatile("msr fpcr, %0" :: "r"((uint64_t)SPU_FPCR_RZFZ))
#else
#define MODE() _mm_setcsr(0xFFC0u)
#endif

static uint64_t s_rng = 1;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 16); }
static uint32_t rndn(uint32_t n) { return n ? rnd() % n : 0; }
static uint32_t rnd32(void) { return rnd() ^ (rnd() << 16); }
static void put32(uint8_t* ls, uint32_t a, uint32_t v) { a &= SPU_LS_MASK; ls[a] = v >> 24; ls[a + 1] = v >> 16; ls[a + 2] = v >> 8; ls[a + 3] = v; }
static void put16(uint8_t* ls, uint32_t a, uint32_t v) { a &= SPU_LS_MASK; ls[a] = v >> 8; ls[a + 1] = v; }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static spu_context *A, *B, *R;
static uint8_t *ls0, s_img[0xCF00];
static int s_have_img;
static const uint32_t s_addr[8] = { 0x3F18, 0x3FF0, 0x3E38, 0x4260, 0x5FCC, 0x4650, 0x47E0, 0x4960 };
static void (*const s_fn[8])(spu_context*) = {
    job_B9B580_spu_func_00003F18, job_B9B580_spu_func_00003FF0, job_B9B580_spu_func_00003E38, job_B9B580_spu_func_00004260,
    job_B9B580_spu_func_00005FCC, job_B9B580_spu_func_00004650, job_B9B580_spu_func_000047E0, job_B9B580_spu_func_00004960 };

static void ctx_setup(spu_context* x)
{
    memcpy(x->gpr, R->gpr, sizeof x->gpr);
    memcpy(x->ls, ls0, SPU_LS_SIZE);
    x->pc = 0x12345; x->tramp_owner = 0;
    x->host_depth = R->host_depth; x->int_enable = R->int_enable;
    x->event_status = R->event_status; x->event_mask = R->event_mask;
}
/* the function with whatever it jumps to; an interrupt waiting stops it at the first check */
static void go(spu_context* ctx, int w, int on)
{
    const int irq = ctx->int_enable && (ctx->event_status & ctx->event_mask);
    g_on = on; g_spu_trampoline_fn = NULL;
    s_fn[w](ctx);
    while (!irq && g_spu_trampoline_fn && g_spu_trampoline_fn != spu_indirect_branch) {
        void (*f)(spu_context*) = g_spu_trampoline_fn; g_spu_trampoline_fn = NULL; f(ctx);
    }
    ctx->tramp_owner = (uintptr_t)g_spu_trampoline_fn;
}

static long s_fail;
static void same_out(int w, long trial)
{
    int ok = 1;
    if (memcmp(A->ls, B->ls, SPU_LS_SIZE)) {
        uint32_t i = 0; while (A->ls[i] == B->ls[i]) i++;
        fprintf(stderr, "0x%X trial %ld: local store differs first at 0x%05X (%02X vs %02X), r3 %X r4 %X r5 %X r6 %X\n", s_addr[w], trial, i, A->ls[i], B->ls[i],
                R->gpr[3]._u32[0], R->gpr[4]._u32[0], R->gpr[5]._u32[0], R->gpr[6]._u32[0]);
        ok = 0;
    }
    if (A->pc != B->pc || A->tramp_owner != B->tramp_owner) { fprintf(stderr, "0x%X trial %ld: pc %X/%X\n", s_addr[w], trial, (unsigned)A->pc, (unsigned)B->pc); ok = 0; }
    if (memcmp(&A->gpr[3], &B->gpr[3], w == 2 || w == 4 ? 4 : 16)) {
        fprintf(stderr, "0x%X trial %ld: r3 %08X %08X %08X %08X vs %08X %08X %08X %08X\n", s_addr[w], trial,
                A->gpr[3]._u32[0], A->gpr[3]._u32[1], A->gpr[3]._u32[2], A->gpr[3]._u32[3],
                B->gpr[3]._u32[0], B->gpr[3]._u32[1], B->gpr[3]._u32[2], B->gpr[3]._u32[3]);
        ok = 0;
    }
    /* the registers a function has to leave alone */
    if (memcmp(&A->gpr[80], &B->gpr[80], 48 * 16) || memcmp(&A->gpr[0], &B->gpr[0], 32)) { fprintf(stderr, "0x%X trial %ld: a saved register differs\n", s_addr[w], trial); ok = 0; }
    if (!ok && ++s_fail > 10) { fprintf(stderr, "too many failures\n"); exit(1); }
}

/* an address for len bytes; now and then right at the end of the local store, or past it */
static uint32_t rblock(uint32_t len, uint32_t step)
{
    if (rndn(60) == 0) return (SPU_LS_SIZE - rndn(2 * len)) & ~(step - 1) & SPU_LS_MASK;
    return (0xD000 + rndn(SPU_LS_SIZE - 0xD000 - len)) & ~(step - 1);
}
/* the same, clear of [b, b + m); in one of 12 the two overlap */
static uint32_t rclear(uint32_t len, uint32_t step, uint32_t b, uint32_t m)
{
    if (rndn(12) == 0) return (b + rndn(m + len) - len) & ~(step - 1) & SPU_LS_MASK;
    for (int i = 0; i < 1000; i++) { const uint32_t a = rblock(len, step); if (a + len <= b || b + m <= a) return a; }
    return rblock(len, step);
}
static uint32_t high(uint32_t a) { return rndn(8) == 0 ? a | (rnd32() & 0xFFFC0000u) : a; }     /* bits past the local store are masked off */

/* A number with an exponent of 255. Which of two different NaNs a sum hands on is up to the compiler and the assembler (they
 * swap the operands as they like), in the lifted code too, so there is only one, and no -inf to make another. Built with -O0
 * nothing is swapped: -DANY_NAN allows them all. */
static uint32_t e255(uint32_t v)
{
#if defined(ANY_NAN)
    return v;
#else
    return (v & 0x7F800000u) != 0x7F800000u ? v : v & 1u ? 0x7FFFFFFFu : 0x7F800000u;
#endif
}
/* numbers of a scene: some equal, some zero, some tiny; kind 1: one huge or not a number now and then, 2: any bits,
 * 3: only the numbers at which float formats turn a corner, 4: those that every machine can hold */
static uint32_t rfloat(int kind, float size)
{
    if (kind == 2) return e255(rnd32());
    if (kind >= 3) {
        static const uint32_t c[16] = { 0, 0x3F800000u, 0x3F800000u, 0x40000000u, 0x00800000u, 0x00000001u, 0x7F7FFFFFu, 0x7F7FFFFFu, 0x20000000u, 0x5E800000u, 0x7F000000u, 0x7F000000u,
                                        0x7F800000u, 0x7F800000u, 0x7FFFFFFFu, 0x7FFFFFFFu };
        const uint32_t v = c[rndn(kind == 3 ? 16 : 12)];          /* 4: none with an exponent of 255 */
        return e255(v | (rnd() & 0x80000000u));
    }
    const uint32_t k = rndn(kind == 1 ? 60 : 24);
    if (k == 0 && kind == 1) return e255((rnd() & 0x80000000u) | (0x5B000000u + rndn(0x25000000u)));
    if (k == 1) return rndn(2) ? 0x80000000u : 0u;
    if (k == 2) return (rnd32() & 0x80000000u) | rndn(0x01800000u);
    if (k < 6) return fbits((float)(int32_t)rndn(5) - 2.0f);
    return fbits((float)(int32_t)(rnd32() & 0xFFFFFu) / 1048576.0f * size * (rndn(2) ? 1.0f : -1.0f));
}

static double get(uint32_t a) { const uint8_t* p = ls0 + a; const uint32_t u = (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; float f; memcpy(&f, &u, 4); return f; }
static double mag(double v) { return v < 0 ? -v : v; }
/* a box's half size changed so that it just touches, along one axis: the last bit of the sums then decides */
static void touch(int w, uint32_t box, uint32_t at, uint32_t n)
{
    double c[3], h[3], s[10];
    const uint32_t b = box + 96 * (n >> 2) + 4 * (n & 3);
    for (uint32_t i = 0; i < 3; i++) { c[i] = get(b + 16 * i); h[i] = get(b + 48 + 16 * i); }
    for (uint32_t i = 0; i < 10; i++) s[i] = get(at + 0x100 + 16 * i + 4 * (n & 3));
    const int i = (int)rndn(3), j = (i + 1) % 3, k = (i + 2) % 3;
    double v;
    if (w == 7) {
        double left = s[9] * s[9];
        for (int m = 0; m < 3; m++) if (m != i) { const double d = mag(c[m] - s[m]) - h[m]; if (d > 0) left -= d * d; }
        if (!(left > 0)) return;
        v = mag(c[i] - s[i]) - __builtin_sqrt(left);
    } else {
        const double t = w == 5 ? s[9] : 0;
        if (rndn(4) == 0) v = mag(s[i] - c[i]) - s[6 + i] - t;
        else {                            /* the axis across direction and k: i and j count */
            const double off = mag((s[i] - c[i]) * s[3 + j] - (s[j] - c[j]) * s[3 + i]);
            v = (off - (h[j] + t) * (s[6 + i] + 0.0001)) / (s[6 + j] + 0.0001) - t;
        }
        (void)k;
    }
    if (v > 0 && v < 1e15) put32(ls0, b + 48 + 16 * (uint32_t)i, fbits((float)v));
}

static void setup(int w)
{
    static int fresh;
    if (fresh-- <= 0) { for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4) put32(ls0, i, rnd32()); fresh = 16; }
    else for (int i = 0; i < 2000; i++) put32(ls0, rnd() & (SPU_LS_MASK & ~3u), rnd32());
    for (int i = 0; i < 128; i++) for (int j = 0; j < 4; j++) R->gpr[i]._u32[j] = rnd32();
    R->gpr[0]._u32[0] = 0x4E00;
    R->host_depth = rndn(2);
    R->int_enable = rndn(4) != 0;
    const uint32_t m = 1u << rndn(16);
    R->event_status = rndn(3) ? 0 : m; R->event_mask = rndn(20) == 0 ? m : ~m & rnd32();
    if (s_have_img) {
        memcpy(ls0 + 0x100, s_img, sizeof s_img);
        if (rndn(30) == 0) {              /* a table that is not the one expected */
            static const uint32_t at[4][2] = { { 0xC180, 32 }, { 0xC310, 0x400 }, { 0xC710, 16 }, { 0xC740, 16 } };
            const uint32_t k = rndn(4);
            ls0[at[k][0] + rndn(at[k][1])] ^= (uint8_t)(1u << rndn(8));
        }
    }
#define REG(i, v) (R->gpr[i]._u32[0] = (v))
    if (w == 0) {                         /* cells to numbers */
        const uint32_t n = rndn(20) == 0 ? rndn(1200) : rndn(40), cells = 1 + rndn(rndn(3) ? 200 : 3000), most = rndn(3) ? 6 : 60;
        const uint32_t tab = rblock(4 * cells, rndn(50) ? 4 : 1), list = rclear(2 * n + 2, rndn(50) ? 2 : 1, tab, 4 * cells);
        for (uint32_t i = 0; i < cells; i++) put32(ls0, tab + 4 * i, (rndn(4) ? 0 : rndn(most)) << 24 | (rndn(3) ? 0 : rndn(rndn(10) ? most : 256)) << 16 | (rnd() & 0xFFFFu));
        for (uint32_t i = 0; i < n; i++) put16(ls0, list + 2 * i, rndn(cells));
        REG(4, high(tab)); REG(5, high(list)); REG(6, n); REG(7, rndn(2) ? 0 : 1 + rnd());
        REG(3, high(rclear(rndn(2) ? 200 : 4000, rndn(50) ? 2 : 1, rndn(2) ? tab : list, rndn(2) ? 4 * cells : 2 * n)));
    } else if (w == 1) {                  /* the records of a list */
        const uint32_t n = rndn(20) == 0 ? rndn(1300) : rndn(150), recs = 1 + rndn(1500);
        const uint32_t from = rblock(32 * recs, rndn(50) ? 16 : 4), list = rclear(2 * n + 2, rndn(50) ? 2 : 1, from, 32 * recs);
        for (uint32_t i = 0; i < n; i++) put16(ls0, list + 2 * i, rndn(recs));
        REG(4, high(from)); REG(5, high(list)); REG(6, n);
        REG(3, high(rclear(32 * n, rndn(50) ? 16 : 4, rndn(2) ? from : list, rndn(2) ? 32 * recs : 2 * n)));
    } else if (w == 2) {                  /* counts of set bits */
        const uint32_t n = rndn(20) == 0 ? rndn(300) : rndn(6), most = rndn(10) ? 400 : 3000;
        const uint32_t len = rblock(2 * n + 2, rndn(50) ? 2 : 1);
        for (uint32_t i = 0; i < n; i++) put16(ls0, len + 2 * i, rndn(5) ? rndn(n > 20 ? 60 : most) : 0);
        REG(4, high(len)); REG(6, n);
        REG(3, high(rndn(4) ? len : rndn(3) ? rblock(2 * n + 2, 2) : (len + rndn(4 * n + 4) - 2 * n) & ~1u));
        REG(5, high(rclear(most / 4, 1, len, 2 * n)));
    } else if (w == 3) {                  /* records to vectors */
        const uint32_t n = rndn(20) == 0 ? rndn(5000) : rndn(150);
        REG(3, high(rblock(32 * n + 128, rndn(50) ? 16 : 4))); REG(4, n);
    } else if (w == 4) {                  /* packing */
        const uint32_t n = rndn(20) == 0 ? rndn(6000) : rndn(140), in = rblock(2 * n + 32, rndn(50) ? 16 : 2);
        REG(4, high(in)); REG(6, n);
        const uint32_t out = rndn(2) ? in : rndn(4) == 0 ? (in - rndn(300)) & ~1u : rclear(2 * n + 48, rndn(50) ? 2 : 1, in, 2 * n + 32);
        REG(3, high(out));
        const uint32_t map = rclear(n / 8 + 1, 1, out & SPU_LS_MASK, 2 * n + 48);
        const uint32_t dense = rndn(4);
        for (uint32_t i = 0; i < n / 8 + 1; i++) if (dense != 3) ls0[(map + i) & SPU_LS_MASK] = dense == 0 ? 0 : dense == 1 ? 255 : (uint8_t)(rnd() & rnd());
        REG(5, high(map));
        if (rndn(16) == 0 && n) ls0[0xC310 + 4 * ls0[(map + rndn((n + 7) / 8)) & SPU_LS_MASK] + rndn(4)] ^= (uint8_t)(1u << rndn(8));   /* an entry in use that is not the usual one */
    } else {                              /* boxes against a segment or a sphere */
        const uint32_t n = rndn(20) == 0 ? rndn(5000) : rndn(3) ? rndn(150) : rndn(12), len = 24 * ((n + 3) & ~3u);
        const int kind = rndn(4) ? 0 : 1 + (int)rndn(4);
        const float size = rndn(8) ? 30.0f : 1e16f;
        const uint32_t box = rblock(len + 96, rndn(50) ? 16 : 4), at = rclear(0x1A0, rndn(50) ? 16 : 4, box, len);
        for (uint32_t i = 0; i < len; i += 4) put32(ls0, box + i, rfloat(kind, i % 96 < 48 ? size : size / 6) & (i % 96 < 48 || rndn(20) == 0 ? ~0u : 0x7FFFFFFFu));
        if (kind == 4 && len && rndn(4)) put32(ls0, box + 4 * rndn(len / 4), e255(0x7F800000u | (rndn(2) ? rnd32() : 0) | (rnd() & 0x80000000u)));     /* the only one of its call */
        const int skind = kind == 4 && rndn(8) ? 4 : kind == 3 && rndn(4) ? 3 + (int)rndn(2) : rndn(20) ? 0 : 1 + (int)rndn(3);
        for (uint32_t i = 0; i < 10; i++) {
            const uint32_t v = rfloat(skind, i < 3 ? size / 4 : i < 6 ? 1.0f : size / 5) & (i < 6 || (skind >= 3 && rndn(3) == 0) ? ~0u : 0x7FFFFFFFu);
            for (uint32_t j = 0; j < 4; j++) put32(ls0, at + 0x100 + 16 * i + 4 * j, rndn(50) ? v : rfloat(skind, size));
        }
        if (rndn(3) && box + len + 96 <= SPU_LS_SIZE && at + 0x1A0 <= SPU_LS_SIZE && !(box & 15u) && !(at & 15u))
            for (uint32_t i = 0; i < len / 24; i++) if (rndn(4)) touch(w, box, at, i);
        REG(4, high(at)); REG(5, high(box)); REG(6, n); REG(3, high(rclear(n / 8 + 16, rndn(50) ? 16 : 4, box, len)));
    }
#undef REG
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

/* a typical call of each, as counted in the game */
static void typical(int w)
{
    do {
        setup(w);
        R->int_enable = 1; R->event_status = 0; R->host_depth = 1;
        for (int i = 3; i < 8; i++) R->gpr[i]._u32[0] = 0;
        if (s_have_img) memcpy(ls0 + 0x100, s_img, sizeof s_img);
        const uint32_t a = 0x10000, b = 0x20000, c = 0x30000;
        if (w == 0) {
            for (uint32_t i = 0; i < 400; i++) put32(ls0, a + 4 * i, rndn(5) < 2 ? 1 + rndn(12) : 0), ls0[a + 4 * i + 3] = 0, ls0[a + 4 * i] = rndn(5) < 2 ? (uint8_t)(1 + rndn(13)) : 0;
            for (uint32_t i = 0; i < 16; i++) put16(ls0, b + 2 * i, rndn(400));
            R->gpr[3]._u32[0] = c; R->gpr[4]._u32[0] = a; R->gpr[5]._u32[0] = b; R->gpr[6]._u32[0] = 16; R->gpr[7]._u32[0] = 1;
        } else if (w == 1) {
            for (uint32_t i = 0; i < 92; i++) put16(ls0, b + 2 * i, rndn(1000));
            R->gpr[3]._u32[0] = c; R->gpr[4]._u32[0] = a; R->gpr[5]._u32[0] = b; R->gpr[6]._u32[0] = 92;
        } else if (w == 2) {
            put16(ls0, a, 180); put16(ls0, a + 2, 194);
            R->gpr[3]._u32[0] = c; R->gpr[4]._u32[0] = a; R->gpr[5]._u32[0] = b; R->gpr[6]._u32[0] = 2;
        } else if (w == 3) { R->gpr[3]._u32[0] = a; R->gpr[4]._u32[0] = 92; }
        else if (w == 4) { R->gpr[3]._u32[0] = c; R->gpr[4]._u32[0] = a; R->gpr[5]._u32[0] = b; R->gpr[6]._u32[0] = 62; }
        else {
            for (uint32_t i = 0; i < 24 * 92; i += 4) put32(ls0, a + i, fbits((float)(int32_t)(rnd() & 0xFFFF) / 65536.0f * (i % 96 < 48 ? 30.0f : 5.0f)));
            for (uint32_t i = 0; i < 40; i++) put32(ls0, b + 0x100 + 4 * i, fbits((float)(int32_t)(rnd() & 0xFFFF) / 65536.0f * (i < 12 ? 30.0f : 1.0f)));
            R->gpr[3]._u32[0] = c; R->gpr[4]._u32[0] = b; R->gpr[5]._u32[0] = a; R->gpr[6]._u32[0] = 92;
        }
        ctx_setup(A); g_took[w] = 0; go(A, w, 1);
    } while (!g_took[w]);
}

int main(int argc, char** argv)
{
    const long trials = argc > 1 ? atol(argv[1]) : 20000, reps = argc > 3 ? atol(argv[3]) : 0;
    s_rng = 0x9E3779B97F4A7C15ull ^ (uint64_t)(argc > 2 ? atol(argv[2]) : 1);
    MODE();   /* toward zero, flush to zero, denormals are zero: the SPU threads' mode */
    {   /* argument 4 (or broad_image.bin): the job's image from 0x100 on */
        FILE* f = fopen(argc > 4 ? argv[4] : "broad_image.bin", "rb");
        if (f) { s_have_img = fread(s_img, 1, sizeof s_img, f) == sizeof s_img; fclose(f); }
        printf("the job's tables: %s\n", s_have_img ? "read" : "not there (two of the native forms will not run)");
    }
    A = calloc(1, sizeof *A); B = calloc(1, sizeof *B); R = calloc(1, sizeof *R); ls0 = malloc(SPU_LS_SIZE);
    if (!A || !B || !R || !ls0) return 2;
    A->ls = calloc(1, SPU_LS_SIZE); B->ls = calloc(1, SPU_LS_SIZE);
    if (!A->ls || !B->ls) return 2;
    long ran[8] = { 0 }, irqs = 0, wrong = 0;
    for (long t = 0; t < trials; t++) {
        const int w = (int)(t & 7);
        setup(w); ctx_setup(A); ctx_setup(B);
        const int irq = R->int_enable && (R->event_status & R->event_mask);
        go(A, w, 0);
        const long was = g_took[w];
        go(B, w, 1);
        ran[w]++;
        if (irq) { irqs++; if (g_took[w] != was) { wrong++; s_fail++; } }
        same_out(w, t);
    }
    printf("trials %ld (an interrupt waiting in %ld, native ran in %ld of those), failures %ld\n", trials, irqs, wrong, s_fail);
    for (int w = 0; w < 8; w++) {
        printf("  0x%X: native took %ld of %ld\n", s_addr[w], g_took[w], ran[w]);
        if (trials >= 4000 && (s_have_img || (w != 3 && w != 4)) && g_took[w] * 3 < ran[w]) { printf("  0x%X: too few\n", s_addr[w]); s_fail++; }
    }
    printf("  box tests with a number of exponent 255, done with the exact operations: %ld\n", g_took[8]);
    if (reps > 0) for (int w = 0; w < 8; w++) {
        double best[2] = { 1e9, 1e9 };
        typical(w); ctx_setup(A);
        for (int pass = 0; pass < 10; pass++) for (int on = 0; on < 2; on++) {
            const double t0 = now();
            for (long i = 0; i < reps; i++) { memcpy(&A->gpr[2], &R->gpr[2], 6 * 16); go(A, w, on); }
            const double t = (now() - t0) / (double)reps;
            if (t < best[on]) best[on] = t;
        }
        printf("  0x%X, a typical call: lifted %.0f ns, native %.0f ns (x%.1f)\n", s_addr[w], best[0] * 1e9, best[1] * 1e9, best[0] / best[1]);
    }
    return s_fail ? 1 : 0;
}
