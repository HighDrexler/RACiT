/* test_native_cull.c -- checks game/spu_native/racacit_native_cull.h against the lifted loops it stands in for: random
 * local stores and registers, each routine run lifted (the region itself) and through its function (native when the
 * checks pass, else the region), then all 256 KB of local store, pc, the trampoline and (0x3D0) all of r3 compared.
 * Also times both forms on a typical batch.
 *
 * Built as tests/test_native_mix.c, with the include path of game/spu/job_AFA200.
 * Args: [trials=20000] [seed=1] [bench_reps=2000] [bytes 0x1A80-0x3D2F of the job's image = cull_tables.bin] */
static int g_tnc_v[2];
#define RACACIT_CULL_COUNT(i) (g_tnc_v[i]++)
#include "spu/job_AFA200/spu_recomp.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The runtime symbols the module references; none is reached by the two routines under test. */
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
static void put32(uint8_t* ls, uint32_t a, uint32_t v) { a &= SPU_LS_MASK; ls[a] = v >> 24; ls[a + 1] = v >> 16; ls[a + 2] = v >> 8; ls[a + 3] = v; }
static void put16(uint8_t* ls, uint32_t a, uint32_t v) { a &= SPU_LS_MASK; ls[a] = v >> 8; ls[a + 1] = v; }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
/* mostly ordinary floats in [-4, 4]; now and then any bits (zeros, denormals, exponent 255) */
static uint32_t rfloat(void)
{
    const uint32_t k = rndn(16);
    if (k == 0) return rnd() ^ (rnd() << 16);
    if (k == 1) return rndn(2) ? 0x80000000u : 0u;
    return fbits(((float)(int32_t)(rnd() & 0xFFFFF) / 131072.0f) * (rndn(2) ? 1.0f : -1.0f));
}

static spu_context *A, *B, *C;
static uint8_t* ls0;
static void ctx_setup(spu_context* x, const spu_context* regs)
{
    memcpy(x->gpr, regs->gpr, sizeof x->gpr);
    memcpy(x->ls, ls0, SPU_LS_SIZE);
    x->pc = 0x12345; x->tramp_owner = 0;
    x->host_depth = regs->host_depth; x->int_enable = regs->int_enable;
    x->event_status = regs->event_status; x->event_mask = regs->event_mask;
}
static void lift_120(spu_context* x) { job_AFA200_spu_region_00000120(x, 0x120u); }
static void lift_3d0(spu_context* x) { job_AFA200_spu_region_000003D0(x, 0x3D0u); }
static void go(spu_context* x, void (*f)(spu_context*)) { g_spu_trampoline_fn = NULL; f(x); x->tramp_owner = (uintptr_t)g_spu_trampoline_fn; }
static long s_fail;
static int same_out(const char* what, long trial, const spu_context* a, const spu_context* b, int cmp_r3)
{
    int ok = 1;
    if (memcmp(a->ls, b->ls, SPU_LS_SIZE)) {
        uint32_t i = 0; while (a->ls[i] == b->ls[i]) i++;
        fprintf(stderr, "%s trial %ld: local store differs first at 0x%05X (%02X vs %02X)\n", what, trial, i, a->ls[i], b->ls[i]);
        ok = 0;
    }
    if (a->pc != b->pc || a->tramp_owner != b->tramp_owner) { fprintf(stderr, "%s trial %ld: pc %X/%X tramp %p/%p\n", what, trial, (unsigned)a->pc, (unsigned)b->pc, (void*)a->tramp_owner, (void*)b->tramp_owner); ok = 0; }
    if (cmp_r3 && memcmp(&a->gpr[3], &b->gpr[3], 16)) {
        fprintf(stderr, "%s trial %ld: r3 %08X %08X %08X %08X vs %08X %08X %08X %08X\n", what, trial,
                a->gpr[3]._u32[0], a->gpr[3]._u32[1], a->gpr[3]._u32[2], a->gpr[3]._u32[3],
                b->gpr[3]._u32[0], b->gpr[3]._u32[1], b->gpr[3]._u32[2], b->gpr[3]._u32[3]);
        ok = 0;
    }
    if (!ok && ++s_fail > 10) { fprintf(stderr, "too many failures\n"); exit(1); }
    return ok;
}
static void regs_random(spu_context* r)
{
    for (int i = 0; i < 128; i++) for (int j = 0; j < 4; j++) r->gpr[i]._u32[j] = rnd() ^ (rnd() << 16);
    r->gpr[0]._u32[0] = 0xF30;
    r->host_depth = rndn(2);
    r->int_enable = rndn(40) == 0;     /* the native path must step aside */
    r->event_status = 0; r->event_mask = 0;
}
static void ls_random(void) { for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4) put32(ls0, i, rnd() ^ (rnd() << 16)); }
/* an address for a block of len bytes, step-aligned, inside the local store */
static int s_have_img;
/* with the job's own tables in place (s_have_img) never on top of them: the native forms look at a few entries only */
static uint32_t rblock(uint32_t len, uint32_t step)
{
    for (;;) {
        const uint32_t a = (0x400 + rndn(SPU_LS_SIZE - 0x800 - len)) & ~(step - 1);
        if (!s_have_img || a >= 0x3D30 || a + len <= 0x1A80) return a;
    }
}

/* the job's own constants (0x1A80-0x3D2F of its image), so that the native forms run; now and then one byte is wrong */
static uint8_t s_img[0x3D30 - 0x1A80];
static void put_tables(void)
{
    if (!s_have_img || rndn(20) == 0) return;
    memcpy(ls0 + 0x1A80, s_img, sizeof s_img);
    if (rndn(20) == 0) {   /* in the ranges the native forms check (of the packing table at 0x1CC0 only 3 entries) */
        static const uint32_t rg[5][2] = { { 0x1A80, 0x240 }, { 0x1CE0, 0x20 }, { 0x2760, 0x20 }, { 0x3CA0, 0x20 }, { 0x3CC0, 0x70 } };
        const uint32_t k = rndn(5);
        ls0[rg[k][0] + rndn(rg[k][1])] ^= (uint8_t)(1u << rndn(8));
    }
}
/* in 3 of 4 trials (any = 0) numbers the native forms take: below 2^40, zeros of both signs and denormals too; any = 1:
 * one large number now and then, any = 2: any bits */
static int rany(void) { return rndn(4) ? 0 : 1 + (int)rndn(2); }
static uint32_t rfinite(int any)
{
    if (any == 2) return rfloat();
    const uint32_t k = rndn(any ? 400 : 16);
    if (k == 0) return any ? (rnd() & 0x80000000u) | (0x53000000u + rndn(0x2D000000u)) : (rnd() ^ (rnd() << 16)) % 0x53800000u | (rnd() & 0x80000000u);
    if (k == 1) return rndn(2) ? 0x80000000u : 0u;
    if (k == 2) return (rnd() & 0x80000000u) | rndn(0x01800000u);           /* around the smallest numbers */
    if (k < 6) return fbits((float)(int32_t)rndn(5) - 2.0f);                /* equal ones: areas of exactly 0 */
    return fbits(((float)(int32_t)(rnd() & 0xFFFFF) / 131072.0f) * (rndn(2) ? 1.0f : -1.0f));
}

/* 0x120: r3 = 80-byte vertex groups, r4 = 64-byte outputs, r5 = vertex count, r6..r9 = matrix rows */
static void setup_120(spu_context* r, int mode)
{
    ls_random(); regs_random(r); put_tables();
    const uint32_t n = rndn(8) == 0 ? 1 + rndn(1200) : 1 + rndn(80);
    r->gpr[5]._u32[0] = 4 * n - rndn(4);
    const uint32_t step = rndn(4) == 0 ? 1 : (rndn(2) ? 4 : 16);
    uint32_t in = rblock(80 * n + 96, step), out;
    if (mode == 1) out = (in + rndn(80 * n)) & ~(step - 1);   /* overlapping: must fall back */
    else do {
        if (rndn(64) == 0) in = rblock(80 * n + 96, step);   /* a big block can leave no room */
        out = rblock(64 * n + 64, step);
    } while (!(out + 64 * n + 64 <= (in & ~15u) || (in + 80 * n + 96) <= (out & ~15u)));
    if (rndn(50) == 0) { in = SPU_LS_SIZE - 40 * n; }                   /* wraps: falls back */
    r->gpr[3]._u32[0] = in | (rndn(8) == 0 ? (rnd() & 0xFFFC0000u) : 0);  /* high bits are masked off */
    r->gpr[4]._u32[0] = out;
    const int any = rany();
    for (int i = 6; i <= 9; i++) for (int j = 0; j < 4; j++) r->gpr[i]._u32[j] = rfinite(any);
}

/* 0x3D0: r4 = 16-bit indices (r6 of them), r5 = vertices (16 bytes each), r3 = output, r7 = cull sign */
static void setup_3d0(spu_context* r, int mode)
{
    ls_random(); regs_random(r); put_tables();
    const int any = rany();
    const uint32_t cnt = rndn(8) == 0 ? 1 + rndn(9000) : 1 + rndn(700);
    const uint32_t n = ((cnt + 23) * 0xAAABu) >> 20;
    r->gpr[6]._u32[0] = cnt;
    const uint32_t nv = 3 + rndn(rndn(4) == 0 ? 4000 : 300);
    const uint32_t vb = rndn(3) ? 0x3E00 : rblock(16 * nv, 16);
    const uint32_t in = rblock(48 * n + 128, rndn(4) == 0 ? 2 : 16);
    for (uint32_t i = 0; i < cnt; i++) put16(ls0, in + 2 * i, rndn(nv));
    for (uint32_t i = 0; i < 16 * nv; i += 4) put32(ls0, vb + i, (i & 12) ? rfinite(any) : (rndn(3) ? 0 : rfloat()));
    if (!s_have_img && rndn(6)) for (uint32_t i = 0; i < 16; i++) ls0[0x3CC0 + i] = (uint8_t)i;   /* the alignment pattern */
    r->gpr[5]._u32[0] = vb;
    r->gpr[4]._u32[0] = in;
    r->gpr[7]._u32[0] = rndn(2) ? 0 : 0xFFFFFFFFu;
    const uint32_t olen = 48 * n + 96;
    uint32_t out;
    if (mode == 1) out = (in + rndn(48 * n)) & ~1u;                                   /* overlaps the input */
    else if (mode == 2) out = (vb + 16 * rndn(nv)) & ~1u;                             /* a vertex lands in the output */
    else {
        int tries = 0;
        do {
            out = rblock(olen, 2);
            tries++;
        } while (tries < 1000 && !(((out + olen) <= (in & ~15u) || (in + 48 * n + 128) <= (out & ~15u))
                                   && ((out + olen) <= vb || (vb + 16 * nv + 16) <= (out & ~15u))
                                   && ((out + olen) <= 0x1CC0 || 0x3D30 <= (out & ~15u))));
    }
    r->gpr[3]._u32[0] = out;
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(int argc, char** argv)
{
    const long trials = argc > 1 ? atol(argv[1]) : 20000;
    s_rng = 0x9E3779B97F4A7C15ull ^ (uint64_t)(argc > 2 ? atol(argv[2]) : 1);
    const long reps = argc > 3 ? atol(argv[3]) : 2000;
    _mm_setcsr(SPU_MXCSR_RZFZ);   /* toward zero, flush to zero, denormals are zero: the SPU threads' mode */
    spu_xr_rz_g = 1;
    {   /* argument 4 (or cull_tables.bin): bytes 0x1A80-0x3D2F of the job's local store image */
        FILE* f = fopen(argc > 4 ? argv[4] : "cull_tables.bin", "rb");
        if (f) { s_have_img = fread(s_img, 1, sizeof s_img, f) == sizeof s_img; fclose(f); }
        printf("the job's tables: %s\n", s_have_img ? "read" : "not there (the native forms will not run)");
    }
    A = calloc(1, sizeof *A); B = calloc(1, sizeof *B); C = calloc(1, sizeof *C);
    spu_context* R = calloc(1, sizeof *R);
    ls0 = malloc(SPU_LS_SIZE);
    if (!A || !B || !C || !R || !ls0) return 2;
    A->ls = A->ls_store; B->ls = B->ls_store; C->ls = C->ls_store;
    if (!A->ls || !B->ls || !C->ls) return 2;
    long nat[2][3] = {{0}}, tot[2][3] = {{0}};
    for (long t = 0; t < trials; t++) {
        const int which = (int)(t & 1);
        const int mode = rndn(10) == 0 ? 1 : (which && rndn(10) == 0 ? 2 : 0);
        if (which == 0) setup_120(R, mode); else setup_3d0(R, mode);
        ctx_setup(A, R); ctx_setup(B, R); ctx_setup(C, R);
        if (which == 0) {
            go(A, lift_120);
            go(B, job_AFA200_spu_func_00000120);
            const int took = racacit_cull_120(C);
            nat[0][mode] += took; tot[0][mode]++;
            same_out("0x120 func", t, A, B, 0);
            if (took) { C->pc = C->gpr[0]._u32[0]; if (C->host_depth == 0) C->tramp_owner = (uintptr_t)spu_indirect_branch; same_out("0x120 native", t, A, C, 0); }
        } else {
            go(A, lift_3d0);
            go(B, job_AFA200_spu_func_000003D0);
            const int took = racacit_cull_3d0(C);
            nat[1][mode] += took; tot[1][mode]++;
            same_out("0x3D0 func", t, A, B, 1);
            if (took) { C->pc = C->gpr[0]._u32[0]; if (C->host_depth == 0) C->tramp_owner = (uintptr_t)spu_indirect_branch; same_out("0x3D0 native", t, A, C, 1); }
        }
    }
    printf("trials %ld, failures %ld\n", trials, s_fail);
    const char* mn[3] = { "disjoint", "overlap", "vertex-in-output" };
    for (int w = 0; w < 2; w++) for (int m = 0; m < 3; m++) if (tot[w][m])
        printf("  %s %-17s %6ld runs, native took %6ld\n", w ? "0x3D0" : "0x120", mn[m], tot[w][m], nat[w][m]);

    /* timing: a typical batch (0x120: 256 vertices; 0x3D0: 960 indices = 40 groups), state reused (the
     * outputs miss the inputs, so every run does the same work) */
    if (reps > 0) {
        double tl, tn;
        do { setup_120(R, 0); R->gpr[5]._u32[0] = 256; R->int_enable = 0; R->host_depth = 1; ctx_setup(A, R); } while (!racacit_cull_120(A));
        ctx_setup(A, R);
        double t0 = now(); for (long i = 0; i < reps; i++) { memcpy(A->gpr, R->gpr, sizeof A->gpr); job_AFA200_spu_region_00000120(A, 0x120u); } tl = now() - t0;
        t0 = now(); for (long i = 0; i < reps; i++) { memcpy(A->gpr, R->gpr, sizeof A->gpr); racacit_cull_120(A); } tn = now() - t0;
        printf("0x120, 64 groups: lifted %.2f us, native %.2f us a call (x%.2f)\n", tl / reps * 1e6, tn / reps * 1e6, tl / tn);
        do { setup_3d0(R, 0); R->gpr[6]._u32[0] = 960; R->int_enable = 0; R->host_depth = 1; ctx_setup(A, R); } while (!racacit_cull_3d0(A));
        ctx_setup(A, R);
        t0 = now(); for (long i = 0; i < reps; i++) { memcpy(A->gpr, R->gpr, sizeof A->gpr); job_AFA200_spu_region_000003D0(A, 0x3D0u); } tl = now() - t0;
        t0 = now(); for (long i = 0; i < reps; i++) { memcpy(A->gpr, R->gpr, sizeof A->gpr); racacit_cull_3d0(A); } tn = now() - t0;
        printf("0x3D0, 40 groups: lifted %.2f us, native %.2f us a call (x%.2f)\n", tl / reps * 1e6, tn / reps * 1e6, tl / tn);
    }
    return s_fail ? 1 : 0;
}
