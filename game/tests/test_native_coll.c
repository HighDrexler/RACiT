/* test_native_coll.c -- checks game/spu/job_B8A980/racacit_native_coll.h (0.2.0.45/0.2.0.46) against the lifted loop
 * it stands in for (CollNarrow's 0x380 triangle gather): random local stores and registers, the routine run lifted (the
 * region itself) and through its hooked func (native when the checks pass, else the region), then all 256 KB of local
 * store, pc, the trampoline and all of r3 compared. Also times both forms on a typical batch.
 * 0.2.0.46: game-like layouts (mode 3: the output space sized as the caller 0xCCE8 does -- free triangles * 48, the
 * chunk rounded up to 4 -- with an input right after it, sometimes one right before; packed indices whose vertex
 * offsets stay under 2^m), interrupts on with and without a pending event, and per-path counts. A checked run that
 * gives up leaves its partial stores behind; the hooked func's lifted rerun must still match the lifted run exactly.
 *
 * PC (x86-64, llvm-mingw clang), from the Android tree's root:
 *   clang -O2 -msse4.2 -mpopcnt -ffp-contract=off -D__ANDROID__=1 -DSPU_LS_DIAG=0 -DSPU_LS_SEPARATE=1
 *         -DSPU_USE_DISPATCH_MT -DSPU_XF_APPROX <the module's -I list> game/tests/test_native_coll.c -o tnl.exe
 * Thor (arm64): as test_native_cull.c. Args: [trials=20000] [seed=1] [bench_reps=20000] */
#define SPU_XF_SLOW_IMPL 1   /* arm64: this module calls the spu_fi / spu_fcmgt stubs; define them here */
#include "../spu/job_B8A980/spu_recomp.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The runtime symbols the module references; none is reached by the routine under test. */
uint32_t g_spu_depth_guard_limit = 0xFFFFFFFFu;
volatile int g_spu_direct = 0;
int g_spu_tr_active = 0;
volatile long g_spu_xf_exact[8];
int g_spu_xf_stats_on = 0;
static void tnl_die(const char* what) { fprintf(stderr, "unexpected call: %s\n", what); exit(3); }
void spu_cold_entry_note(const char* region, uint32_t entry) { (void)region; (void)entry; }
void spu_depth_guard(spu_context* ctx) { (void)ctx; }
void spu_drain_call_full(spu_context* ctx, uint32_t pc) { (void)ctx; (void)pc; tnl_die("spu_drain_call_full"); }
void spu_halt(spu_context* ctx) { (void)ctx; tnl_die("spu_halt"); }
void spu_indirect_branch(spu_context* ctx) { (void)ctx; tnl_die("spu_indirect_branch"); }
uint32_t spu_rchcnt(spu_context* ctx, uint32_t ch) { (void)ctx; (void)ch; tnl_die("spu_rchcnt"); return 0; }
u128 (spu_rdch)(spu_context* ctx, uint32_t ch) { (void)ctx; (void)ch; tnl_die("spu_rdch"); u128 z = {0}; return z; }
void spu_register_function(uint32_t addr, void (*fn)(spu_context*)) { (void)addr; (void)fn; }
void spu_stop(spu_context* ctx) { (void)ctx; tnl_die("spu_stop"); }
void (spu_wrch)(spu_context* ctx, uint32_t ch, u128 v) { (void)ctx; (void)ch; (void)v; tnl_die("spu_wrch"); }
void (spu_wrch_go)(spu_context* ctx, uint32_t ch, u128 v) { (void)ctx; (void)ch; (void)v; tnl_die("spu_wrch_go"); }

static uint64_t s_rng = 1;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 16); }
static uint32_t rnd32(void) { return rnd() ^ (rnd() << 16); }
static uint32_t rndn(uint32_t n) { return n ? rnd() % n : 0; }
static void put32(uint8_t* ls, uint32_t a, uint32_t v) { a &= SPU_LS_MASK; ls[a] = v >> 24; ls[a + 1] = v >> 16; ls[a + 2] = v >> 8; ls[a + 3] = v; }

static spu_context *A, *B, *C;
static uint8_t* ls0;
static void ctx_setup(spu_context* x, const spu_context* regs)
{
    memcpy(x->gpr, regs->gpr, sizeof x->gpr);
    memcpy(x->ls_store, ls0, SPU_LS_SIZE);
    x->ls = x->ls_store;
    x->pc = 0x12345; x->tramp_fn = NULL;
    x->host_depth = regs->host_depth; x->int_enable = regs->int_enable;
    x->event_status = regs->event_status; x->event_mask = regs->event_mask;
}
static long s_fail;
static int s_mode; static const spu_context* s_regs; static uint32_t s_n;
static int same_out(const char* what, long trial, const spu_context* a, const spu_context* b)
{
    int ok = 1;
    if (memcmp(a->ls_store, b->ls_store, SPU_LS_SIZE)) {
        uint32_t i = 0; while (a->ls_store[i] == b->ls_store[i]) i++;
        fprintf(stderr, "%s trial %ld: local store differs first at 0x%05X (%02X vs %02X)\n", what, trial, i, a->ls_store[i], b->ls_store[i]);
        ok = 0;
    }
    if (a->pc != b->pc || a->tramp_fn != b->tramp_fn) { fprintf(stderr, "%s trial %ld: pc %X/%X tramp %p/%p\n", what, trial, (unsigned)a->pc, (unsigned)b->pc, (void*)a->tramp_fn, (void*)b->tramp_fn); ok = 0; }
    if (memcmp(&a->gpr[3], &b->gpr[3], 16)) {
        fprintf(stderr, "%s trial %ld: r3 %08X %08X %08X %08X vs %08X %08X %08X %08X\n", what, trial,
                a->gpr[3]._u32[0], a->gpr[3]._u32[1], a->gpr[3]._u32[2], a->gpr[3]._u32[3],
                b->gpr[3]._u32[0], b->gpr[3]._u32[1], b->gpr[3]._u32[2], b->gpr[3]._u32[3]);
        ok = 0;
    }
    if (!ok) fprintf(stderr, "   (mode %d, int %u, pending %u, depth %u, groups %u)", s_mode, (unsigned)a->int_enable, (unsigned)(s_regs->event_status & s_regs->event_mask), (unsigned)s_regs->host_depth, s_n), fputc(10, stderr);
    if (!ok && ++s_fail > 10) { fprintf(stderr, "too many failures\n"); exit(1); }
    return ok;
}
static void regs_random(spu_context* r)
{
    for (int i = 0; i < 128; i++) for (int j = 0; j < 4; j++) r->gpr[i]._u32[j] = rnd32();
    r->gpr[0]._u32[0] = 0xCE00;
    r->host_depth = rndn(2);
    r->int_enable = rndn(8) == 0;      /* native runs unless an event is pending */
    r->event_status = 0; r->event_mask = 0;
    if (r->int_enable && rndn(2)) { r->event_mask = 1u << rndn(32); r->event_status = r->event_mask | rnd32(); }
    else if (r->int_enable) { r->event_mask = rnd32(); r->event_status = rnd32() & ~r->event_mask; }
}
static void ls_random(void) { for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4) put32(ls0, i, rnd32()); }
/* an address for a block of len bytes, step-aligned, inside the local store below the tables at 0x10B40 or above */
static uint32_t rblock(uint32_t len, uint32_t step) { return (0x400 + rndn(SPU_LS_SIZE - 0x800 - len)) & ~(step - 1); }
static int disjoint(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen) { return a + alen <= (b & ~15u) || b + blen <= (a & ~15u); }
/* sparse words: the AND of a triangle's three vertices' flags is then often 0, so triangles are kept */
static uint32_t rsparse(int d) { uint32_t v = rnd32(); for (int i = 0; i < d; i++) v &= rnd32(); return v; }

/* A packed index word whose three vertex offsets (rotl(x, 9) & 0x1FF0, rotl(x, 18) & 0x1FF0, x & 0x1FFF with
 * x = rotl(w, 18) & 0xFFFC1FFF) all stay under 2^m (9 <= m <= 13): clear the bits of x that feed offset bits >= m. */
static uint32_t index_word(int m)
{
    uint32_t x = rnd32() & 0xFFFC1FFFu;
    for (int j = m; j <= 12; j++) {
        x &= ~(1u << j);                           /* c = x & 0x1FFF */
        x &= ~(1u << (j + 14));                    /* b bit j = x bit j + 14 */
        x &= ~(1u << (j <= 8 ? j + 23 : j - 9));   /* a bit j = x bit (j - 9) mod 32 */
    }
    return (x >> 18) | (x << 14);                  /* w = rotr(x, 18) */
}

/* 0x380: r4 = packed vertex offsets (16 bytes a group of 4 triangles), r5 = triangle count, r6 = vertices (offsets
 * under 0x2000), r7 + LS[0x10BB0] = per-triangle flag words (4 bytes a group), r8/r9/r10 = the masks, r3 = output */
static void setup_380(spu_context* r, int mode)
{
    ls_random(); regs_random(r);
    const uint32_t k = rndn(100);
    uint32_t cnt = k < 70 ? 1 + rndn(4 * 40) : (k < 98 ? 1 + rndn(4 * 1100) : 4 * 4096 - 3 + rndn(4 * 3));  /* last: n near 4096/4097 */
    const uint32_t n = (4 * cnt + 15) >> 4;
    s_n = n;
    r->gpr[5]._u32[0] = cnt;
    /* the shuffle tables: realistic byte selectors (0x00-0x1F) most of the time, else any bytes */
    for (uint32_t a = 0x10B40; a < 0x10BB0; a += 4) put32(ls0, a, rndn(4) ? (rnd32() & 0x1F1F1F1Fu) : rnd32());
    /* A triangle is kept when its vertices' flags AND to 0 and its attribute word, masked (r8/r9 through the table
     * at 0x10B90), equals the value (through 0x10BA0) in exactly its three high bytes (xori 255 flips the low byte's
     * compare). Random tables almost never give that, so most trials make the high bytes' selectors 0x80 (zeros):
     * those bytes then always compare equal and the flags decide. */
    if (rndn(4)) for (uint32_t a = 0x10B90; a < 0x10BB0; a += 4) put32(ls0, a, 0x80808000u | (rnd32() & 0x1Fu));
    if (rndn(4) == 0) for (int j = 0; j < 4; j++) r->gpr[10]._u32[j] = 0;   /* the other shift pair (9 / 18) */
    const uint32_t a15 = 4 * rndn(64);
    put32(ls0, 0x10BB0, a15);
    const uint32_t ilen = 16 * n + 48, vlen = 0x2000 + 16, flen = 4 * n + 32, olen = 192 * n + 16;
    const uint32_t ia = rblock(ilen, rndn(4) ? 16 : 4), va = rblock(vlen, rndn(4) ? 16 : 4), fa = rblock(flen, 4);
    const int d = (int)rndn(5);
    for (uint32_t i = 0; i < 0x2000; i += 4) put32(ls0, va + i, rsparse(d));
    r->gpr[4]._u32[0] = ia | (rndn(8) == 0 ? (rnd32() & 0xFFFC0000u) : 0);   /* high bits are masked off */
    r->gpr[6]._u32[0] = va;
    r->gpr[7]._u32[0] = fa - a15;
    uint32_t oa;
    if (mode == 3) {
        /* the caller: cap = free bytes / 48 triangles, chunk = cap rounded up to 4 (or the rest, any count) */
        const uint32_t cap = 1 + rndn(rndn(4) ? 160 : 1200);
        const uint32_t cnt3 = rndn(4) ? (cap + 3) & ~3u : 1 + rndn(cap);
        const uint32_t n3 = (4 * cnt3 + 15) >> 4, free3 = 48 * cap + rndn(48);
        const int m = 9 + (int)rndn(5);
        s_n = n3; r->gpr[5]._u32[0] = cnt3;
        oa = (0x400 + rndn(0x8000)) & ~15u;
        const uint32_t next = (oa + free3 + 15) & ~15u;            /* what follows the free space */
        const uint32_t w = rndn(4);
        uint32_t ia3, va3, fa3;
        const uint32_t far = 0x11000 + rndn(0x8000);               /* above the tables at 0x10B40 */
        const uint32_t vreal = 1u << m;
        if (w == 0) { ia3 = next; va3 = far; fa3 = far + 0x2100 + 16 * n3; }
        else if (w == 1) { va3 = next; ia3 = far; fa3 = far + 16 * n3 + 64; }
        else if (w == 2) { fa3 = next; ia3 = far; va3 = far + 16 * n3 + 64; }
        else { va3 = (oa >= vreal + 0x40 && rndn(2)) ? (oa - vreal - 16 * rndn(4)) & ~15u : next;   /* vertices just below: the 8 KB bound covers the output */
               ia3 = far; fa3 = far + 16 * n3 + 64; }
        if (rndn(3) == 0 && oa >= 0x400 + 16 * n3 + 64 && w != 0 && w != 3) ia3 = (oa - 16 * n3 - 16 * rndn(4)) & ~15u;   /* indices just below */
        for (uint32_t i = 0; i < n3; i++) for (int j = 0; j < 4; j++) put32(ls0, ia3 + 16 * i + 4 * j, index_word(m));
        for (uint32_t i = 0; i < vreal; i += 4) put32(ls0, va3 + i, rsparse(d));
        r->gpr[4]._u32[0] = ia3;
        r->gpr[6]._u32[0] = va3;
        r->gpr[7]._u32[0] = fa3 - a15;
    } else if (mode == 1) {                                     /* overlaps one of the inputs: must fall back */
        const uint32_t w = rndn(3);
        oa = w == 0 ? ia + rndn(16 * n) : (w == 1 ? va + rndn(0x2000) : fa + rndn(4 * n));
        oa = (oa - rndn(192 * n)) & ~15u;
    } else if (mode == 2) {
        oa = SPU_LS_SIZE - 16 * (1 + rndn(12 * n));       /* wraps past 256 KB: falls back */
    } else {
        int tries = 0;
        do oa = rblock(olen, 16);
        while (++tries < 1000 && !(disjoint(oa, olen, ia, ilen) && disjoint(oa, olen, va, vlen) && disjoint(oa, olen, fa, flen)));
    }
    r->gpr[3]._u32[0] = oa | (rndn(8) == 0 ? (rnd32() & 0xFFF00000u) : 0);   /* the count field may start non-zero */
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

#if RACACIT_COLL_PLAIN_COPY
#define racacit_coll_380_PLAIN_OR_CHECKED(c) racacit_coll_380_plain(c)
#else
#define racacit_coll_380_PLAIN_OR_CHECKED(c) racacit_coll_380_checked(c, SPU_LS_SIZE)   /* no plain copy built */
#endif
int main(int argc, char** argv)
{
    const long trials = argc > 1 ? atol(argv[1]) : 20000;
    s_rng = 0x9E3779B97F4A7C15ull ^ (uint64_t)(argc > 2 ? atol(argv[2]) : 1);
    const long reps = argc > 3 ? atol(argv[3]) : 20000;
    A = calloc(1, sizeof *A); B = calloc(1, sizeof *B); C = calloc(1, sizeof *C);
    spu_context* R = calloc(1, sizeof *R);
    ls0 = malloc(SPU_LS_SIZE);
    if (!A || !B || !C || !R || !ls0) return 2;
    long nat[4] = {0}, tot[4] = {0};
    unsigned long long path[4][RACACIT_COLL_NSTAT] = {{0}};
    double kept = 0, tris = 0;
    for (long t = 0; t < trials; t++) {
        const int mode = rndn(10) == 0 ? 1 : (rndn(25) == 0 ? 2 : (rndn(2) ? 3 : 0));
        setup_380(R, mode); s_mode = mode; s_regs = R;
        ctx_setup(A, R); ctx_setup(B, R); ctx_setup(C, R);
        job_B8A980_spu_region_00000380(A, 0x380u);      /* lifted */
        job_B8A980_spu_func_00000380(B);                /* hooked */
        unsigned long long st0[RACACIT_COLL_NSTAT];
        memcpy(st0, g_racacit_coll_stat, sizeof st0);
        const int took = racacit_coll_380(C);
        for (int k = 0; k < RACACIT_COLL_NSTAT; k++) path[mode][k] += g_racacit_coll_stat[k] - st0[k];
        nat[mode] += took; tot[mode]++;
        same_out("0x380 func", t, A, B);
        if (took) {
            C->pc = C->gpr[0]._u32[0]; if (C->host_depth == 0) C->tramp_fn = spu_indirect_branch;
            same_out("0x380 native", t, A, C);
            kept += (double)((A->gpr[3]._u32[0] - (R->gpr[3]._u32[0] >> 20)) & 0xFFFu); tris += 4.0 * s_n;
        }
    }
    printf("trials %ld, failures %ld (native runs kept ~%.0f%% of the triangle slots)\n", trials, s_fail, tris ? 100.0 * kept / tris : 0.0);
    const char* mn[4] = { "disjoint", "overlap", "wraps", "game-like" };
    for (int m = 0; m < 4; m++) if (tot[m]) printf("  0x380 %-9s %6ld runs, native took %6ld | fast %llu, fast after the vertex pass %llu, checked %llu, gave up %llu, event %llu, count %llu, wrap %llu; vertex pass %llu\n",
        mn[m], tot[m], nat[m], path[m][RACACIT_COLL_FAST], path[m][RACACIT_COLL_FAST_V], path[m][RACACIT_COLL_CHECKED], path[m][RACACIT_COLL_GAVE_UP],
        path[m][RACACIT_COLL_EVENT], path[m][RACACIT_COLL_COUNT], path[m][RACACIT_COLL_WRAP], path[m][RACACIT_COLL_VPASS]);

    /* timing: a typical batch (32 groups = 128 triangles), state reused (the output misses the inputs) */
    if (reps > 0) {
        double tl, tn;
        do { setup_380(R, 0); R->gpr[5]._u32[0] = 128; s_n = 32; R->int_enable = 0; R->host_depth = 1; ctx_setup(A, R); } while (!racacit_coll_380(A));
        ctx_setup(A, R);
        double t0 = now(); for (long i = 0; i < reps; i++) { memcpy(A->gpr, R->gpr, sizeof A->gpr); job_B8A980_spu_region_00000380(A, 0x380u); } tl = now() - t0;
        t0 = now(); for (long i = 0; i < reps; i++) { memcpy(A->gpr, R->gpr, sizeof A->gpr); racacit_coll_380(A); } tn = now() - t0;
        printf("0x380, 32 groups: lifted %.2f us, native %.2f us a call (x%.2f)\n", tl / reps * 1e6, tn / reps * 1e6, tl / tn);
        /* the parts, same state: which path the call takes, the plain loop alone (unchecked / checked with no limit),
         * the vertex pass alone */
        {
            unsigned long long st0[RACACIT_COLL_NSTAT];
            memcpy(st0, g_racacit_coll_stat, sizeof st0);
            memcpy(A->gpr, R->gpr, sizeof A->gpr); racacit_coll_380(A);
            int pk = -1; for (int k = 0; k < RACACIT_COLL_NSTAT; k++) if (k != RACACIT_COLL_VPASS && g_racacit_coll_stat[k] != st0[k]) pk = k;
            const int vp = g_racacit_coll_stat[RACACIT_COLL_VPASS] != st0[RACACIT_COLL_VPASS];
            const uint32_t r4w = R->gpr[4]._u32[0], r6w = R->gpr[6]._u32[0], n = s_n;
            double tu, tc, tv; uint32_t lo, hi;
            t0 = now(); for (long i = 0; i < reps; i++) { memcpy(A->gpr, R->gpr, sizeof A->gpr); racacit_coll_380_PLAIN_OR_CHECKED(A); } tu = now() - t0;
            t0 = now(); for (long i = 0; i < reps; i++) { memcpy(A->gpr, R->gpr, sizeof A->gpr); racacit_coll_380_checked(A, SPU_LS_SIZE); } tc = now() - t0;
            t0 = now(); for (long i = 0; i < reps; i++) racacit_coll_vrange(A, r4w, n, r6w, &lo, &hi); tv = now() - t0;
            printf("   parts (%u groups): the call takes path %d%s; plain loop unchecked %.2f us, checked %.2f us; vertex pass %.2f us\n",
                   n, pk, vp ? " after the vertex pass" : "", tu / reps * 1e6, tc / reps * 1e6, tv / reps * 1e6);
        }
    }
    /* timing, the checked path (0.2.0.46): a game-like call (16..64 groups) whose worst case passes the next input but
     * whose real output fits, as the caller's rounded-up chunks mostly are */
    if (reps > 0) {
        int found = 0;
        for (int tries = 0; tries < 200000 && !found; tries++) {
            setup_380(R, 3); R->int_enable = 0; R->host_depth = 1;
            if (s_n < 16 || s_n > 64) continue;
            ctx_setup(A, R);
            const unsigned long long c0 = g_racacit_coll_stat[RACACIT_COLL_CHECKED];
            found = racacit_coll_380(A) && g_racacit_coll_stat[RACACIT_COLL_CHECKED] != c0;
        }
        if (found) {
            double tl, tn;
            ctx_setup(A, R);
            double t0 = now(); for (long i = 0; i < reps; i++) { memcpy(A->gpr, R->gpr, sizeof A->gpr); job_B8A980_spu_region_00000380(A, 0x380u); } tl = now() - t0;
            t0 = now(); for (long i = 0; i < reps; i++) { memcpy(A->gpr, R->gpr, sizeof A->gpr); racacit_coll_380(A); } tn = now() - t0;
            printf("0x380 checked path, %u groups: lifted %.2f us, native %.2f us a call (x%.2f)\n", s_n, tl / reps * 1e6, tn / reps * 1e6, tl / tn);
        }
    }
    return s_fail ? 1 : 0;
}
