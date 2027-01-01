/*
 * Photo mode, the game's side (the launcher's Photo mode mod, RACACIT_PHOTO_MODE=1).
 *
 * The runtime has the panel, the controls, the filters and the PNG writer
 * (tools/ps3recomp/libs/video/rsx_photo.c). Here is what only the game can do:
 *
 *   free camera  The camera manager (0xDE52C0 on the USA disc 1.00) is
 *                finished once a frame by func_004E60E4(mgr): it copies the
 *                active camera's lens (+0x90 field of view, +0x98 near ...)
 *                into mgr+0x2940.. and builds the projection from there
 *                (func_004E4EB8), then copies the camera's rows -- right,
 *                up, forward at mgr+0x28D0 / 0x28E0 / 0x28F0, the position at
 *                mgr+0x2900 -- and builds the view from them (func_00627BE8,
 *                the inverse at mgr+0x2910). Two hooks (rust/racit-lift
 *                patch-lift #31) let photo mode replace the lens and the rows
 *                just before each build, so the game's own cameras keep
 *                running underneath and take over again when it closes.
 *                Everything downstream (the render view, the sound listener)
 *                follows the free camera.
 *   time         set_time_scale: the float at [[0xD2D6C8] - 0x7F18] + 0xA0
 *                (func_0021EB64, the Lua binding, stores there). 0 stops the
 *                world, the picture keeps rendering.
 *   Ratchet      his moby and what is attached to it (the weapon in his
 *                hand), hidden one by one with the game's own moby hide
 *                (hero_hide below).
 *   HUD          the game's own HUD hide / show, as for its menus, plus the
 *                HUD elements and objective banner it leaves (hud_hide).
 *
 * The disc 1.00 lifts have the hooks (USA, and Europe through retarget.py):
 * in 1.20 they are never called, photo mode says it is not available, and
 * nothing here writes to the game.
 */
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "ppu_context.h"
#include "rsx_photo.h"

extern "C" uint8_t* vm_base;
extern "C" unsigned long long ps3_qpc_us(void);
extern "C" volatile unsigned g_racacit_movie_frames;   /* stubs.cpp: frames a movie has played */
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
void func_0016ACA4(ppu_context* ctx);   /* player r3 (0: the one playing) */
void func_00169E3C(ppu_context* ctx);   /* that player's HUD block; the HUD itself at +0x15850 */
void func_001E2AAC(ppu_context* ctx);   /* hide the HUD r3 */
void func_001E2C60(ppu_context* ctx);   /* show the HUD r3 again */
void func_00526838(ppu_context* ctx);   /* an object's component r4 (0xFB: what is attached) */
void func_005237B4(ppu_context* ctx);   /* hide moby r3 (r4: and what is attached; r5 = 1) */
void func_00523AD8(ppu_context* ctx);   /* show moby r3 (the same arguments) */

static inline uint32_t be32(uint32_t a) { const uint8_t* p = vm_base + a; return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline void wbe32(uint32_t a, uint32_t v) { uint8_t* p = vm_base + a; p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static inline float rdf(uint32_t a) { const uint32_t v = be32(a); float f; memcpy(&f, &v, 4); return f; }
static inline void wrf(uint32_t a, float f) { uint32_t v; memcpy(&v, &f, 4); wbe32(a, v); }
static inline bool guest_ptr(uint32_t a) { return a >= 0x10000u && a < 0x40000000u; }

static std::atomic<unsigned long long> s_hook_us{0};   /* the last frame the camera hooks ran */

/* func_004E60E4, before the projection is built from mgr+0x2940. */
extern "C" void racit_photo_lens(uint32_t mgr)
{
    s_hook_us.store(ps3_qpc_us(), std::memory_order_relaxed);
    if (!rsx_photo_active()) { float f = 0.0f; rsx_photo_fov(&f); return; }   /* (resets its state) */
    float fov = rdf(mgr + 0x2940u);
    if (!(fov > 1.0f && fov < 179.0f)) return;
    if (rsx_photo_fov(&fov)) wrf(mgr + 0x2940u, fov);
}

/* func_004E60E4, before the view is built from the rows at mgr+0x28D0. */
extern "C" void racit_photo_view(uint32_t mgr)
{
    float r[3], u[3], f[3], p[3];
    if (!rsx_photo_active()) { rsx_photo_view(r, u, f, p); return; }
    for (int i = 0; i < 3; i++) {
        r[i] = rdf(mgr + 0x28D0u + 4u * (uint32_t)i);
        u[i] = rdf(mgr + 0x28E0u + 4u * (uint32_t)i);
        f[i] = rdf(mgr + 0x28F0u + 4u * (uint32_t)i);
        p[i] = rdf(mgr + 0x2900u + 4u * (uint32_t)i);
    }
    for (int i = 0; i < 3; i++) if (!(p[i] == p[i]) || !(f[i] == f[i])) return;   /* NaN: leave the game's */
    if (!rsx_photo_view(r, u, f, p)) return;
    for (int i = 0; i < 3; i++) {
        wrf(mgr + 0x28D0u + 4u * (uint32_t)i, r[i]);
        wrf(mgr + 0x28E0u + 4u * (uint32_t)i, u[i]);
        wrf(mgr + 0x28F0u + 4u * (uint32_t)i, f[i]);
        wrf(mgr + 0x2900u + 4u * (uint32_t)i, p[i]);
    }
}

/* The time scale's address (0 when the game has not set it up). */
static uint32_t time_scale_ea(void)
{
    const uint32_t a = be32(0x00D2D6C8u);
    if (!guest_ptr(a)) return 0;
    const uint32_t b = be32(a - 0x7F18u);
    return guest_ptr(b) ? b + 0xA0u : 0;
}

/* One of the game's functions, called as a `bl` from the main thread's wait
 * would be (as stubs.cpp racacit_guest_call): on a fresh frame below the
 * caller's, r3-r5 in, r3 out, every register put back after. */
static uint32_t guest_call(ppu_context* ctx, void (*fn)(ppu_context*), uint32_t r3, uint32_t r4 = 0, uint32_t r5 = 0)
{
    uint64_t gpr[32], lr, ctr; double fpr[32]; u128 vr[32]; uint32_t cr, xer, fpscr, vscr;
    memcpy(gpr, ctx->gpr, sizeof gpr); memcpy(fpr, ctx->fpr, sizeof fpr); memcpy(vr, ctx->vr, sizeof vr);
    cr = ctx->cr; lr = ctx->lr; ctr = ctx->ctr; xer = ctx->xer; fpscr = ctx->fpscr; vscr = ctx->vscr;
    const uint32_t sp = (uint32_t)ctx->gpr[1], nsp = (sp - 0x1400u) & ~15u;
    wbe32(nsp, 0); wbe32(nsp + 4, sp);   /* back chain */
    ctx->gpr[1] = nsp; ctx->gpr[3] = r3; ctx->gpr[4] = r4; ctx->gpr[5] = r5;
    fn(ctx);
    while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf(ctx); }
    const uint32_t r = (uint32_t)ctx->gpr[3];
    memcpy(ctx->gpr, gpr, sizeof gpr); memcpy(ctx->fpr, fpr, sizeof fpr); memcpy(ctx->vr, vr, sizeof vr);
    ctx->cr = cr; ctx->lr = lr; ctx->ctr = ctr; ctx->xer = xer; ctx->fpscr = fpscr; ctx->vscr = vscr;
    return r;
}

/* A moby from its handle, as the game's hide/reveal (func_004FC108) finds
 * it: the table at [[0xD2F65C] - 0x7FFC] (TOC r2 0xD349C8 - 0x536C) has the
 * mobys' base at +0 and the highest index in use at +0x18 (the newest moby,
 * such as a gun just drawn, sits there), 0x180 bytes a moby; the low 16
 * bits of the handle index it and the moby's +0x44 must hold the handle. */
static uint32_t moby_of(uint32_t handle)
{
    const uint32_t a = be32(0x00D2F65Cu);
    if (!guest_ptr(a)) return 0;
    const uint32_t t = be32(a - 0x7FFCu);
    if (!guest_ptr(t)) return 0;
    const uint32_t base = be32(t), idx = handle & 0xFFFFu;
    if (!guest_ptr(base) || idx > be32(t + 0x18u)) return 0;   /* as func_005237B4's walk: only above it is out */
    const uint32_t m = base + idx * 0x180u;
    return be32(m + 0x44u) == handle ? m : 0;
}
static inline bool moby_hidden(uint32_t m) { return (be32(m + 0x68u) & 2u) != 0; }   /* func_005237B4 sets it */

/* Ratchet and what is attached to him (the weapon in his hand, Clank on his
 * back): each moby that is showing is hidden on its own (r4 = 0) and only
 * those are shown again, so a part the game keeps hidden stays hidden. The
 * game's Lua hide(h) / reveal(h) default to "and what is attached", and
 * reveal would show every attached part. Ratchet is the player's moby
 * (player+0x14, as get_hero's code func_0021B3A0 reads it); what is attached
 * is component 0xFB of the moby's object: list at +0, count at +4, 0x30 an
 * entry, the moby's handle at +0x10 (as func_005237B4 walks it). */
static void hero_hide(ppu_context* ctx, bool hide, uint32_t L)
{
    static uint32_t ours[33], ours_L;
    static int n_ours;
    if (!hide) {
        if (L != ours_L) n_ours = 0;   /* another level since: nothing of ours left */
        int shown = 0;
        for (int i = 0; i < n_ours; i++) {
            const uint32_t m = moby_of(ours[i]);
            if (m && moby_hidden(m)) { guest_call(ctx, func_00523AD8, m, 0, 1); shown++; }
        }
        fprintf(stderr, "[photo] Ratchet shown again (%d of %d mobys)%c", shown, n_ours, 10);
        n_ours = 0;
        return;
    }
    n_ours = 0; ours_L = L;
    const uint32_t player = guest_call(ctx, func_0016ACA4, 0);
    const uint32_t moby = guest_ptr(player) ? be32(player + 0x14u) : 0;
    if (!guest_ptr(moby) || moby_of(be32(moby + 0x44u)) != moby) {
        fprintf(stderr, "[photo] no hero moby (player %08X, moby %08X)%c", player, moby, 10);
        return;
    }
    if (!moby_hidden(moby)) { guest_call(ctx, func_005237B4, moby, 0, 1); ours[n_ours++] = be32(moby + 0x44u); }
    const uint32_t owner = be32(moby + 0x40u);
    const uint32_t att = guest_ptr(owner) ? guest_call(ctx, func_00526838, owner, 0xFB) : 0;
    uint32_t count = 0; int seen = 0, hid = 0;
    if (guest_ptr(att)) {
        const uint32_t list = be32(att);
        count = be32(att + 4u);
        for (uint32_t j = 0; guest_ptr(list) && j < count && j < 64; j++) {
            const uint32_t handle = be32(list + j * 0x30u + 0x10u), m = moby_of(handle);
            if (!m) continue;
            seen++;
            if (moby_hidden(m)) continue;   /* the game keeps it hidden */
            guest_call(ctx, func_005237B4, m, 0, 1);
            if (n_ours < 33) ours[n_ours++] = handle;
            hid++;
        }
    }
    fprintf(stderr, "[photo] Ratchet hidden (moby %08X): %u attached, %d found, %d hidden here%c", moby, count, seen, hid, 10);
}

/* The HUD. func_00169E3C(player) is the player's HUD block:
 *  - +0x15850 the HUD proper (weapon, health...), which the game hides for its
 *    menus and cut scenes with func_001E2AAC and shows with func_001E2C60. Its
 *    byte +0xA5: 0 shown, 1 hidden, 3 hidden and locked (both leave that
 *    alone; the show also waits while func_0004B860 keeps the HUD off).
 *  - HUD elements the game starts with func_004F22EC (+0x3C = 2, +0x5C = 1)
 *    and stops with func_004F2300 (both 0), at the offsets below (every
 *    blk + constant those two are called with; the menus stop +0xFB8 and
 *    +0x22744 right after hiding +0x15850).
 *  - the objective banner: mission_hud_enable's byte (func_0029AA20) at
 *    [[0xD2D704] - 0x7FF4] (TOC r2 0xD349C8 - 0x72C4).
 * While photo mode is open each is off if it was on; on close each is put back
 * as it was, unless the game has changed it since. */
static const uint32_t k_hud_elems[] = { 0x0u, 0xFB8u, 0x259Cu, 0x17BF0u, 0x1FE40u, 0x216B0u, 0x22208u, 0x22744u,
                                        0x3EA00u, 0x44238u, 0x44568u };
static const int N_HUD_ELEMS = (int)(sizeof k_hud_elems / sizeof k_hud_elems[0]);

static uint32_t mission_hud_ea(void)
{
    const uint32_t a = be32(0x00D2D704u);
    if (!guest_ptr(a)) return 0;
    const uint32_t b = be32(a - 0x7FF4u);
    return guest_ptr(b) ? b : 0;
}

/* func_001E2AAC / func_001E2C60 go through the HUD's parts at +0x0..+0x20
 * without a check, so the HUD is only touched once all of them are there. */
static bool hud_ready(uint32_t hud)
{
    for (uint32_t o = 0; o <= 0x20u; o += 4) if (!guest_ptr(be32(hud + o))) return false;
    return true;
}

static void hud_hide(ppu_context* ctx, bool active, uint32_t L)
{
    static bool hidden, others, told;      /* +0x15850 hidden by us; the rest done for this opening; logged why not */
    static uint32_t our_L, our_blk;
    static uint32_t elem_was[16][2]; static bool elem_ours[16];
    static uint32_t mission_ea; static uint8_t mission_was; static bool mission_ours;
    if (active ? (hidden && others) : !(hidden || others)) return;   /* nothing to do this frame */
    if (!L || (!active && L != our_L)) { hidden = others = false; return; }   /* no level, or another one since */
    const uint32_t player = guest_call(ctx, func_0016ACA4, 0);
    const uint32_t blk = guest_ptr(player) ? guest_call(ctx, func_00169E3C, player) : 0;
    if (!guest_ptr(blk)) { if (!active) hidden = others = false; return; }
    const uint32_t hud = blk + 0x15850u;   /* lis 1; addi 0x5850 at every call site */
    if (active) {
        if (!others) {
            others = true; our_L = L; our_blk = blk; told = false;
            int off = 0;
            for (int i = 0; i < N_HUD_ELEMS; i++) {
                const uint32_t e = blk + k_hud_elems[i];
                const uint32_t s3c = be32(e + 0x3Cu), s5c = be32(e + 0x5Cu);
                elem_ours[i] = false;
                if (s3c == 0 && s5c == 0) continue;
                fprintf(stderr, "[photo] HUD element +0x%X was %u/%u%c", k_hud_elems[i], s3c, s5c, 10);
                if (s3c > 8 || s5c > 1) continue;   /* not an element's state: leave it */
                elem_was[i][0] = s3c; elem_was[i][1] = s5c; elem_ours[i] = true;
                wbe32(e + 0x3Cu, 0); wbe32(e + 0x5Cu, 0);   /* func_004F2300 */
                off++;
            }
            mission_ea = mission_hud_ea(); mission_ours = false;
            if (mission_ea && vm_base[mission_ea]) {
                mission_was = vm_base[mission_ea]; vm_base[mission_ea] = 0; mission_ours = true;
            }
            fprintf(stderr, "[photo] HUD: %d elements stopped, objective banner %s%c", off, mission_ours ? "off" : "was off", 10);
        }
        if (hidden) return;
        if (vm_base[hud + 0xA5u] != 0 || !hud_ready(hud)) {   /* not showing, or not built: checked again next frame */
            if (!told) {
                told = true;
                fprintf(stderr, "[photo] HUD not hidden yet: state %u, parts %08X %08X %08X %08X %08X %08X %08X %08X %08X%c",
                        (unsigned)vm_base[hud + 0xA5u], be32(hud), be32(hud + 4u), be32(hud + 8u), be32(hud + 0xCu), be32(hud + 0x10u),
                        be32(hud + 0x14u), be32(hud + 0x18u), be32(hud + 0x1Cu), be32(hud + 0x20u), 10);
            }
            return;
        }
        guest_call(ctx, func_001E2AAC, hud);
        hidden = true;
        fprintf(stderr, "[photo] HUD hidden (state now %u)%c", (unsigned)vm_base[hud + 0xA5u], 10);
        return;
    }
    if (others && blk == our_blk) {
        int back = 0;
        for (int i = 0; i < N_HUD_ELEMS; i++) {
            const uint32_t e = blk + k_hud_elems[i];
            if (!elem_ours[i] || be32(e + 0x3Cu) != 0 || be32(e + 0x5Cu) != 0) continue;   /* the game's since */
            wbe32(e + 0x3Cu, elem_was[i][0]); wbe32(e + 0x5Cu, elem_was[i][1]);
            back++;
        }
        if (mission_ours && mission_ea == mission_hud_ea() && vm_base[mission_ea] == 0) vm_base[mission_ea] = mission_was;
        fprintf(stderr, "[photo] HUD: %d elements put back%c", back, 10);
    }
    others = false;
    if (hidden) {
        if (vm_base[hud + 0xA5u] == 1 && hud_ready(hud)) guest_call(ctx, func_001E2C60, hud);
        hidden = false;
        fprintf(stderr, "[photo] HUD shown again (state now %u)%c", (unsigned)vm_base[hud + 0xA5u], 10);
    }
}

/* Once a frame on the main game thread (racacit_wait_begin), L the level's
 * Lua main thread (0 = none yet). */
void racacit_photo_tick(ppu_context* ctx, uint32_t L)
{
    if (!rsx_photo_enabled()) return;
    const unsigned long long now = ps3_qpc_us();
    const unsigned long long hook = s_hook_us.load(std::memory_order_relaxed);
    const bool hooked = hook && now - hook < 1000000ull;
    static unsigned movie_seen; static unsigned long long movie_us;
    const unsigned mf = g_racacit_movie_frames;
    if (mf != movie_seen) { movie_seen = mf; movie_us = now; }
    const bool movie = movie_us && now - movie_us < 500000ull;
    if (hooked) rsx_photo_title_caps(RSX_PHOTO_CAP_TIME | RSX_PHOTO_CAP_HERO);
    if (!hooked) rsx_photo_title_allow(0, "this version of the game does not have it yet");
    else if (!L) rsx_photo_title_allow(0, "not in a level");
    else if (movie) rsx_photo_title_allow(0, "a movie is playing");
    else rsx_photo_title_allow(1, nullptr);

    rsx_photo_scene sc;
    rsx_photo_title_scene(&sc);
    /* What photo mode changed, to put back when it closes or the option changes. */
    static bool ts_set; static float ts_old, ts_ours;
    static bool hero_hidden;
    if (!hooked) return;   /* not this game version's addresses: write nothing */
    const uint32_t ts = time_scale_ea();
    if (sc.active && ts) {
        if (!ts_set) { ts_old = rdf(ts); ts_set = true; ts_ours = -1.0f; }
        const float want = sc.time_mode == 0 ? 0.0f : sc.time_mode == 1 ? ts_old * 0.25f : ts_old;
        if (want != ts_ours) fprintf(stderr, "[photo] time scale %.2f (the game's %.2f)%c", (double)want, (double)ts_old, 10);
        if (rdf(ts) != want) wrf(ts, want);
        ts_ours = want;
    } else if (ts_set) {
        ts_set = false;
        if (ts && rdf(ts) == ts_ours) wrf(ts, ts_old);   /* unless the game has set its own since */
        fprintf(stderr, "[photo] time scale back to %.2f%c", (double)ts_old, 10);
    }
    const bool hide = sc.active && sc.hide_hero && L;
    if (hide != hero_hidden && L) {
        hero_hidden = hide;
        hero_hide(ctx, hide, L);
    }
    hud_hide(ctx, sc.active, L);
}
