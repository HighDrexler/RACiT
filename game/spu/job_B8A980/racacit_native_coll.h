/* racacit_native_coll.h -- Android 0.2.0.45/0.2.0.46 (2026-12-06): the plain form of job_B8A980's (CollNarrow's) 0x380
 * routine. Included by game/spu/job_B8A980/spu_recomp.c through scripts/android_native_cull.py (idempotent; run it
 * again after the lifter or the android_spu_fast passes rewrite that file). Generated from
 * D:/racab_dual/port130_20261204/nativecull/native_coll_template.h + gen_380.py (body); edit those, not this file.
 *
 * 0x380 is the narrow phase's triangle gather: for each group of 4 triangles (packed vertex offsets at r4, 16 bytes a
 * group, r5 triangles) it reads the three vertices (at r6, offsets under 0x2000) and a per-triangle flag word (at
 * r7 + an offset that steps by 4), ANDs the vertices' face flags, tests them against the masks made from r8/r9/r10,
 * and writes every triangle's 48 bytes at the output pointer (r3), which moves on only for the kept ones; the top bits
 * of r3 count them and the routine returns that count (r3 >> 20). The main thread runs it (the collision fibers):
 * ~5% of its time at SAVE_2. Software-pipelined for the SPU, it compiles to a 407-instruction loop with 85 stack
 * loads/stores a group (863 / 214 with the outer part); this form has no pipelining.
 *
 * Same spu_* helper calls as the lifted loop (recovered by a symbolic run of it, depipe.py), so the same bytes.
 * Reproduced: every local-store write and r3; pc / the trampoline through SPU_RET at the hook. Only r3 of r2..r79 is
 * read after the routine returns (liveness over its two call sites, 2026-12-06).
 *
 * When it runs. The pipelined code reads a group's indices 3 groups and its vertices 2 groups before it stores the
 * groups in between, so the plain order gives the same bytes only while no store lands where a read goes. 0.2.0.45
 * demanded that of the worst case (all 4n triangles kept, every vertex offset up to 0x2000) and so never ran in the
 * game (Thor 2026-12-06): the caller (0xCCE8) sizes each call as free bytes / 48 rounded UP to 4 triangles. 0.2.0.46:
 *  - L = the lowest address at or above the output's first quad that the routine reads (index, flag and vertex
 *    ranges and the tables at 0x10B40; the vertex range exact from a pass over the indices when the 8 KB bound is in
 *    the way).
 *  - Worst-case output end <= L: the plain loop runs unchecked (as 0.2.0.45).
 *  - Else it runs checked: before each group's stores it takes that group's real end (the 4th triangle's base + 48);
 *    past L it returns 0 and the lifted code runs from the start. That is exact without an undo: the plain stores so
 *    far went below L, so no read saw them; the lifted run reads the same inputs and rewrites those bytes with the same
 *    values in the same order.
 *  - Interrupts on: runs unless an event is already pending (event_status is set by other host threads at any time;
 *    one arriving during the loop is taken after it, a legal later arrival). Pending: lifted, which takes it.
 *  - Ranges that wrap the 256 KB local store, or 0 / more than 4096 groups: lifted.
 * Counters g_racacit_coll_stat[] (printed as "[native]" with RACACIT_PROFILE=1, main.cpp).
 * RACACIT_NATIVE_COLL=0 turns it off (the A/B). PC test: game/tests/test_native_coll.c. */
#ifndef RACACIT_NATIVE_COLL_H
#define RACACIT_NATIVE_COLL_H

#include <stdlib.h>

/* What each call did: ran unchecked, ran unchecked after the exact vertex pass, ran checked to the end, gave up
 * checked (lifted reran), off, event pending, group count, a range wraps; and how many calls ran the vertex pass. */
enum { RACACIT_COLL_FAST, RACACIT_COLL_FAST_V, RACACIT_COLL_CHECKED, RACACIT_COLL_GAVE_UP, RACACIT_COLL_OFF,
       RACACIT_COLL_EVENT, RACACIT_COLL_COUNT, RACACIT_COLL_WRAP, RACACIT_COLL_VPASS, RACACIT_COLL_NSTAT };
unsigned long long g_racacit_coll_stat[RACACIT_COLL_NSTAT];
/* statistics only: a plain relaxed load + store (no locked add; an LSE add can go out to the shared cache on these
 * cores). Two threads counting at once can lose a count. */
static inline void racacit_coll_count(int k)
{
    __atomic_store_n(&g_racacit_coll_stat[k], __atomic_load_n(&g_racacit_coll_stat[k], __ATOMIC_RELAXED) + 1ull, __ATOMIC_RELAXED);
}

static int racacit_coll_on(void)
{
    static int s_on = -1;
    int v = __atomic_load_n(&s_on, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0, 0)) {
        const char* e = getenv("RACACIT_NATIVE_COLL");
        v = (e && e[0] == '0') ? 0 : 1;
        __atomic_store_n(&s_on, v, __ATOMIC_RELAXED);
    }
    return v;
}

/* The 16-byte-aligned local-store range [lo, hi) touched by quadword accesses at a + [0, span] (each access masked
 * to the local store and aligned down, as spu_ls_read128/write128 do); 0 when it wraps past 256 KB. */
static inline int racacit_coll_span(uint32_t a, uint32_t span, uint32_t* lo, uint32_t* hi)
{
    a &= SPU_LS_MASK;
    *lo = a & ~15u;
    *hi = ((a + span) & ~15u) + 16u;
    return *hi <= (uint32_t)SPU_LS_SIZE;
}
/* L: lowered to the start of a read range [lo, hi) that ends above the output's first quad s0 (to s0 itself when the
 * range covers s0: the first store meets it). Ranges wholly below s0 are never reached (stores stay under L, under
 * 256 KB: no wrap). */
static inline uint32_t racacit_coll_limit(uint32_t L, uint32_t s0, uint32_t lo, uint32_t hi)
{
    if (hi <= s0) return L;
    const uint32_t a = lo > s0 ? lo : s0;
    return a < L ? a : L;
}
/* End (exclusive, 16-aligned) of the quads a triangle written at output offset off stores: off + 0x00 / 0x10 / 0x20. */
/* left rotate, count 0..31 (spu_rot / spu_roti on one lane) */
static inline uint32_t racacit_coll_rotl(uint32_t x, uint32_t s) { s &= 31u; return (x << s) | (x >> ((32u - s) & 31u)); }
static inline uint32_t racacit_coll_end(uint32_t p0, uint32_t off) { return ((p0 + off + 32u) & ~15u) + 16u; }
/* The exact vertex range: every offset the loop adds to r6 (two rotations of each packed index by 9 and 18, masked to
 * 0x1FF0, and the index itself, of which only the low 13 bits survive the local-store mask). */
typedef uint32_t racacit_coll_v4 __attribute__((vector_size(16)));
static int racacit_coll_vrange(spu_context* SPU_RESTRICT ctx, uint32_t r4w, uint32_t n, uint32_t r6w,
                               uint32_t* lo, uint32_t* hi)
{
    racacit_coll_v4 vmn = { 0x1FFFu, 0x1FFFu, 0x1FFFu, 0x1FFFu }, vmx = { 0, 0, 0, 0 };
    for (uint32_t k = 0; k < n; k++) {
        const u128 q = spu_ls_read128(ctx, r4w + 16u * k);
        racacit_coll_v4 w;
        __builtin_memcpy(&w, q._u32, 16);
        const racacit_coll_v4 x = ((w << 18) | (w >> 14)) & 0xFFFC1FFFu;
        const racacit_coll_v4 a = ((x << 9) | (x >> 23)) & 0x1FF0u, b = ((x << 18) | (x >> 14)) & 0x1FF0u, c = x & 0x1FFFu;
        vmn = __builtin_elementwise_min(vmn, __builtin_elementwise_min(a, __builtin_elementwise_min(b, c)));
        vmx = __builtin_elementwise_max(vmx, __builtin_elementwise_max(a, __builtin_elementwise_max(b, c)));
    }
    uint32_t mn = vmn[0], mx = vmx[0];
    for (int i = 1; i < 4; i++) { mn = vmn[i] < mn ? vmn[i] : mn; mx = vmx[i] > mx ? vmx[i] : mx; }
    return racacit_coll_span(r6w + mn, mx - mn, lo, hi);
}
/* spu_andbi with two 64-bit ANDs: the same bits in any byte order. The shared helper is a byte loop that clang
 * splits into 16 byte moves + ANDs + ORs here (~47 instructions a group). */
static inline u128 racacit_coll_andbi(u128 a, int32_t imm)
{
    const uint64_t m = 0x0101010101010101ull * (uint8_t)imm;
    u128 r;
    r._u64[0] = a._u64[0] & m;
    r._u64[1] = a._u64[1] & m;
    return r;
}

/* The loop. checked = 0: no limit test (worst case fits). checked = 1: give up (0) before the stores of a group whose
 * real end passes lim. Each copy is its own small function that loads the registers itself (as 0.2.0.45's single loop
 * did): inlined next to the decision code, clang spilled more in the loop on arm64 (241 instructions / 18 stack refs
 * a group against 223 / 12; 0.835 against 0.657 us for 32 groups on the Thor's X3). The group count is worked out
 * here from r5 again, the way the loop's own invariants do (v95 = 16n): passed in as a separate number, clang could
 * not tie it to v95 and kept both, which cost the same extra spills. */
static inline __attribute__((always_inline)) int racacit_coll_380_body(spu_context* SPU_RESTRICT ctx, const int checked,
                                                                      const uint32_t lim)
{
    const u128 r3 = ctx->gpr[3], r4 = ctx->gpr[4], r5 = ctx->gpr[5], r8 = ctx->gpr[8], r9 = ctx->gpr[9], r10 = ctx->gpr[10];
    const uint32_t r6w = ctx->gpr[6]._u32[0], r7w = ctx->gpr[7]._u32[0];
    const uint32_t r3w = r3._u32[0], p0 = r3w & SPU_LS_MASK;
    const uint32_t n = spu_andi(spu_ai(spu_shli(r5, 2), 15), -16)._u32[0] >> 4;
    if (n < 1 || n > 4096) return 0;          /* checked by the caller already */
    (void)lim; (void)p0; (void)r3w;
    /* invariants (the prologue's) */
    const u128 v78 = spu_shli(r5, 2);
    const u128 v90 = spu_ai(v78, 15);
    const u128 v95 = spu_andi(v90, -16);
    const u128 v99 = spu_a(r4, v95);
    const u128 v93 = spu_ilhu(0xfffc);
    const u128 v97 = spu_iohl(v93, 0x1fff);
    const u128 v87 = spu_clgti(r10, 0);
    const u128 v84 = spu_ila(0x10203);
    const u128 v94 = spu_shufb_aa(v87, v84);
    const u128 v105 = spu_andi(v94, -9);
    const u128 v111 = spu_sfi(v105, 9);
    const u128 v108 = spu_il(0x1ff0);
    const u128 v86 = spu_ls_read128(ctx, 0x10b50);
    const u128 v114 = spu_ai(v105, 18);
    const u128 v107 = spu_ls_read128(ctx, 0x10b40);
    const u128 v81 = spu_shli(r8, 3);
    const u128 v80 = spu_ls_read128(ctx, 0x10b90);
    const u128 v96 = spu_shufb(v81, r9, v80);
    const u128 v83 = spu_ls_read128(ctx, 0x10ba0);
    const u128 v98 = spu_shufb(v81, r9, v83);
    const u128 v117 = spu_ilhu(16);
    const u128 v121 = spu_iohl(v117, 48);
    const u128 v92 = spu_ls_read128(ctx, 0x10b60);
    const u128 v101 = spu_ls_read128(ctx, 0x10b70);
    const u128 v115 = spu_fsmbi(15);
    const u128 v118 = spu_il(1028);
    u128 R3 = r3, R9 = spu_ai(spu_sfi(v95, 0), 16), R15 = spu_ls_read128(ctx, 0x10BB0), R54 = spu_ls_read128(ctx, 0x10B80);
    for (uint32_t k = 0; k < n; k++) {   /* group k: 4 triangles, their packed indices at r4 + 16k */
        const uint32_t R9_m1_0 = R9._u32[0] + (uint32_t)(-16);
        const u128 t511 = spu_ls_read128(ctx, v99._u32[0] + R9_m1_0);
        const uint32_t t543_0 = racacit_coll_rotl(t511._u32[0], (uint32_t)(-14) & 31u), t543_1 = racacit_coll_rotl(t511._u32[1], (uint32_t)(-14) & 31u), t543_2 = racacit_coll_rotl(t511._u32[2], (uint32_t)(-14) & 31u), t543_3 = racacit_coll_rotl(t511._u32[3], (uint32_t)(-14) & 31u);
        const uint32_t t554_0 = t543_0 & v97._u32[0], t554_1 = t543_1 & v97._u32[1], t554_2 = t543_2 & v97._u32[2], t554_3 = t543_3 & v97._u32[3];
        const uint32_t t605_0 = racacit_coll_rotl(t554_0, v114._u32[0] & 31u);
        const uint32_t t616_0 = t605_0 & v108._u32[0];
        const u128 t623 = spu_ls_read128(ctx, r6w + t616_0);
        const uint32_t t595_0 = racacit_coll_rotl(t554_0, v111._u32[0] & 31u);
        const uint32_t t607_0 = t595_0 & v108._u32[0];
        const u128 t615 = spu_ls_read128(ctx, r6w + t607_0);
        const u128 t646 = spu_and(t623, t615);
        const u128 t620 = spu_ls_read128(ctx, r6w + t554_0);
        const u128 t650 = spu_and(t646, t620);
        const uint32_t t590_0 = t554_2;
        const uint32_t t610_0 = racacit_coll_rotl(t590_0, v114._u32[0] & 31u);
        const uint32_t t669_0 = t610_0 & v108._u32[0];
        const u128 t676 = spu_ls_read128(ctx, r6w + t669_0);
        const uint32_t t624_0 = racacit_coll_rotl(t590_0, v111._u32[0] & 31u);
        const uint32_t t653_0 = t624_0 & v108._u32[0];
        const u128 t673 = spu_ls_read128(ctx, r6w + t653_0);
        const u128 t688 = spu_and(t676, t673);
        const u128 t652 = spu_ls_read128(ctx, r6w + t590_0);
        const u128 t692 = spu_and(t688, t652);
        const u128 t697 = spu_shufb(t650, t692, v107);
        const uint32_t t606_0 = t554_1;
        const uint32_t t618_0 = racacit_coll_rotl(t606_0, v114._u32[0] & 31u);
        const uint32_t t632_0 = t618_0 & v108._u32[0];
        const u128 t666 = spu_ls_read128(ctx, r6w + t632_0);
        const uint32_t t640_0 = racacit_coll_rotl(t606_0, v111._u32[0] & 31u);
        const uint32_t t648_0 = t640_0 & v108._u32[0];
        const u128 t663 = spu_ls_read128(ctx, r6w + t648_0);
        const u128 t680 = spu_and(t666, t663);
        const u128 t659 = spu_ls_read128(ctx, r6w + t606_0);
        const u128 t686 = spu_and(t680, t659);
        const uint32_t t592_0 = t554_3;
        const uint32_t t628_0 = racacit_coll_rotl(t592_0, v114._u32[0] & 31u);
        const uint32_t t664_0 = t628_0 & v108._u32[0];
        const u128 t671 = spu_ls_read128(ctx, r6w + t664_0);
        const uint32_t t634_0 = racacit_coll_rotl(t592_0, v111._u32[0] & 31u);
        const uint32_t t661_0 = t634_0 & v108._u32[0];
        const u128 t668 = spu_ls_read128(ctx, r6w + t661_0);
        const u128 t684 = spu_and(t671, t668);
        const u128 t679 = spu_ls_read128(ctx, r6w + t592_0);
        const u128 t690 = spu_and(t684, t679);
        const u128 t695 = spu_shufb(t686, t690, v107);
        const u128 t705 = spu_shufb(t697, t695, v107);
        const u128 t588 = spu_rotqbii(t511, 0);
        const u128 t609 = spu_ls_read128(ctx, r7w + R15._u32[0]);
        const u128 t687 = spu_shufb(t588, t609, R54);
        const u128 t694 = spu_and(t687, v96);
        const u128 t698 = spu_ceqb(t694, v98);
        const u128 t702 = spu_xori(t698, 255);
        const u128 t714 = spu_orc(t705, t702);
        const u128 t722 = spu_ceqi(t714, 0);
        const u128 t727 = spu_and(t722, v121);
        const u128 t731 = spu_a(R3, t727);
        const u128 t732 = spu_rotqbyi(t727, 4);
        const u128 t739 = spu_a(t731, t732);
        const u128 t734 = spu_rotqbyi(t727, 8);
        const u128 t743 = spu_a(t739, t734);
        const u128 t738 = spu_rotqbyi(t727, 12);
        const u128 t758 = spu_a(t743, t738);
        const u128 t677 = spu_a(R54, v118);
        const u128 t761 = racacit_coll_andbi(t677, 31);
        const u128 t629 = spu_shufb(t615, t588, v86);
        if (checked && racacit_coll_end(p0, (t743._u32[0] - r3w) & 0xFFFFFu) > lim) return 0;   /* checked copy only */
        spu_ls_write128(ctx, R3._u32[0] + 0x10, t629);
        spu_ls_write128(ctx, R3._u32[0] + 0x20, t620);
        const u128 t701 = spu_shufb(t623, R15, v86);
        spu_ls_write128(ctx, R3._u32[0] + 0x0, t701);
        const u128 t685 = spu_rotqbii(t588, 0);
        const u128 t728 = spu_shufb(t663, t685, v92);
        spu_ls_write128(ctx, t731._u32[0] + 0x10, t728);
        spu_ls_write128(ctx, t731._u32[0] + 0x20, t659);
        const u128 t703 = spu_shufb(t666, R15, v92);
        spu_ls_write128(ctx, t731._u32[0] + 0x0, t703);
        spu_ls_write128(ctx, t739._u32[0] + 0x20, t652);
        const u128 t726 = spu_shufb(t673, t685, v101);
        spu_ls_write128(ctx, t739._u32[0] + 0x10, t726);
        const u128 t699 = spu_shufb(t676, R15, v101);
        spu_ls_write128(ctx, t739._u32[0] + 0x0, t699);
        const u128 t737 = spu_selb(t668, t685, v115);
        spu_ls_write128(ctx, t743._u32[0] + 0x10, t737);
        const u128 t700 = spu_selb(t671, R15, v115);
        spu_ls_write128(ctx, t743._u32[0] + 0x0, t700);
        spu_ls_write128(ctx, t743._u32[0] + 0x20, t679);
        R3 = t758; R54 = t761;
        R9 = spu_ai(R9, 16); R15 = spu_ai(R15, 4);
    }

    ctx->gpr[3] = spu_rotmi(R3, -20);        /* the kept count */
    return 1;
}
/* 0 (default): the checked copy serves the worst-case-fits path too (its limit test never fires there). Timed on the
 * Thor 2026-12-06, same state, 32 groups, mirrored: X3 0.540 us checked only against 0.618 with the plain copy (0.2.0.45
 * 0.657, lifted 0.82); mid core 0.830 against 0.951 (1.064, 1.42). Why the copy with the extra test is faster is not
 * known; it was measured, not reasoned. 1 = the plain copy back. */
#ifndef RACACIT_COLL_PLAIN_COPY
#define RACACIT_COLL_PLAIN_COPY 0
#endif
#if RACACIT_COLL_PLAIN_COPY
static __attribute__((noinline)) int racacit_coll_380_plain(spu_context* SPU_RESTRICT ctx)
{
    return racacit_coll_380_body(ctx, 0, 0);
}
#endif
static __attribute__((noinline)) int racacit_coll_380_checked(spu_context* SPU_RESTRICT ctx, uint32_t lim)
{
    return racacit_coll_380_body(ctx, 1, lim);
}

static int racacit_coll_380(spu_context* SPU_RESTRICT ctx)
{
    if (!racacit_coll_on()) { racacit_coll_count(RACACIT_COLL_OFF); return 0; }
    if (ctx->int_enable && (ctx->event_status & ctx->event_mask)) { racacit_coll_count(RACACIT_COLL_EVENT); return 0; }
    const u128 r3 = ctx->gpr[3], r4 = ctx->gpr[4], r5 = ctx->gpr[5];
    const uint32_t r6w = ctx->gpr[6]._u32[0], r7w = ctx->gpr[7]._u32[0];
    /* groups: the lifted loop counts r9 from 16 - ((4 * r5 + 15) & ~15) up to 0 in steps of 16 */
    const uint32_t n = spu_andi(spu_ai(spu_shli(r5, 2), 15), -16)._u32[0] >> 4;
    if (n < 1 || n > 4096) { racacit_coll_count(RACACIT_COLL_COUNT); return 0; }   /* 0: 2^28 lifted passes; never seen */
    const uint32_t a15 = spu_ls_read128(ctx, 0x10BB0)._u32[0];
    uint32_t ilo, ihi, vlo, vhi, flo, fhi;
    if (!racacit_coll_span(r4._u32[0], 16u * (n - 1), &ilo, &ihi)
        || !racacit_coll_span(r7w + a15, 4u * (n - 1), &flo, &fhi)) { racacit_coll_count(RACACIT_COLL_WRAP); return 0; }
    const uint32_t p0 = r3._u32[0] & SPU_LS_MASK, s0 = p0 & ~15u;
    const uint32_t worst = racacit_coll_end(p0, 48u * (4u * n - 1u));   /* every triangle kept */
    /* The tables at 0x10B40..0x10BBF (shuffles, masks, the flag offset) count as a read range too: a lifted rerun after
     * a checked run gives up reads them again (a complete plain run reads them once, before any store, as the lifted
     * prologue does). */
    uint32_t L = racacit_coll_limit(racacit_coll_limit(racacit_coll_limit((uint32_t)SPU_LS_SIZE, s0, 0x10B40u, 0x10BC0u),
                                                       s0, ilo, ihi), s0, flo, fhi);
    /* The vertex range: first the 8 KB bound; the exact pass over the indices only when that bound is what lowers L
     * (or wraps). */
    int path = RACACIT_COLL_FAST;
    const int vspan = racacit_coll_span(r6w, 0x1FFFu, &vlo, &vhi);
    if (!vspan || (worst > racacit_coll_limit(L, s0, vlo, vhi) && racacit_coll_limit(L, s0, vlo, vhi) < L)) {
        racacit_coll_count(RACACIT_COLL_VPASS);
        if (!racacit_coll_vrange(ctx, r4._u32[0], n, r6w, &vlo, &vhi)) { racacit_coll_count(RACACIT_COLL_WRAP); return 0; }
        path = RACACIT_COLL_FAST_V;
    }
    L = racacit_coll_limit(L, s0, vlo, vhi);
    if (worst <= L) {
        racacit_coll_count(path);
#if RACACIT_COLL_PLAIN_COPY
        return racacit_coll_380_plain(ctx);
#else
        return racacit_coll_380_checked(ctx, L);   /* never gives up here: each group ends at or before worst */
#endif
    }
    if (racacit_coll_380_checked(ctx, L)) { racacit_coll_count(RACACIT_COLL_CHECKED); return 1; }
    racacit_coll_count(RACACIT_COLL_GAVE_UP);
    return 0;
}

#endif /* RACACIT_NATIVE_COLL_H */
