/* test_native_box.c -- checks game/spu_native/racacit_native_box.h (the physics job's triangle against box test,
 * sub_DCFF80_2BE40's 0x2C400) against the lifted code: random boxes, triangles, places and stacks, now and then
 * degenerate ones or rubbish, run with the form off and on, then all 256 KB of local store, pc, the trampoline, the
 * depth and the registers a function has to leave alone compared. On "no contact" the module's scratch (LS 0x2D360 to
 * 0x2D44F) and r0's slot may differ: every call writes them before anything reads them.
 *
 * Built as tests/test_native_mix.c, with the include path of game/spu/sub_DCFF80_2BE40.
 * Args: [trials=20000] [seed=1] [bench_reps=0] [module: out/spu_jobs/sub_DCFF80_2BE40.bin] */
static int g_on;
#define RACACIT_BOX_SWITCH g_on
#include "spu/sub_DCFF80_2BE40/spu_recomp.c"
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <xmmintrin.h>

/* The runtime symbols the module references. */
uint32_t g_spu_depth_guard_limit = 0xFFFFFFFFu;
volatile int g_spu_direct = 1;
int g_spu_tr_active = 0;
SPU_THREAD_LOCAL void (*g_spu_trampoline_fn)(spu_context*);
static jmp_buf s_out;
static long s_steps;
enum { OUT_BACK, OUT_ENDLESS, OUT_BRANCH, OUT_HALT, OUT_STOP, OUT_N };
static void die(const char* what) { fprintf(stderr, "unexpected call: %s\n", what); exit(3); }
#define DIE(name, args) void name args { die(#name); }
void spu_depth_guard(spu_context* ctx) { (void)ctx; }
void spu_register_function(uint32_t addr, void (*fn)(spu_context*)) { (void)addr; (void)fn; }
uint32_t spu_rchcnt(spu_context* ctx, uint32_t ch) { (void)ctx; (void)ch; die("spu_rchcnt"); return 0; }
u128 (spu_rdch)(spu_context* ctx, uint32_t ch) { (void)ctx; (void)ch; die("spu_rdch"); return spu_zero(); }
void spu_indirect_branch(spu_context* ctx) { (void)ctx; longjmp(s_out, OUT_BRANCH); }
void spu_halt(spu_context* ctx) { (void)ctx; longjmp(s_out, OUT_HALT); }
void spu_stop(spu_context* ctx) { (void)ctx; longjmp(s_out, OUT_STOP); }
void (spu_img_restore)(spu_context* ctx, int32_t id) { if ((int32_t)ctx->image_id != id) die("spu_img_restore"); }
DIE((spu_wrch), (spu_context* ctx, uint32_t ch, u128 v))
DIE(spu_wrch_cmd, (spu_context* ctx, uint32_t v))
DIE(spu_wrch_tagupd, (spu_context* ctx, uint32_t v))
void spu_drain_call_full(spu_context* ctx, uint32_t pc)
{
    (void)pc;
    while (g_spu_trampoline_fn) {
        void (*f)(spu_context*) = g_spu_trampoline_fn;
        g_spu_trampoline_fn = NULL;
        if (++s_steps > 200000) longjmp(s_out, OUT_ENDLESS);
        f(ctx);
    }
}

static uint64_t s_rng = 1;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 16); }
static uint32_t rnd32(void) { return rnd() ^ (rnd() << 16); }
static float rf(float s) { return (float)((int)(rnd() % 20001) - 10000) * 1e-4f * s; }

static uint8_t s_ls[SPU_LS_SIZE], s_mod[0x4000];
static size_t s_mod_n;
static u128 s_gpr[128];
static float s_near = 1.f;      /* how far from the box the triangles are */
static int s_odd = 1;           /* degenerate ones too */
static void p32(uint32_t a, uint32_t v) { s_ls[a] = (uint8_t)(v >> 24); s_ls[a + 1] = (uint8_t)(v >> 16); s_ls[a + 2] = (uint8_t)(v >> 8); s_ls[a + 3] = (uint8_t)v; }
static void pf(uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); p32(a, u); }

static void make(void)
{
    memset(s_ls, 0, sizeof s_ls);
    for (uint32_t a = 0x30000; a < 0x32000; a += 4) p32(a, rnd32());
    memcpy(s_ls + 0x2BE40, s_mod, s_mod_n);
    for (uint32_t a = 0x3A000; a < 0x3F000; a += 4) p32(a, rnd32());
    for (int i = 0; i < 128; i++) for (int k = 0; k < 4; k++) s_gpr[i]._u32[k] = rnd() % 3 ? 0x3F800000u + (rnd() & 0x7FFFFFu) : rnd32();
    uint32_t p[5];
    for (uint32_t i = 0; i < 5; i++) p[i] = 0x31000 + 0x200 * i + 16 * (rnd() % 8);
    s_gpr[1]._u32[0] = 0x3E000 - 16 * (rnd() % 64); s_gpr[1]._u32[1] = 0x3000;
    s_gpr[0]._u32[0] = 0x1230; s_gpr[0]._u32[1] = s_gpr[0]._u32[2] = s_gpr[0]._u32[3] = 0;
    /* the box: three unit rows with the half extents behind them, then its centre */
    float q[4], n = 0;
    for (int i = 0; i < 4; i++) { q[i] = rf(1); n += q[i] * q[i]; }
    if (rnd() % 6 == 0) { q[0] = 1; q[1] = q[2] = q[3] = 0; n = 1; }
    n = n > 1e-6f ? 1 / __builtin_sqrtf(n) : 1;
    const float w = q[0] * n, x = q[1] * n, y = q[2] * n, z = q[3] * n;
    const float m[3][3] = { { 1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y) }, { 2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x) },
                            { 2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y) } };
    float c[3];
    const uint32_t box = p[0] + 16, tri = p[1] + 16;
    for (uint32_t i = 0; i < 3; i++) {
        for (uint32_t j = 0; j < 3; j++) pf(box + 16 * i + 4 * j, m[i][j]);
        pf(box + 16 * i + 12, (0.05f + (float)(rnd() % 1000) * 1e-3f) * (rnd() % 8 ? 1.f : 0.05f));
        pf(box + 48 + 4 * i, c[i] = rf(20.f));
    }
    pf(box + 60, 1.f);
    /* the triangle, round a point near the box */
    const float size = rnd() % 3 ? 1.f : rnd() % 2 ? 4.f : 0.2f, away = s_near * (rnd() % 3 == 0 ? 0.2f : rnd() % 2 ? 1.f : 2.5f);
    float o[3];
    for (int i = 0; i < 3; i++) o[i] = c[i] + rf(away);
    for (uint32_t k = 0; k < 3; k++) {
        for (uint32_t i = 0; i < 3; i++) pf(tri + 16 * k + 4 * i, o[i] + rf(size));
        pf(tri + 16 * k + 12, rnd() % 2 ? 1.f : rf(1));
    }
    if (s_odd) {
        if (rnd() % 12 == 0) memmove(s_ls + tri + 16 * (rnd() % 3), s_ls + tri + 16 * (rnd() % 3), 16);                     /* two corners the same */
        if (rnd() % 12 == 0) { const uint32_t i = 4 * (rnd() % 3); memcpy(s_ls + tri + 16 + i, s_ls + tri + i, 4); memcpy(s_ls + tri + 32 + i, s_ls + tri + i, 4); }
        if (rnd() % 12 == 0) {
            static const uint32_t v[8] = { 0, 0x80000000u, 0x7F7FFFFFu, 0x7F800000u, 0xFFFFFFFFu, 0x00000001u, 0x34000000u, 0x7FC00000u };
            for (uint32_t k = 1 + rnd() % 3; k--; ) p32((rnd() % 2 ? box : tri) + 4 * (rnd() % 16), v[rnd() % 8]);
        }
        if (rnd() % 40 == 0) for (uint32_t i = 0; i < 16; i++) p32((rnd() % 2 ? box : tri) + 4 * i, rnd32());
    }
    for (int i = 3; i < 8; i++) s_gpr[i]._u32[0] = p[i - 3];
    p32(p[3], 0);
}
static void load(spu_context* c, int irq, int depth)
{
    memcpy(c->gpr, s_gpr, sizeof c->gpr); memcpy(c->ls, s_ls, SPU_LS_SIZE);
    c->int_enable = irq; c->event_status = c->event_mask = irq ? 1u : 0u; c->ls_delta = 0; c->reloc_delta = 0; c->host_depth = depth;
}
static int run(spu_context* c, int on)
{
    g_on = on; g_spu_trampoline_fn = NULL; s_steps = 0; c->pc = 0x2C400;
    const int out = setjmp(s_out);
    if (!out) { sub_DCFF80_2BE40_spu_func_0002C400(c); spu_drain_call_full(c, 0); }
    g_spu_trampoline_fn = NULL;
    return out;
}
static double now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }
static spu_context* context(void)
{
    spu_context* c = (spu_context*)_aligned_malloc(sizeof *c, 64);
    if (!c) exit(2);
    memset(c, 0, sizeof *c); c->ls = c->ls_store;
    return c;
}

int main(int argc, char** argv)
{
    const long trials = argc > 1 ? atol(argv[1]) : 20000;
    s_rng = (argc > 2 ? strtoull(argv[2], NULL, 0) : 1) * 0x9E3779B97F4A7C15ull;
    const long reps = argc > 3 ? atol(argv[3]) : 0;
    FILE* f = fopen(argc > 4 ? argv[4] : "out/spu_jobs/sub_DCFF80_2BE40.bin", "rb");
    if (!f) { fprintf(stderr, "no module bytes\n"); return 2; }
    s_mod_n = fread(s_mod, 1, sizeof s_mod, f); fclose(f);
    _mm_setcsr(0xFFC0u);          /* as the SPU lanes run: round to zero, no denormals */
    spu_context *a = context(), *b = context();
    long bad = 0, contacts = 0, ways[OUT_N] = { 0 };
    for (long t = 0; t < trials && bad < 8; t++) {
        make();
        const int irq = rnd() % 16 == 0, depth = (int)(rnd() % 2);
        load(a, irq, depth); load(b, irq, depth);
        const int x = run(a, 0), y = run(b, 1);
        ways[x]++;
        const int contact = a->gpr[3]._u32[0] != 0 || memcmp(a->ls + 0x31000, s_ls + 0x31000, 0x1000) != 0;
        contacts += contact;
        const uint32_t sp = s_gpr[1]._u32[0];
        memset(a->ls + sp - 0x2000, 0, 0x2000); memset(b->ls + sp - 0x2000, 0, 0x2000);   /* dead: below the caller's stack */
        if (!contact && memcmp(&a->gpr[3], &b->gpr[3], 16) == 0) {
            memset(a->ls + 0x2D360, 0, 0xF0); memset(b->ls + 0x2D360, 0, 0xF0);
            memset(a->ls + sp + 16, 0, 16); memset(b->ls + sp + 16, 0, 16);
        }
        int r = 0;
        while (r < 128 && (r == 2 || (r >= 4 && r < 80) || !memcmp(&a->gpr[r], &b->gpr[r], 16))) r++;
        uint32_t l = 0;
        while (l < SPU_LS_SIZE && a->ls[l] == b->ls[l]) l++;
        if (x != y || (x != OUT_ENDLESS && (r < 128 || l < SPU_LS_SIZE || a->pc != b->pc || a->host_depth != b->host_depth))) {
            bad++;
            printf("trial %ld (interrupt %d, contact %d): out %d/%d, first register %d, first byte %05X, pc %05X/%05X\n", t, irq, contact, x, y, r, l, a->pc, b->pc);
        }
    }
    printf("box %ld trials, %ld failures (%ld contacts; back %ld, through the dispatcher %ld, endless %ld, halt %ld, stop %ld)\n",
           trials, bad, contacts, ways[OUT_BACK], ways[OUT_BRANCH], ways[OUT_ENDLESS], ways[OUT_HALT], ways[OUT_STOP]);
    if (reps > 0) {
        s_odd = 0;
        for (int kind = 0; kind < 2; kind++) {
            enum { K = 64 };
            static uint8_t ls[K][0x4000];
            static u128 g[K][128];
            s_near = kind ? 0.3f : 1.2f;
            for (int k = 0; k < K; ) {
                make(); load(a, 0, 1); run(a, 0);
                if ((a->gpr[3]._u32[0] != 0 || memcmp(a->ls + 0x31000, s_ls + 0x31000, 0x1000) != 0) != kind) continue;
                memcpy(ls[k], s_ls + 0x30000, 0x4000); memcpy(g[k], s_gpr, sizeof g[k]); k++;
            }
            double best[3] = { 1e18, 1e18, 1e18 };
            for (int round = 0; round < 9; round++) for (int on = 0; on < 3; on++) {
                const double t0 = now_ns();
                for (long q = 0; q < reps; q++) for (int k = 0; k < K; k++) {
                    memcpy(a->ls + 0x30000, ls[k], 0x4000); memcpy(a->gpr, g[k], sizeof g[k]);
                    if (on < 2) run(a, on);
                }
                const double ns = (now_ns() - t0) / (double)(reps * K);
                if (ns < best[on]) best[on] = ns;
            }
            printf("  %s: lifted %.0f ns, native %.0f ns a call\n", kind ? "contact" : "no contact", best[0] - best[2], best[1] - best[2]);
        }
    }
    return bad != 0;
}
