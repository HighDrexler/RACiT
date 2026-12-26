/* test_native_coll.c -- checks game/spu_native/racacit_native_coll.h against the lifted loops of job_B8A980 it stands in
 * for: random points, boxes, triangles and places, each function run twice through its own entry, with the native forms
 * off and on, then all 256 KB of local store, pc, the trampoline and r3 compared. The output of 0x380 is often put so
 * close to what it reads that only the dropped triangles make it fit, or not. Now and then an interrupt is waiting: the
 * native forms have to step aside. Also times both forms on typical calls.
 *
 * Built as tests/test_native_mix.c, with the include path of game/spu/job_B8A980.
 * Args: [trials=20000] [seed=1] [bench_reps=0] [the job's image from 0x100 on = coll_image.bin] */
static int g_on;
static long g_took[2];
#define RACACIT_COLL_SWITCH g_on
#define RACACIT_COLL_COUNT(i) (g_took[i]++)
#include "spu/job_B8A980/spu_recomp.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The runtime symbols the module references; none is reached by the functions under test. */
uint32_t g_spu_depth_guard_limit = 0xFFFFFFFFu;
volatile int g_spu_direct = 0;
int g_spu_tr_active = 0;
SPU_THREAD_LOCAL void (*g_spu_trampoline_fn)(spu_context*);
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
DIE(spu_wrch_cmd, (spu_context* ctx, uint32_t v))
DIE(spu_wrch_tagupd, (spu_context* ctx, uint32_t v))
DIE(spu_indirect_branch, (spu_context* ctx))

static uint64_t s_rng = 1;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 16); }
static uint32_t rndn(uint32_t n) { return n ? rnd() % n : 0; }
static uint32_t rnd32(void) { return rnd() ^ (rnd() << 16); }
static void put32(uint8_t* ls, uint32_t a, uint32_t v) { a &= SPU_LS_MASK; ls[a] = v >> 24; ls[a + 1] = v >> 16; ls[a + 2] = v >> 8; ls[a + 3] = v; }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float unbits(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static spu_context *A, *B, *R;
static uint8_t *ls0, s_img[0x11000 - 0x100];
static const uint32_t s_addr[2] = { 0x120, 0x380 };
static void (*const s_fn[2])(spu_context*) = { job_B8A980_spu_func_00000120, job_B8A980_spu_func_00000380 };

static void ctx_setup(spu_context* x)
{
    memcpy(x->gpr, R->gpr, sizeof x->gpr);
    memcpy(x->ls, ls0, SPU_LS_SIZE);
    x->pc = 0x12345; x->tramp_owner = 0;
    x->host_depth = R->host_depth; x->int_enable = R->int_enable;
    x->event_status = R->event_status; x->event_mask = R->event_mask;
}
/* the function with whatever it jumps to; an interrupt waiting stops it at the first check */
static void go(spu_context* x, int w, int on)
{
    const int irq = x->int_enable && (x->event_status & x->event_mask);
    g_on = on; g_spu_trampoline_fn = NULL;
    s_fn[w](x);
    while (!irq && g_spu_trampoline_fn && g_spu_trampoline_fn != spu_indirect_branch) {
        void (*f)(spu_context*) = g_spu_trampoline_fn; g_spu_trampoline_fn = NULL; f(x);
    }
    x->tramp_owner = (uintptr_t)g_spu_trampoline_fn;
}

static long s_fail;
static void same_out(int w, long trial)
{
    int ok = 1;
    if (memcmp(A->ls, B->ls, SPU_LS_SIZE)) {
        uint32_t i = 0; while (A->ls[i] == B->ls[i]) i++;
        fprintf(stderr, "0x%X trial %ld: local store differs first at 0x%05X (%02X vs %02X), r3 %X r4 %X r5 %X r6 %X r7 %X\n", s_addr[w], trial, i, A->ls[i], B->ls[i],
                R->gpr[3]._u32[0], R->gpr[4]._u32[0], R->gpr[5]._u32[0], R->gpr[6]._u32[0], R->gpr[7]._u32[0]);
        ok = 0;
    }
    if (A->pc != B->pc || A->tramp_owner != B->tramp_owner) { fprintf(stderr, "0x%X trial %ld: pc %X/%X\n", s_addr[w], trial, (unsigned)A->pc, (unsigned)B->pc); ok = 0; }
    if (memcmp(&A->gpr[3], &B->gpr[3], 16)) { fprintf(stderr, "0x%X trial %ld: r3 %08X vs %08X\n", s_addr[w], trial, A->gpr[3]._u32[0], B->gpr[3]._u32[0]); ok = 0; }
    /* the registers a function has to leave alone */
    if (memcmp(&A->gpr[80], &B->gpr[80], 48 * 16) || memcmp(&A->gpr[0], &B->gpr[0], 32)) { fprintf(stderr, "0x%X trial %ld: a saved register differs\n", s_addr[w], trial); ok = 0; }
    if (!ok && ++s_fail > 10) { fprintf(stderr, "too many failures\n"); exit(1); }
}

#define FREE 0x11000u                     /* the job's image ends here */
static uint32_t rblock(uint32_t len, uint32_t step)
{
    if (rndn(60) == 0) return (SPU_LS_SIZE - rndn(2 * len)) & ~(step - 1) & SPU_LS_MASK;
    return (FREE + rndn(SPU_LS_SIZE - FREE - len)) & ~(step - 1);
}
static uint32_t rclear(uint32_t len, uint32_t step, uint32_t b, uint32_t m)
{
    if (rndn(12) == 0) return (b + rndn(m + len) - len) & ~(step - 1) & SPU_LS_MASK;
    for (int i = 0; i < 1000; i++) { const uint32_t a = rblock(len, step); if (a + len <= b || b + m <= a) return a; }
    return rblock(len, step);
}
static uint32_t high(uint32_t a) { return rndn(8) == 0 ? a | (rnd32() & 0xFFFC0000u) : a; }     /* bits past the local store are masked off */
/* kind 0: numbers of a scene; 1: one huge or not a number now and then; 2: any bits */
static uint32_t rfloat(int kind, float size)
{
    if (kind == 2) return rnd32();
    const uint32_t k = rndn(kind == 1 ? 40 : 24);
    if (k == 0 && kind == 1) return (rnd() & 0x80000000u) | (0x5B000000u + rndn(0x25000000u));
    if (k == 1) return rndn(2) ? 0x80000000u : 0u;
    if (k == 2) return (rnd32() & 0x80000000u) | rndn(0x01800000u);
    if (k < 6) return fbits((float)(int32_t)rndn(5) - 2.0f);
    return fbits((float)(int32_t)(rnd32() & 0xFFFFFu) / 1048576.0f * size * (rndn(2) ? 1.0f : -1.0f));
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
    const uint32_t bit = 1u << rndn(16);
    R->event_status = rndn(3) ? 0 : bit; R->event_mask = rndn(20) == 0 ? bit : ~bit & rnd32();
    memcpy(ls0 + 0x100, s_img, sizeof s_img);
    if (rndn(30) == 0) ls0[0x10B00 + rndn(0xC0)] ^= (uint8_t)(1u << rndn(4));       /* a table that is not the one expected */
#define REG(i, v) (R->gpr[i]._u32[0] = (v))
    if (w == 0) {
        const uint32_t n = rndn(20) == 0 ? rndn(1500) : 1 + rndn(120), m = (n + 7) >> 3;
        const uint32_t in = rblock(48 * m, rndn(60) ? 16 : 2), mat = rblock(64, rndn(60) ? 16 : 4);
        const uint32_t out = rndn(4) ? rclear(128 * m, rndn(60) ? 16 : 4, in, 48 * m) : (in - 80 * m + 80 - 16 * rndn(12) + 16 * rndn(4)) & SPU_LS_MASK;
        const int kind = rndn(8) ? 0 : 1 + (int)rndn(2), at0 = rndn(4) == 0;
        const uint32_t few = rndn(3);
        for (uint32_t i = 0; i < 48 * m; i += 4) put32(ls0, in + i, few == 0 ? rnd32() & 0x80038003u : few == 1 ? rnd32() : rnd32() & 0x0FFF0FFFu);
        for (uint32_t i = 0; i < 16; i++) put32(ls0, mat + 4 * i, rndn(5) == 0 && i / 4 != i % 4 && i < 12 ? (rndn(2) ? 0u : 0x80000000u) : rfloat(kind, i < 12 ? 8.0f : at0 ? 0.0f : 300.0f));
        REG(3, high(out)); REG(4, high(in)); REG(5, n); REG(6, high(mat));
        const int bkind = rndn(6) ? 0 : 1 + (int)rndn(2);
        for (int j = 0; j < 4; j++) {
            R->gpr[7]._u32[j] = rfloat(bkind, 400.0f); R->gpr[8]._u32[j] = rfloat(bkind, 400.0f);
            /* a side that goes through a point: the last bit of the sums then decides */
            if (rndn(2) && j < 3) {
                const uint32_t v = in + 48 * rndn(m); const uint32_t half = rndn(4);
                double s = unbits((uint32_t)ls0[(mat + 48 + 4 * j) & SPU_LS_MASK] << 24 | ls0[(mat + 49 + 4 * j) & SPU_LS_MASK] << 16 | ls0[(mat + 50 + 4 * j) & SPU_LS_MASK] << 8 | ls0[(mat + 51 + 4 * j) & SPU_LS_MASK]);
                for (uint32_t i = 0; i < 3; i++) {
                    const uint32_t a = (v + 16 * i + 4 * half) & SPU_LS_MASK, b = (mat + 16 * i + 4 * j) & SPU_LS_MASK;
                    s += (double)((uint32_t)ls0[a] << 24 | ls0[(a + 1) & SPU_LS_MASK] << 16 | ls0[(a + 2) & SPU_LS_MASK] << 8 | ls0[(a + 3) & SPU_LS_MASK]) * 0x1p-26
                       * unbits((uint32_t)ls0[b] << 24 | ls0[(b + 1) & SPU_LS_MASK] << 16 | ls0[(b + 2) & SPU_LS_MASK] << 8 | ls0[(b + 3) & SPU_LS_MASK]);
                }
                if (s > -1e30 && s < 1e30) R->gpr[7 + rndn(2)]._u32[j] = fbits((float)s);
            }
        }
    } else {
        const uint32_t n = rndn(20) == 0 ? rndn(2000) : 1 + rndn(200), m = (n + 3) >> 2, np = 1 + rndn(rndn(4) ? 150 : 512);
        const uint32_t tri = rblock(16 * m, rndn(60) ? 16 : 4), kind = rclear(4 * m + 16, rndn(3) ? 16 : 1, tri, 16 * m), pts = rblock(16 * np, rndn(60) ? 16 : 4);
        const uint32_t out_share = rndn(4), mat_share = 1 + rndn(3), r8 = rnd() & 0x1Fu, r9 = rndn(3) ? 0xFF00FF00u & rnd32() : rnd32();
        for (uint32_t i = 0; i < np; i++) put32(ls0, pts + 16 * i + 12, rndn(4) < out_share ? 0x0F000000u >> 8 * rndn(3) : rndn(20) ? 0 : rnd32());
        for (uint32_t i = 0; i < 4 * m; i++) put32(ls0, tri + 4 * i, (rndn(mat_share) ? rnd() & 31u : 0u) << 27 | rndn(np) << 18 | rndn(np) << 9 | rndn(np));
        /* a triangle passes where the bytes looked at have the first three values and not the last: made likely */
        for (uint32_t i = 0; i < 4 * m + 16; i++) if (rndn(4)) ls0[(kind + i) & SPU_LS_MASK] = (uint8_t)(rndn(5) ? r9 >> 16 & r9 >> 24 : rnd());
        REG(4, high(tri)); REG(5, n); REG(6, high(pts)); REG(7, high(kind));
        REG(8, rndn(3) ? r8 & 0xE0u : r8 | rnd32() << 8 * rndn(3)); REG(9, r9); REG(10, rndn(2) ? 0 : rndn(3) ? 1 : rnd32());
        if (rndn(3)) { REG(8, 0x20u * rndn(64)); REG(9, r9 & 0xFFFFFF00u | (rndn(4) ? ~(r9 >> 8) & 255u & (r9 >> 8 | 1u) : r9 & 255u)); }
        const uint32_t len = 48 * 4 * m;
        const uint32_t before = rndn(3) == 0 ? tri : rndn(2) ? pts : kind & ~15u;
        REG(3, rndn(3) ? rclear(len, rndn(60) ? 16 : 4, rndn(2) ? tri : pts, rndn(2) ? 16 * m : 16 * np)
             : rndn(2) ? (before - 16 * rndn(len / 16 + 4)) & SPU_LS_MASK          /* too close to fit if all are kept */
             : (pts + 16 * np) & SPU_LS_MASK);                                    /* right behind the points, as in the game */
        if (rndn(8) == 0) R->gpr[3]._u32[0] |= rnd32() & 0x00100000u;
    }
#undef REG
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static void typical(int w)
{
    do {
        setup(w);
        R->int_enable = 1; R->event_status = 0; R->host_depth = 1;
        memcpy(ls0 + 0x100, s_img, sizeof s_img);
        const uint32_t a = 0x12000, b = 0x20000, c = 0x30000;
        if (w == 0) {
            for (uint32_t i = 0; i < 16; i++) put32(ls0, b + 4 * i, fbits((float)(int32_t)(rnd() & 0xFFFF) / 65536.0f * 8.0f));
            for (int j = 0; j < 4; j++) { R->gpr[7]._u32[j] = fbits(20.0f); R->gpr[8]._u32[j] = fbits(60.0f); }
            R->gpr[3]._u32[0] = c; R->gpr[4]._u32[0] = a; R->gpr[5]._u32[0] = 96; R->gpr[6]._u32[0] = b;
        } else {
            R->gpr[3]._u32[0] = c; R->gpr[4]._u32[0] = a; R->gpr[5]._u32[0] = 128; R->gpr[6]._u32[0] = b; R->gpr[7]._u32[0] = 0x18000;
        }
        ctx_setup(A); g_took[w] = 0; go(A, w, 1);
    } while (!g_took[w]);
}

int main(int argc, char** argv)
{
    const long trials = argc > 1 ? atol(argv[1]) : 20000, reps = argc > 3 ? atol(argv[3]) : 0;
    s_rng = 0x9E3779B97F4A7C15ull ^ (uint64_t)(argc > 2 ? atol(argv[2]) : 1);
    _mm_setcsr(SPU_MXCSR_RZFZ);   /* toward zero, flush to zero, denormals are zero: the SPU threads' mode */
    spu_xr_rz_g = 1;
    FILE* f = fopen(argc > 4 ? argv[4] : "coll_image.bin", "rb");
    if (!f || fread(s_img, 1, sizeof s_img, f) != sizeof s_img) { fprintf(stderr, "the job's image (coll_image.bin) is not there\n"); return 2; }
    fclose(f);
    A = calloc(1, sizeof *A); B = calloc(1, sizeof *B); R = calloc(1, sizeof *R); ls0 = malloc(SPU_LS_SIZE);
    if (!A || !B || !R || !ls0) return 2;
    A->ls = A->ls_store; B->ls = B->ls_store;
    if (!A->ls || !B->ls) return 2;
    long ran[2] = { 0 }, irqs = 0, wrong = 0, kept = 0, looked = 0, tight = 0;
    for (long t = 0; t < trials; t++) {
        const int w = (int)(t & 1);
        setup(w); ctx_setup(A); ctx_setup(B);
        const int irq = R->int_enable && (R->event_status & R->event_mask);
        go(A, w, 0);
        const long was = g_took[w];
        go(B, w, 1);
        ran[w]++;
        if (irq) { irqs++; if (g_took[w] != was) { wrong++; s_fail++; } }
        if (w && g_took[w] != was) {
            const uint32_t n = (R->gpr[5]._u32[0] + 3) & ~3u, out = R->gpr[3]._u32[0] & SPU_LS_MASK, tri = R->gpr[4]._u32[0] & SPU_LS_MASK, pts = R->gpr[6]._u32[0] & SPU_LS_MASK;
            kept += B->gpr[3]._u32[0]; looked += n; tight += (out < tri && out + 48 * n > tri) || (out < pts && out + 48 * n > pts);
        }
        same_out(w, t);
    }
    printf("trials %ld (an interrupt waiting in %ld, native ran in %ld of those), failures %ld; %ld of %ld triangles kept, %ld runs fitted only because some were dropped\n",
           trials, irqs, wrong, s_fail, kept, looked, tight);
    for (int w = 0; w < 2; w++) {
        printf("  0x%X: native took %ld of %ld\n", s_addr[w], g_took[w], ran[w]);
        if (trials >= 4000 && g_took[w] * 3 < ran[w]) { printf("  0x%X: too few\n", s_addr[w]); s_fail++; }
    }
    if (reps > 0) for (int w = 0; w < 2; w++) {
        double best[2] = { 1e9, 1e9 };
        typical(w); ctx_setup(A);
        for (int pass = 0; pass < 10; pass++) for (int on = 0; on < 2; on++) {
            const double t0 = now();
            for (long i = 0; i < reps; i++) { memcpy(&A->gpr[2], &R->gpr[2], 9 * 16); go(A, w, on); }
            const double t = (now() - t0) / (double)reps;
            if (t < best[on]) best[on] = t;
        }
        printf("  0x%X, a typical call: lifted %.0f ns, native %.0f ns (x%.1f)\n", s_addr[w], best[0] * 1e9, best[1] * 1e9, best[0] / best[1]);
    }
    return s_fail ? 1 : 0;
}
