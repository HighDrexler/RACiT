/* The physics job's triangle against box test, sub_DCFF80_2BE40's entry 0x2C400 with
 * its axis loop 0x2C120 and the projections 0x2BFA0 / 0x2C030, by hand. RACACIT_NATIVE_BOX=0: the lifted code.
 * From the Android build (0.6.0); plain vector code, so the same source for SSE4.1 and AVX2.
 *
 * A separating-axis test over 13 axes: the triangle's normal, the box's three axes, the nine products of a box axis
 * with a triangle edge. Each axis is made a unit vector, both shapes are projected onto it, and either their
 * intervals are apart (no contact: return 0) or the axis with the smallest overlap is kept for the contact code at
 * 0x2C640, which stays lifted. The lifted form does one axis at a time in ~700 to 1,000 instructions, nearly all
 * of them loads and stores of the 128 registers; here four axes go at once and the nine products are only made
 * when the first four axes did not separate the shapes.
 *
 * Every number comes from the same helpers in the same order (they work lane by lane), so the results are the same
 * bits. What is left out: on "no contact" the module's scratch (LS 0x2D360 to 0x2D44F: written again by every call
 * before anything reads it) and the dead stack below the caller's; volatile registers.
 * Test: tests/test_native_box.c, old against new. */
#ifndef RACACIT_NATIVE_BOX_H
#define RACACIT_NATIVE_BOX_H
#include <stdlib.h>
#include <string.h>
#if defined(RACACIT_BOX_SWITCH)
#define racacit_box_on() (RACACIT_BOX_SWITCH)               /* the test turns it on and off */
#else
static int racacit_box_on(void)
{
    static int s_on = -1;
    int v = __atomic_load_n(&s_on, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0, 0)) {
        const char* e = getenv("RACACIT_NATIVE_BOX");
        v = (e && e[0] == '0') ? 0 : 1;
        __atomic_store_n(&s_on, v, __ATOMIC_RELAXED);
    }
    return v;
}
#endif

typedef uint32_t rnb_v4 __attribute__((vector_size(16)));
static inline __attribute__((always_inline)) rnb_v4 rnb_v(u128 a) { rnb_v4 v; memcpy(&v, &a, 16); return v; }
static inline __attribute__((always_inline)) u128 rnb_u(rnb_v4 v) { u128 a; memcpy(&a, &v, 16); return a; }
#define RNB_SPLAT(a, k) rnb_u(__builtin_shufflevector(rnb_v(a), rnb_v(a), k, k, k, k))
/* the module's shuffle at 0x2D2F0: y z x x */
static inline __attribute__((always_inline)) u128 rnb_yzx(u128 a) { return rnb_u(__builtin_shufflevector(rnb_v(a), rnb_v(a), 1, 2, 0, 0)); }
static inline __attribute__((always_inline)) u128 rnb_xor(u128 a, u128 b) { return rnb_u(rnb_v(a) ^ rnb_v(b)); }
static inline __attribute__((always_inline)) u128 rnb_sel(u128 a, u128 b, u128 m) { return rnb_u((rnb_v(a) & ~rnb_v(m)) | (rnb_v(b) & rnb_v(m))); }
static inline __attribute__((always_inline)) u128 rnb_k(uint32_t k) { return rnb_u((rnb_v4){ k, k, k, k }); }

typedef struct { u128 x, y, z; } rnb_soa;
static inline __attribute__((always_inline)) rnb_soa rnb_turn(u128 a, u128 b, u128 c, u128 d)
{
    const rnb_v4 ab = __builtin_shufflevector(rnb_v(a), rnb_v(b), 0, 4, 1, 5), cd = __builtin_shufflevector(rnb_v(c), rnb_v(d), 0, 4, 1, 5);
    const rnb_v4 zab = __builtin_shufflevector(rnb_v(a), rnb_v(b), 2, 6, 2, 6), zcd = __builtin_shufflevector(rnb_v(c), rnb_v(d), 2, 6, 2, 6);
    rnb_soa r;
    r.x = rnb_u(__builtin_shufflevector(ab, cd, 0, 1, 4, 5));
    r.y = rnb_u(__builtin_shufflevector(ab, cd, 2, 3, 6, 7));
    r.z = rnb_u(__builtin_shufflevector(zab, zcd, 0, 1, 4, 5));
    return r;
}
static inline __attribute__((always_inline)) rnb_soa rnb_spread(u128 v)
{
    rnb_soa r; r.x = RNB_SPLAT(v, 0); r.y = RNB_SPLAT(v, 1); r.z = RNB_SPLAT(v, 2); return r;
}
/* (x x' + y y') + z z', as fm, shift, fa, fa */
static inline __attribute__((always_inline)) u128 rnb_dot(rnb_soa v, rnb_soa n)
{
    return spu_fa(spu_fa(spu_fm(v.x, n.x), spu_fm(v.y, n.y)), spu_fm(v.z, n.z));
}
static inline __attribute__((always_inline)) u128 rnb_abs(u128 v)   /* 0 > v ? -v : v */
{
    return rnb_sel(v, rnb_xor(v, rnb_k(0x80000000u)), spu_fcgt(rnb_k(0), v));
}
/* a b' - b a' the module's way: fm, fnms, turned */
static inline __attribute__((always_inline)) u128 rnb_cross(u128 a, u128 ay, u128 b, u128 by)
{
    return rnb_yzx(spu_fnms(ay, b, spu_fm(a, by)));
}

typedef struct {
    rnb_soa tri[3], row[3], centre;   /* spread */
    u128 ext[3];                      /* the box's half extents, from the rows' fourth words */
    u128 dflt;                        /* 0x2D2C0: the axis for one of no length */
    u128 best;                        /* smallest overlap so far (all lanes) */
    int idx;
} rnb_state;

/* n (1 to 4) axes from number first on: 1 = apart. ax: the axes, turned around where the module does. */
static inline __attribute__((always_inline)) int rnb_axes(rnb_state* s, u128* ax, int first, int n, u128 flip)
{
    const rnb_soa a = rnb_turn(ax[0], ax[n > 1 ? 1 : 0], ax[n > 2 ? 2 : 0], ax[n > 3 ? 3 : 0]);
    const u128 len = rnb_dot(a, a);
    /* a unit vector: the estimate, one step of Newton; the module's own axis when length squared is 1e-7 or less */
    const u128 y0 = spu_fi(len, spu_frsqest(len));
    const u128 r = spu_fma(spu_fnms(len, spu_fm(y0, y0), rnb_k(0x3F800000u)), spu_fm(y0, rnb_k(0x3F000000u)), y0);
    const u128 ok = spu_fcgt(len, rnb_k(0x33D60000u));
    const rnb_soa d = rnb_spread(s->dflt);
    rnb_soa u;
    u.x = rnb_sel(d.x, spu_fm(a.x, r), ok); u.y = rnb_sel(d.y, spu_fm(a.y, r), ok); u.z = rnb_sel(d.z, spu_fm(a.z, r), ok);
    /* the triangle */
    const u128 p0 = rnb_dot(s->tri[0], u), p1 = rnb_dot(s->tri[1], u), p2 = rnb_dot(s->tri[2], u);
    const u128 mn = rnb_sel(p0, p1, spu_fcgt(p0, p1)), mx = rnb_sel(p0, p1, spu_fcgt(p1, p0));
    const u128 tmin = rnb_sel(p2, mn, spu_fcgt(p2, mn)), tmax = rnb_sel(mx, p2, spu_fcgt(p2, mx));
    /* the box */
    const u128 e = spu_fma(rnb_abs(rnb_dot(s->row[2], u)), s->ext[2],
                           spu_fma(rnb_abs(rnb_dot(s->row[0], u)), s->ext[0],
                                   spu_fm(rnb_abs(rnb_dot(s->row[1], u)), s->ext[1])));
    const u128 c = rnb_dot(s->centre, u);
    const u128 bmin = spu_fs(c, e), bmax = spu_fa(c, e);
    const u128 apart = rnb_u(rnb_v(spu_fcgt(bmin, tmax)) | rnb_v(spu_fcgt(tmin, bmax)));
    const u128 tiny = spu_fcgt(rnb_k(0x3727C5ACu), len);   /* 1e-5: no axis at all, does not count */
    if (apart._u32[0] | apart._u32[1] | apart._u32[2] | apart._u32[3]) return 1;   /* (lanes past n repeat lane 0) */
    /* how far they overlap, from each side */
    const u128 sign = rnb_k(0x80000000u), zero = rnb_k(0);
    const u128 q1 = spu_fs(tmax, bmin), q2 = spu_fs(bmax, tmin);
    const u128 d1 = rnb_sel(q1, spu_fs(rnb_xor(tmax, sign), bmin), spu_fcgt(zero, q1));
    const u128 d2 = rnb_sel(q2, spu_fs(rnb_xor(bmax, sign), tmin), spu_fcgt(zero, q2));
    const u128 first_side = spu_fcgt(d2, d1);
    const u128 depth = rnb_sel(d2, d1, first_side);
    const u128 w1 = spu_fm(depth, rnb_k(0x3F800000u)), w15 = spu_fm(depth, rnb_k(0x3FC00000u));
    for (int k = 0; k < n; k++) {
        if (tiny._u32[k]) continue;
        if (!first_side._u32[k]) ax[k] = rnb_xor(ax[k], flip);
        /* an edge product already chosen gives way more easily: its overlap against 1.5 times this one */
        const u128 lim = rnb_k(s->idx > 3 ? w15._u32[k] : w1._u32[k]);
        if (spu_fcgt(s->best, lim)._u32[0]) { s->best = rnb_k(depth._u32[k]); s->idx = first + k; }
    }
    return 0;
}

/* The whole call. 1 = done (the caller returns); 0 = not taken, nothing changed: the lifted code. */
static __attribute__((noinline)) int racacit_native_box(spu_context* SPU_RESTRICT ctx)
{
    if (!racacit_box_on() || (ctx->int_enable && (ctx->event_status & ctx->event_mask))) return 0;   /* a waiting interrupt: the lifted loops take it */
    const uint32_t box = ctx->gpr[3]._u32[0], tri = ctx->gpr[4]._u32[0], dl = ctx->ls_delta;
    const u128 turn = spu_ls_read128(ctx, 0x2D2F0u + dl);
    if (turn._u32[0] != 0x04050607u || turn._u32[1] != 0x08090A0Bu || turn._u32[2] != 0x00010203u || turn._u32[3] != 0x00010203u) return 0;
    const u128 flip = spu_ls_read128(ctx, 0x2D300u + dl);
    const u128 v0 = spu_ls_read128(ctx, tri + 0x10u), v1 = spu_ls_read128(ctx, tri + 0x20u), v2 = spu_ls_read128(ctx, tri + 0x30u);
    const u128 b0 = spu_ls_read128(ctx, box + 0x10u), b1 = spu_ls_read128(ctx, box + 0x20u), b2 = spu_ls_read128(ctx, box + 0x30u);
    rnb_state s;
    s.tri[0] = rnb_spread(v0); s.tri[1] = rnb_spread(v1); s.tri[2] = rnb_spread(v2);
    s.row[0] = rnb_spread(b0); s.row[1] = rnb_spread(b1); s.row[2] = rnb_spread(b2);
    s.centre = rnb_spread(spu_ls_read128(ctx, box + 0x40u));
    s.ext[0] = RNB_SPLAT(b0, 3); s.ext[1] = RNB_SPLAT(b1, 3); s.ext[2] = RNB_SPLAT(b2, 3);
    s.dflt = spu_ls_read128(ctx, 0x2D2C0u + dl);
    s.best = rnb_k(0x7149F2C9u); s.idx = -1;   /* 1e30 */

    const u128 e01 = spu_fs(v1, v0), e12 = spu_fs(v2, v1), e02 = spu_fs(v2, v0);
    const u128 e01y = rnb_yzx(e01), e12y = rnb_yzx(e12);
    u128 ax[13];
    ax[0] = rnb_cross(e01, e01y, e12, e12y);
    ax[1] = b0; ax[2] = b1; ax[3] = b2;
    int apart = rnb_axes(&s, ax, 0, 4, flip);
    if (!apart) {
        const u128 e20 = spu_fs(v0, v2), e20y = rnb_yzx(e20);
        const u128 row[3] = { b0, b1, b2 };
        for (int i = 0; i < 3; i++) {
            const u128 ry = rnb_yzx(row[i]);
            ax[4 + 3 * i] = rnb_cross(row[i], ry, e01, e01y);
            ax[5 + 3 * i] = rnb_cross(row[i], ry, e12, e12y);
            ax[6 + 3 * i] = rnb_cross(row[i], ry, e20, e20y);
        }
        apart = rnb_axes(&s, ax + 4, 4, 4, flip) || rnb_axes(&s, ax + 8, 8, 4, flip) || rnb_axes(&s, ax + 12, 12, 1, flip);
    }
    if (apart) {   /* no contact */
        ctx->gpr[3] = rnb_k(0);
        ctx->pc = ctx->gpr[0]._u32[0];
        if (ctx->host_depth == 0) g_spu_trampoline_fn = spu_indirect_branch;
        return 1;
    }
    /* Contact: on at 0x2C640 with what it reads -- its frame, the callee's saved registers, the axes and the
     * module's scratch. (The two projections' own frame, 416 bytes further down, is not made.) */
    const uint32_t sp0 = ctx->gpr[1]._u32[0];
    static const uint8_t saved[15] = { 80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94 };
    for (int i = 0; i < 15; i++) spu_ls_write128(ctx, sp0 - 0x10u - 0x10u * (uint32_t)i, ctx->gpr[saved[i]]);
    spu_ls_write128(ctx, sp0 - 0x100u, ctx->gpr[95]);
    spu_ls_write128(ctx, sp0 - 0x110u, ctx->gpr[126]);
    spu_ls_write128(ctx, sp0 + 0x10u, ctx->gpr[0]);
    spu_ls_write128(ctx, sp0 - 0x300u, ctx->gpr[1]);
    const u128 sp = spu_ai(ctx->gpr[1], -768);
    const uint32_t f = sp._u32[0];
    const u128 e02y = rnb_yzx(e02);
    const u128 side = rnb_yzx(spu_fnms(e01y, e02, spu_fm(e01, e02y)));   /* r93 */
    u128 t = spu_ls_read128(ctx, f + 0x40u); t._u32[0] = (uint32_t)s.idx; spu_ls_write128(ctx, f + 0x40u, t);
    t = spu_ls_read128(ctx, f + 0x50u); t._u32[0] = s.best._u32[0]; spu_ls_write128(ctx, f + 0x50u, t);
    spu_ls_write128(ctx, f + 0x60u, e01);
    spu_ls_write128(ctx, f + 0x70u, e12);
    spu_ls_write128(ctx, f + 0x80u, spu_fs(v0, v2));
    spu_ls_write128(ctx, 0x2D360u + dl, ctx->gpr[5]);
    spu_ls_write128(ctx, 0x2D370u + dl, ctx->gpr[6]);
    for (int i = 0; i < 13; i++) spu_ls_write128(ctx, 0x2D380u + dl + 16u * (uint32_t)i, ax[i]);
    const u128 rel = spu_sf(spu_ila(0x640), spu_link(0x2C4A0u + dl));
    const u128 r3 = ctx->gpr[3], r4 = ctx->gpr[4];
    ctx->gpr[1] = sp;
    ctx->gpr[126] = rel;
    ctx->gpr[80] = spu_a(spu_ila(0x1520), rel);
    ctx->gpr[81] = spu_cwd(sp, 0);
    ctx->gpr[95] = spu_cwd(sp, 4);
    ctx->gpr[86] = spu_cwd(sp, 8);
    ctx->gpr[82] = e01; ctx->gpr[83] = e12; ctx->gpr[84] = e01y; ctx->gpr[85] = e12y;
    ctx->gpr[87] = turn;
    ctx->gpr[88] = spu_ai(r3, 16); ctx->gpr[89] = r3; ctx->gpr[90] = r4;
    /* r92: the box's extents, then a zero */
    ctx->gpr[92] = rnb_u((rnb_v4){ b0._u32[3], b1._u32[3], b2._u32[3], 0u });
    ctx->gpr[93] = side;
    ctx->pc = 0x2C640u + dl;
    sub_DCFF80_2BE40_spu_func_0002C640(ctx);
    return 1;
}
#endif
