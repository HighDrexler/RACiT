/* test_native_mix.c -- checks game/spu/sub_BFD480_04000/racacit_native_mix.h against the lifted loops: random
 * sounds, gains and places, each function run with the NEON passes off and on, then all 128 registers, the 256 KB
 * of local store, pc and the trampoline compared.
 *
 * PC (x86-64, clang, through neon_shim.h), from the Android tree's root:
 *   clang -O2 -march=x86-64-v3 -ffp-contract=off -frounding-math -D__ANDROID__=1 -DSPU_LS_DIAG=0 -DSPU_LS_SEPARATE=1
 *         -DSPU_USE_DISPATCH_MT -DSPU_XF_APPROX -DRACACIT_CULL_SHIM <the module's -I list> game/tests/test_native_mix.c
 * Thor: as test_native_cull.c, without RACACIT_CULL_SHIM.
 * Args: [trials=20000] [seed=1] [bench_reps=0] [the module's image from 0x4000 on = mix_image.bin] */
#if defined(RACACIT_CULL_SHIM)
#include "neon_shim.h"
#endif
static int g_on, g_cnt[5];
#define RACACIT_MIX_SWITCH g_on
#define RACACIT_MIX_COUNT(i) (g_cnt[i]++)
#include "../spu/sub_BFD480_04000/spu_recomp.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

uint32_t g_spu_depth_guard_limit = 0xFFFFFFFFu;
volatile int g_spu_direct = 0;
int g_spu_tr_active = 0;
volatile long g_spu_xf_exact[8];
int g_spu_xf_stats_on = 0;
static void die(const char* what) { fprintf(stderr, "unexpected call: %s\n", what); exit(3); }
void spu_cold_entry_note(const char* region, uint32_t entry) { (void)region; (void)entry; }
void spu_depth_guard(spu_context* ctx) { (void)ctx; }
void spu_drain_call_full(spu_context* ctx, uint32_t pc) { (void)ctx; (void)pc; die("spu_drain_call_full"); }
void spu_halt(spu_context* ctx) { (void)ctx; die("spu_halt"); }
/* the way out of the function under test, and the lifted resampler's jump back to its loop when an interrupt waits */
void spu_indirect_branch(spu_context* ctx) { if (ctx->pc == 0x4980) g_spu_trampoline_fn = sub_BFD480_04000_spu_func_00004980; else if (ctx->pc != 0xF30) die("spu_indirect_branch"); }
/* f and every transfer after it, as the drain loop does it but with the waiting interrupt never taken */
static void go(void (*f)(spu_context*), spu_context* ctx)
{
    for (;;) {
        g_spu_trampoline_fn = NULL;
        f(ctx);
        f = g_spu_trampoline_fn;
        if (!f || (f == spu_indirect_branch && ctx->pc == 0xF30)) return;
    }
}
uint32_t spu_rchcnt(spu_context* ctx, uint32_t ch) { (void)ctx; (void)ch; die("spu_rchcnt"); return 0; }
u128 (spu_rdch)(spu_context* ctx, uint32_t ch) { (void)ctx; (void)ch; die("spu_rdch"); u128 z = {0}; return z; }
void spu_register_function(uint32_t addr, void (*fn)(spu_context*)) { (void)addr; (void)fn; }
void spu_stop(spu_context* ctx) { (void)ctx; die("spu_stop"); }
void (spu_wrch)(spu_context* ctx, uint32_t ch, u128 v) { (void)ctx; (void)ch; (void)v; die("spu_wrch"); }
void (spu_wrch_go)(spu_context* ctx, uint32_t ch, u128 v) { (void)ctx; (void)ch; (void)v; die("spu_wrch_go"); }

static uint64_t s_rng = 1;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 16); }
static uint32_t rndn(uint32_t n) { return n ? rnd() % n : 0; }
static void put32(uint8_t* ls, uint32_t a, uint32_t v) { a &= SPU_LS_MASK; ls[a] = v >> 24; ls[a + 1] = v >> 16; ls[a + 2] = v >> 8; ls[a + 3] = v; }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float unit(void) { return (float)(int32_t)(rnd() & 0xFFFFFF) / 16777216.0f; }
static uint8_t s_img[0x10000];
static uint8_t* ls0;
static spu_context *A, *B, *R;
static const char* const s_fn[4] = { "4B80 split", "4C80 join", "5200 mix", "4800 resample" };
static void (*const s_f[4])(spu_context*) = { sub_BFD480_04000_spu_func_00004B80, sub_BFD480_04000_spu_func_00004C80,
                                              sub_BFD480_04000_spu_func_00005200, sub_BFD480_04000_spu_func_00004800 };
/* len bytes off the module (0x4000 .. 0x13FFF) */
static uint32_t place(uint32_t len, uint32_t step)
{
    for (;;) {
        const uint32_t a = rndn(SPU_LS_SIZE - len - 64) & ~(step - 1);
        if (a + len + 64 <= 0x4000 || a >= 0x14000) return a;
    }
}
static void setup(int f, int plain)
{
    const int any = !plain && rndn(4) == 0;                    /* any bits among the sounds */
    for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4)
        put32(ls0, i, any && rndn(8) == 0 ? rnd() ^ (rnd() << 16) : fbits((unit() - 0.5f) * 3.0f));
    memcpy(ls0 + 0x4000, s_img, sizeof s_img);
    if (!plain && rndn(30) == 0) {                             /* a constant of the module is another one */
        static const uint32_t rg[3][2] = { { 0x11510, 0xD0 }, { 0x11640, 0x100 }, { 0x104F0, 0x20 } };
        const uint32_t k = rndn(3);
        ls0[rg[k][0] + rndn(rg[k][1])] ^= (uint8_t)(1u << rndn(8));
    }
    for (int i = 0; i < 128; i++) for (int j = 0; j < 4; j++) R->gpr[i]._u32[j] = rnd() ^ (rnd() << 16);
    R->gpr[0]._u32[0] = 0xF30;
    R->host_depth = plain ? 1 : rndn(2);
    R->int_enable = rndn(4) != 0;                              /* on in the game most of the time (the first version of this test: 1 in 40) */
    R->event_status = plain ? 0 : 1u << rndn(12);              /* one waits in about 1 of 12 */
    R->event_mask = rndn(2) ? 0 : 1u << rndn(12) | 1u << rndn(12);
    const int wild = !plain && rndn(8) == 0;                   /* places that overlap or wrap */
    const uint32_t cnt = plain ? 256 : 8 * (1 + rndn(rndn(4) == 0 ? 256 : 48));
#define P(len, step) (wild ? rndn(SPU_LS_SIZE) & ~((step) - 1) : place(len, step))
    u128* g = R->gpr;
    if (f == 0 || f == 1) {
        const uint32_t s = f == 0 ? 3 : 7, d = f == 0 ? 4 : 3;
        const uint32_t near = P(16 * cnt, 16);
        g[s]._u32[0] = wild && rndn(2) ? near : P(16 * cnt, 16);
        for (uint32_t i = 0; i < 4; i++) g[d + i]._u32[0] = wild && rndn(2) ? near + rndn(32 * cnt) : P(4 * cnt, 16);
        g[8]._u32[0] = cnt + (plain ? 0 : rndn(4));
    } else if (f == 2) {                                       /* r3 from, r4 to, r5 count, r6 gain, r7 step */
        const uint32_t c = 16 * (1 + cnt / 16);
        const uint32_t near = P(8 * c, 16);
        g[3]._u32[0] = wild && rndn(2) ? near : P(4 * c + 64, 16);
        g[4]._u32[0] = wild && rndn(2) ? near + rndn(8 * c) : P(4 * c + 64, 16);
        g[5]._u32[0] = c; g[5]._u32[1] = g[5]._u32[2] = g[5]._u32[3] = 0;
        g[6]._u32[0] = any && rndn(4) == 0 ? rnd() ^ (rnd() << 16) : fbits(unit());
        g[7]._u32[0] = any && rndn(4) == 0 ? rnd() ^ (rnd() << 16) : fbits((unit() - 0.5f) / 256.0f);
    } else {                                                   /* r3 -> step, phase; r4 from, r5 to, r6 count */
        const float step = plain ? 1.08843f : (rndn(3) == 0 ? unit() * 4.0f : 0.5f + unit()), ph = 3.0f + unit() * (rndn(2) ? 1.0f : 30.0f);
        const uint32_t len = 4 * (uint32_t)((float)(cnt + 16) * step + ph + 8.0f);
        const uint32_t st = place(16, 16), in = P(len, 4);
        g[3]._u32[0] = st;
        put32(ls0, st, any && rndn(8) == 0 ? rnd() ^ (rnd() << 16) : fbits(step));
        put32(ls0, st + 4, any && rndn(8) == 0 ? rnd() ^ (rnd() << 16) : fbits(ph));
        g[4]._u32[0] = in;
        g[5]._u32[0] = wild && rndn(2) ? in + rndn(len) : P(4 * cnt, 16);
        for (int j = 0; j < 4; j++) g[6]._u32[j] = cnt;
    }
}
static void start(spu_context* x)
{
    memcpy(x->gpr, R->gpr, sizeof x->gpr);
    memcpy(x->ls_store, ls0, SPU_LS_SIZE);
    x->ls = x->ls_store;
    x->pc = 0x12345; x->tramp_fn = NULL;
    x->host_depth = R->host_depth; x->int_enable = R->int_enable;
    x->event_status = R->event_status; x->event_mask = R->event_mask;
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(int argc, char** argv)
{
    const long trials = argc > 1 ? atol(argv[1]) : 20000, reps = argc > 3 ? atol(argv[3]) : 0;
    s_rng = 0x9E3779B97F4A7C15ull ^ (uint64_t)(argc > 2 ? atol(argv[2]) : 1);
#if defined(__aarch64__)
    __asm__ volatile("msr fpcr, %0" :: "r"((uint64_t)SPU_FPCR_RZFZ));
#else
    _mm_setcsr(0xFFC0u);
#endif
    FILE* f = fopen(argc > 4 ? argv[4] : "mix_image.bin", "rb");
    if (!f || fread(s_img, 1, sizeof s_img, f) != sizeof s_img) { fprintf(stderr, "no module image\n"); return 2; }
    fclose(f);
    A = calloc(1, sizeof *A); B = calloc(1, sizeof *B); R = calloc(1, sizeof *R); ls0 = malloc(SPU_LS_SIZE);
    if (!A || !B || !R || !ls0) return 2;
    long fail = 0, irqs = 0, on = 0, ran[4] = {0}, took[4] = {0};   /* took: with interrupts enabled */
    for (long t = 0; t < trials && fail < 10; t++) {
        const int k = (int)(t & 3);
        setup(k, 0);
        start(A); start(B);
        const int before = g_cnt[k], waits = R->int_enable && (R->event_status & R->event_mask);
        g_on = 0; go(s_f[k], A);
        g_on = 1; go(s_f[k], B);
        ran[k]++; on += R->int_enable != 0; took[k] += R->int_enable && g_cnt[k] != before;
        int bad = memcmp(A->ls_store, B->ls_store, SPU_LS_SIZE) ? 1 : 0;
        if (A->pc != B->pc || A->tramp_fn != B->tramp_fn) bad |= 2;
        int r = 0;
        while (r < 128 && !memcmp(&A->gpr[r], &B->gpr[r], 16)) r++;
        if (r < 128) bad |= 4;
        irqs += k == 3 && waits;
        if (k == 3 && waits && g_cnt[3] != before) { fail++; fprintf(stderr, "trial %ld: the resampler ran past a waiting interrupt\n", t); }
        if (bad) { fail++; fprintf(stderr, "%s trial %ld: differs:%s%s%s (register %d)\n", s_fn[k], t, bad & 1 ? " local store" : "", bad & 2 ? " pc" : "", bad & 4 ? " registers" : "", r); }
    }
    printf("trials %ld, failures %ld; NEON passes used in: split %d of %ld, join %d of %ld, mix %d of %ld, resample %d of %ld (%d with operand checks)\n",
           ran[0] + ran[1] + ran[2] + ran[3], fail, g_cnt[0], ran[0], g_cnt[1], ran[1], g_cnt[2], ran[2], g_cnt[3], ran[3], g_cnt[4]);
    printf("interrupts enabled in %ld; NEON passes used in: split %ld, join %ld, mix %ld, resample %ld of those; an interrupt waited in %ld resamples\n", on, took[0], took[1], took[2], took[3], irqs);
    for (int k = 0; k < 4; k++) if (trials > 400 && took[k] < ran[k] / 4) { printf("%s: hardly ever used with interrupts enabled, as they are in the game\n", s_fn[k]); fail++; }
    for (int k = 0; reps && k < 4; k++) {
        double t[2];
        setup(k, 1); start(A);
        for (g_on = 0; g_on < 2; g_on++) {
            const double t0 = now();
            for (long i = 0; i < reps; i++) { memcpy(A->gpr, R->gpr, sizeof A->gpr); if (k == 3) memcpy(A->ls_store + R->gpr[3]._u32[0], ls0 + R->gpr[3]._u32[0], 16); s_f[k](A); }
            t[g_on] = now() - t0;
        }
        printf("%s, 256 samples: lifted %.3f us, NEON %.3f us (x%.2f)\n", s_fn[k], t[0] / reps * 1e6, t[1] / reps * 1e6, t[0] / t[1]);
    }
    return fail ? 1 : 0;
}
