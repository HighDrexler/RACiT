/* test_native_rand.c -- checks game/spu/job_B68E80/racacit_native_rand.h (the random numbers of job_B68E80) against the lifted
 * code: random seeds, tables, places and stacks, each function run with the native forms off and on, then all 256 KB of
 * local store, pc, the trampoline, r3 and the registers a function has to leave alone compared. Interrupts are on most of
 * the time, as in the game, and now and then one is waiting. The numbers from seed 5489 are also held against the
 * published ones of MT19937.
 *
 * The PC session's test (rac-acit, tests/test_native_rand.c) for the Android tree. Built as test_native_mix.c, on the PC through
 * neon_shim.h (RACACIT_CULL_SHIM) or for the device without it, with the include path of game/spu/job_B68E80.
 * Args: [trials=20000] [seed=1] [bench_reps=0] */
#if defined(RACACIT_CULL_SHIM)
#include "neon_shim.h"
#endif
static int g_on;
static long g_took[2];
#define RACACIT_RAND_SWITCH g_on
#define RACACIT_RAND_COUNT(i) (g_took[i]++)
#include "../spu/job_B68E80/spu_recomp.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The runtime symbols the module references; none is reached by the functions under test. */
uint32_t g_spu_depth_guard_limit = 0xFFFFFFFFu;
volatile int g_spu_direct = 1;       /* as in the game: a call that has come back is done */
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
void (spu_img_restore)(spu_context* ctx, int32_t id) { if ((int32_t)ctx->image_id != id) die("spu_img_restore"); }   /* after a call: still the same module */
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

static spu_context *A, *B, *R;
static uint8_t* ls0;
static const uint32_t s_addr[2] = { 0x1AA48, 0x1A518 };
static void (*const s_fn[2])(spu_context*) = { job_B68E80_spu_func_0001AA48, job_B68E80_spu_func_0001A518 };
static uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void ctx_setup(spu_context* x)
{
    memcpy(x->gpr, R->gpr, sizeof x->gpr);
    memcpy(x->ls, ls0, SPU_LS_SIZE);
    x->pc = 0x12345; x->tramp_owner = 0;
    x->host_depth = R->host_depth; x->int_enable = R->int_enable;
    x->event_status = R->event_status; x->event_mask = R->event_mask;
}
static void go(spu_context* ctx, int w, int on)
{
    g_on = on; g_spu_trampoline_fn = NULL;
    s_fn[w](ctx);
    ctx->tramp_owner = (uintptr_t)g_spu_trampoline_fn;
}
static long s_fail;
static void same_out(int w, long trial)
{
    int ok = 1;
    if (memcmp(A->ls, B->ls, SPU_LS_SIZE)) {
        uint32_t i = 0; while (A->ls[i] == B->ls[i]) i++;
        fprintf(stderr, "0x%X trial %ld: local store differs first at 0x%05X (%02X vs %02X)\n", s_addr[w], trial, i, A->ls[i], B->ls[i]); ok = 0;
    }
    if (A->pc != B->pc || A->tramp_owner != B->tramp_owner) { fprintf(stderr, "0x%X trial %ld: pc %X/%X\n", s_addr[w], trial, (unsigned)A->pc, (unsigned)B->pc); ok = 0; }
    if (memcmp(&A->gpr[3], &B->gpr[3], 16)) { fprintf(stderr, "0x%X trial %ld: r3 %08X vs %08X\n", s_addr[w], trial, A->gpr[3]._u32[0], B->gpr[3]._u32[0]); ok = 0; }
    if (memcmp(&A->gpr[80], &B->gpr[80], 48 * 16) || memcmp(&A->gpr[0], &B->gpr[0], 32)) { fprintf(stderr, "0x%X trial %ld: a saved register differs\n", s_addr[w], trial); ok = 0; }
    if (!ok && ++s_fail > 10) { fprintf(stderr, "too many failures\n"); exit(1); }
}
static void setup(int w)
{
    static int fresh;
    if (fresh-- <= 0) { for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4) put32(ls0, i, rnd32()); fresh = 64; }
    else for (int i = 0; i < 300; i++) put32(ls0, rndn(3) ? 0x1E580 + 4 * rndn(628) : rnd() & (SPU_LS_MASK & ~3u), rndn(4) ? rnd32() : rndn(2) ? 0 : 0xFFFFFFFFu);
    for (int i = 0; i < 128; i++) for (int j = 0; j < 4; j++) R->gpr[i]._u32[j] = rnd32();
    for (uint32_t i = 0; i < 16; i++) { ls0[0x1DC40 + i] = (uint8_t)(i + 4); ls0[0x1D6B0 + i] = (uint8_t)(i < 12 ? i : i + 4); }
    if (rndn(40) == 0) ls0[(rndn(2) ? 0x1DC40 : 0x1D6B0) + rndn(16)] ^= (uint8_t)(1u << rndn(5));      /* a table that is not the one expected */
    R->gpr[0]._u32[0] = 0x19E64;
    R->gpr[1]._u32[0] = rndn(20) ? 0x30000 + 16 * rndn(0xF00) : rndn(2) ? 0x1D000 + 16 * rndn(0x600) : rnd32();
    R->host_depth = rndn(2);
    R->int_enable = rndn(4) != 0;
    const uint32_t m = 1u << rndn(16);
    R->event_status = rndn(3) ? 0 : m; R->event_mask = rndn(20) == 0 ? m : ~m & rnd32();
    if (w == 1) put32(ls0, 0x1EF40, rndn(3) ? rndn(624) : rndn(3) ? 624 : rndn(2) ? 625 + rndn(3) : rnd32());
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(int argc, char** argv)
{
    const long trials = argc > 1 ? atol(argv[1]) : 20000, reps = argc > 3 ? atol(argv[3]) : 0;
    s_rng = 0x9E3779B97F4A7C15ull ^ (uint64_t)(argc > 2 ? atol(argv[2]) : 1);
    MODE();
    A = calloc(1, sizeof *A); B = calloc(1, sizeof *B); R = calloc(1, sizeof *R); ls0 = malloc(SPU_LS_SIZE);
    if (!A || !B || !R || !ls0) return 2;
    A->ls = calloc(1, SPU_LS_SIZE); B->ls = calloc(1, SPU_LS_SIZE);
    if (!A->ls || !B->ls) return 2;
    {   /* MT19937 from its usual seed: the first four numbers and the 10,000th are published */
        do setup(0); while (R->int_enable || R->gpr[1]._u32[0] < 0x30000 || R->gpr[1]._u32[0] >= 0x3F000 || ls0[0x1DC40] != 4);
        for (uint32_t i = 0; i < 16; i++) { ls0[0x1DC40 + i] = (uint8_t)(i + 4); ls0[0x1D6B0 + i] = (uint8_t)(i < 12 ? i : i + 4); }
        R->gpr[3]._u32[0] = 5489; R->host_depth = 1; ctx_setup(A); go(A, 0, 1);
        static const uint32_t known[4] = { 3499211612u, 581869302u, 3890346734u, 3586334585u };
        for (uint32_t i = 0; i < 4; i++) if (get32(A->ls + 0x22050 + 4 * i) != known[i]) { fprintf(stderr, "number %u is wrong\n", i + 1); s_fail++; }
        for (int i = 5; i <= 10000; i++) go(A, 1, 1);
        if (A->gpr[3]._u32[0] != 4123659995u) { fprintf(stderr, "the 10,000th number is wrong\n"); s_fail++; }
        g_took[0] = g_took[1] = 0;
    }
    long ran[2] = { 0 }, irqs = 0;
    for (long t = 0; t < trials; t++) {
        const int w = (int)(t & 1);
        setup(w); ctx_setup(A); ctx_setup(B);
        const int irq = R->int_enable && (R->event_status & R->event_mask);
        go(A, w, 0);
        const long was = g_took[w];
        go(B, w, 1);
        ran[w]++;
        if (irq) { irqs++; if (g_took[w] != was) { fprintf(stderr, "ran with an interrupt waiting\n"); s_fail++; } }
        same_out(w, t);
    }
    printf("trials %ld (an interrupt waiting in %ld), failures %ld\n", trials, irqs, s_fail);
    for (int w = 0; w < 2; w++) {
        printf("  0x%X: native took %ld of %ld\n", s_addr[w], g_took[w], ran[w]);
        if (trials >= 4000 && g_took[w] * 3 < ran[w]) { printf("  too few\n"); s_fail++; }
    }
    if (reps > 0) for (int w = 0; w < 2; w++) {
        double best[2] = { 1e9, 1e9 };
        do { setup(w); R->event_status = 0; R->host_depth = 1; if (w) put32(ls0, 0x1EF40, 5); ctx_setup(A); g_took[w] = 0; go(A, w, 1); } while (!g_took[w]);
        for (int pass = 0; pass < 10; pass++) for (int on = 0; on < 2; on++) {
            const double t0 = now();
            for (long i = 0; i < reps; i++) { A->gpr[3] = R->gpr[3]; go(A, w, on); }
            const double t = (now() - t0) / (double)reps;
            if (t < best[on]) best[on] = t;
        }
        printf("  0x%X, a call: lifted %.0f ns, native %.0f ns (x%.1f)\n", s_addr[w], best[0] * 1e9, best[1] * 1e9, best[0] / best[1]);
    }
    return s_fail ? 1 : 0;
}
