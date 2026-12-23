/*
 * Photo mode, the game's side (the launcher's Photo mode mod, RACACIT_PHOTO_MODE=1).
 *
 * The runtime has the panel, the controls, the filters and the PNG writer
 * (tools/ps3recomp/libs/video/rsx_photo.c, shared with A Crack in Time). Here
 * is what only the game can do:
 *
 *   free camera  The camera manager is finished once a frame by
 *                func_00758134(mgr = r31) (and the lifter's copy
 *                func_00758138): it copies the active camera's lens (+0x90
 *                field of view, +0x98 ...) into mgr+0x2B80.. and builds the
 *                projection from there (func_007577A0), then copies the
 *                camera's rows -- right, up, forward at mgr+0x2B00 / 0x2B10 /
 *                0x2B20, the position at mgr+0x2B30 -- and builds the view
 *                from them (func_006786D8, the inverse at mgr+0x2B40).
 *                scripts/patch_lift_nexus.py #12 calls nexus_photo_lens and
 *                nexus_photo_view just before each build, so photo mode
 *                replaces the lens and the rows for that frame while the
 *                game's own cameras keep running underneath.
 *   time         set_time_scale (Lua binding func_00285B68 -> func_001F3900)
 *                stores the float at 0xD904B4 (0..2, 1 = normal). 0 stops the
 *                world, the picture keeps rendering.
 *   Ratchet      hide_heroes / show_heroes (func_001FD224 / func_001FD2B0,
 *                the Lua bindings' code, no arguments), called here as the
 *                game's own code would; the hero count (func_0012433C) says
 *                whether there is a level to take pictures of. hide_heroes
 *                hides each hero's own moby only (func_00782DD8(moby, 0)), so
 *                the weapon in his hand stays drawn: the mobys attached to a
 *                hero (component 0xFB of its object, see hero_attached) are
 *                hidden here one by one. hero_hide_weapons (func_0020C944:
 *                r3 = a POINTER to the hero's handle; the hero class's +0x2C,
 *                func_00128D34) is not used: its reveal would also show
 *                weapons the game keeps hidden.
 *   HUD          show_hud's code: func_0051DCF0 returns the HUD manager,
 *                func_0021BE2C(show, r4) shows or hides it (func_00541990
 *                keeps "shown" in the byte at hud+0x5665). Hidden while photo
 *                mode is open if it was shown, shown again when it closes.
 *
 * The lens hook is also photo mode's tick: it runs once a frame on the main
 * game thread while a level's camera is running, so a menu, a load or a movie
 * (no level camera) leaves photo mode's "can open" report stale and the
 * runtime refuses or closes it.
 */
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "ppu_context.h"
#include "rsx_photo.h"

extern "C" uint8_t* vm_base;
extern "C" unsigned long long ps3_qpc_us(void);
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
void func_001FD224(ppu_context* ctx);   /* hide_heroes */
void func_001FD2B0(ppu_context* ctx);   /* show_heroes */
void func_0012433C(ppu_context* ctx);   /* the hero count */
void func_00124AE4(ppu_context* ctx);   /* hero number r3 */
void func_00785EE0(ppu_context* ctx);   /* an object's component r4 (0xFB: what is attached) */
void func_00782DD8(ppu_context* ctx);   /* hide moby r3 (r4: and what is attached) */
void func_00782CEC(ppu_context* ctx);   /* show moby r3 (r4: and what is attached) */
void func_0051DCF0(ppu_context* ctx);   /* the HUD manager */
void func_0021BE2C(ppu_context* ctx);   /* show_hud(show, r4) */

static inline uint32_t be32(uint32_t a) { const uint8_t* p = vm_base + a; return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline void wbe32(uint32_t a, uint32_t v) { uint8_t* p = vm_base + a; p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static inline float rdf(uint32_t a) { const uint32_t v = be32(a); float f; memcpy(&f, &v, 4); return f; }
static inline void wrf(uint32_t a, float f) { uint32_t v; memcpy(&v, &f, 4); wbe32(a, v); }

static const uint32_t TIME_SCALE = 0x00D904B4u;
static std::atomic<unsigned long long> s_lens_us{0};   /* the last frame the lens hook ran */

/* One of the game's functions, called from a hook as a `bl` there would: on
 * a fresh frame below the caller's, every register put back after. Returns r3.
 * arg: r3 for it (none if out is given). out: r3 = a word in the gap between
 * the new frame and the caller's (the callee's own frame sits below), holding
 * *out, read back into *out afterwards (the game passes handles this way). */
static uint32_t guest_call(ppu_context* ctx, void (*fn)(ppu_context*), const uint32_t* arg = nullptr, uint32_t* out = nullptr,
                           const uint32_t* arg4 = nullptr)
{
    uint64_t gpr[32], lr, ctr; double fpr[32]; u128 vr[32]; uint32_t cr, xer, fpscr, vscr;
    memcpy(gpr, ctx->gpr, sizeof gpr); memcpy(fpr, ctx->fpr, sizeof fpr); memcpy(vr, ctx->vr, sizeof vr);
    cr = ctx->cr; lr = ctx->lr; ctr = ctx->ctr; xer = ctx->xer; fpscr = ctx->fpscr; vscr = ctx->vscr;
    const uint32_t sp = (uint32_t)ctx->gpr[1], nsp = (sp - 0x400u) & ~15u, slot = nsp + 0x200u;
    wbe32(nsp, 0); wbe32(nsp + 4, sp);   /* back chain */
    ctx->gpr[1] = nsp;
    if (out) { wbe32(slot, *out); ctx->gpr[3] = slot; }
    else if (arg) ctx->gpr[3] = *arg;
    if (arg4) ctx->gpr[4] = *arg4;
    fn(ctx);
    while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf(ctx); }
    const uint32_t r3 = (uint32_t)ctx->gpr[3];
    if (out) *out = be32(slot);
    memcpy(ctx->gpr, gpr, sizeof gpr); memcpy(ctx->fpr, fpr, sizeof fpr); memcpy(ctx->vr, vr, sizeof vr);
    ctx->cr = cr; ctx->lr = lr; ctx->ctr = ctr; ctx->xer = xer; ctx->fpscr = fpscr; ctx->vscr = vscr;
    return r3;
}

/* A moby from its handle: the low 16 bits index the moby table (base at
 * 0xF8D584, size at 0xF8D5A0, 0x180 bytes a moby), and the moby's own +0x44
 * must hold the same handle (as func_00782DD8 checks). 0 if gone. */
static uint32_t moby_of(uint32_t handle)
{
    const uint32_t idx = handle & 0xFFFFu;
    if (idx >= be32(0x00F8D5A0u)) return 0;
    const uint32_t m = be32(0x00F8D584u) + idx * 0x180u;
    return m && be32(m + 0x44u) == handle ? m : 0;
}

/* The mobys attached to the heroes (the weapon in Ratchet's hand among them):
 * hide_heroes hides each hero's moby with func_00782DD8(moby, 0), and the 0
 * means "not what is attached to it". Hidden here one by one, only those
 * showing, and only those shown again, so a weapon the game keeps hidden stays
 * hidden after photo mode. */
static void hero_attached(ppu_context* ctx, bool hide, uint32_t heroes)
{
    static uint32_t ours[32];
    static int n_ours;
    const uint32_t zero = 0;
    if (!hide) {
        int shown = 0;
        for (int i = 0; i < n_ours; i++) {
            uint32_t m = moby_of(ours[i]);
            if (m && (be32(m + 0x68u) & 1u)) { guest_call(ctx, func_00782CEC, &m, nullptr, &zero); shown++; }
        }
        if (n_ours) fprintf(stderr, "[photo] %d of %d attached parts shown again%c", shown, n_ours, 10);
        n_ours = 0;
        return;
    }
    n_ours = 0;
    for (uint32_t h = 0; h < heroes && h < 4; h++) {
        const uint32_t hero = guest_call(ctx, func_00124AE4, &h);
        const uint32_t moby = hero ? be32(hero + 0x4Cu) : 0;
        if (!moby || !(be32(moby + 0x68u) & 1u)) continue;   /* hide_heroes left this one */
        const uint32_t owner = be32(moby + 0x40u), fb = 0xFB;
        const uint32_t att = owner ? guest_call(ctx, func_00785EE0, &owner, nullptr, &fb) : 0;
        if (!att) { fprintf(stderr, "[photo] hero %u: nothing attached%c", h, 10); continue; }
        const uint32_t list = be32(att), count = be32(att + 4u);
        int seen = 0, hid = 0;
        for (uint32_t j = 0; j < count && j < 64; j++) {
            const uint32_t handle = be32(list + j * 0x30u + 0x10u);
            uint32_t m = moby_of(handle);
            if (!m) continue;
            seen++;
            if (be32(m + 0x68u) & 1u) continue;   /* already hidden by the game */
            guest_call(ctx, func_00782DD8, &m, nullptr, &zero);
            if (n_ours < 32) ours[n_ours++] = handle;
            hid++;
        }
        fprintf(stderr, "[photo] hero %u (moby %08X): %u attached, %d found, %d hidden here%c", h, moby, count, seen, hid, 10);
    }
}

/* Once a frame, from the lens hook (the main game thread). */
static void photo_tick(ppu_context* ctx)
{
    const unsigned long long now = ps3_qpc_us();
    static unsigned long long tick_us, count_us;
    if (now - tick_us < 2000ull) return;   /* a second camera manager in the same frame */
    tick_us = now;
    static uint32_t heroes;
    if (now - count_us > 250000ull) { count_us = now; heroes = guest_call(ctx, func_0012433C); }
    rsx_photo_title_caps(RSX_PHOTO_CAP_TIME | RSX_PHOTO_CAP_HERO);
    if (!heroes || heroes > 4) rsx_photo_title_allow(0, "not in a level");
    else rsx_photo_title_allow(1, nullptr);

    rsx_photo_scene sc;
    rsx_photo_title_scene(&sc);
    /* What photo mode changed, to put back when it closes or the option changes. */
    static bool ts_set; static float ts_old, ts_ours;
    static bool hero_hidden;
    if (sc.active) {
        if (!ts_set) {
            ts_old = rdf(TIME_SCALE); ts_set = true; ts_ours = -1.0f;
            if (!(ts_old >= 0.0f && ts_old <= 2.0f)) ts_old = 1.0f;
        }
        const float want = sc.time_mode == 0 ? 0.0f : sc.time_mode == 1 ? ts_old * 0.25f : ts_old;
        if (want != ts_ours) fprintf(stderr, "[photo] time scale %.2f (the game's %.2f)%c", (double)want, (double)ts_old, 10);
        if (rdf(TIME_SCALE) != want) wrf(TIME_SCALE, want);
        ts_ours = want;
    } else if (ts_set) {
        ts_set = false;
        if (rdf(TIME_SCALE) == ts_ours) wrf(TIME_SCALE, ts_old);   /* unless the game has set its own since */
        fprintf(stderr, "[photo] time scale back to %.2f%c", (double)ts_old, 10);
    }
    const bool hide = sc.active && sc.hide_hero && heroes;
    if (hide != hero_hidden) {
        hero_hidden = hide;
        guest_call(ctx, hide ? func_001FD224 : func_001FD2B0);
        hero_attached(ctx, hide, heroes);
        fprintf(stderr, "[photo] %s%c", hide ? "heroes hidden" : "heroes shown again", 10);
    }
    /* The HUD: hidden the whole time photo mode is open, if it was showing. */
    static bool hud_hidden;
    if (sc.active != hud_hidden) {
        const uint32_t hud = guest_call(ctx, func_0051DCF0);
        if (hud && sc.active && vm_base[hud + 0x5665u]) {
            const uint32_t off = 0, instant = 1;
            guest_call(ctx, func_0021BE2C, &off, nullptr, &instant);
            hud_hidden = true;
            fprintf(stderr, "[photo] HUD hidden (shown flag now %u)%c", (unsigned)vm_base[hud + 0x5665u], 10);
        } else if (hud && !sc.active) {
            const uint32_t on = 1, instant = 1;
            guest_call(ctx, func_0021BE2C, &on, nullptr, &instant);
            hud_hidden = false;
            fprintf(stderr, "[photo] HUD shown again (shown flag now %u)%c", (unsigned)vm_base[hud + 0x5665u], 10);
        } else if (!sc.active) hud_hidden = false;
    }
}

/* func_00758134 / func_00758138, before the projection is built from mgr+0x2B80. */
extern "C" void nexus_cheats_tick(ppu_context* ctx);   /* cheats.cpp: same thread, every frame in a level */
extern "C" void nexus_state_play(ppu_context* ctx);    /* nexus_state.cpp: the companion screen's equip */
extern "C" void nexus_photo_lens(ppu_context* ctx)
{
    nexus_cheats_tick(ctx);
    nexus_state_play(ctx);
    if (!rsx_photo_enabled()) return;
    const uint32_t mgr = (uint32_t)ctx->gpr[31];
    {   const unsigned long long now = ps3_qpc_us(), last = s_lens_us.exchange(now, std::memory_order_relaxed);
        if (!last || now - last > 2000000ull) fprintf(stderr, "[photo] level camera running (photo mode can open)%c", 10); }
    photo_tick(ctx);
    if (!rsx_photo_active()) { float f = 0.0f; rsx_photo_fov(&f); return; }   /* (resets its state) */
    float fov = rdf(mgr + 0x2B80u);
    static int said;
    if (!said) { said = 1; fprintf(stderr, "[photo] the game's field of view %.1f%c", (double)fov, 10); }
    if (!(fov > 1.0f && fov < 179.0f)) return;
    if (rsx_photo_fov(&fov)) wrf(mgr + 0x2B80u, fov);
}

/* func_00758134 / func_00758138, before the view is built from the rows at mgr+0x2B00. */
extern "C" void nexus_photo_view(ppu_context* ctx)
{
    float r[3], u[3], f[3], p[3];
    if (!rsx_photo_enabled()) return;
    if (!rsx_photo_active()) { rsx_photo_view(r, u, f, p); return; }
    const uint32_t mgr = (uint32_t)ctx->gpr[31];
    for (int i = 0; i < 3; i++) {
        r[i] = rdf(mgr + 0x2B00u + 4u * (uint32_t)i);
        u[i] = rdf(mgr + 0x2B10u + 4u * (uint32_t)i);
        f[i] = rdf(mgr + 0x2B20u + 4u * (uint32_t)i);
        p[i] = rdf(mgr + 0x2B30u + 4u * (uint32_t)i);
    }
    for (int i = 0; i < 3; i++) if (!(p[i] == p[i]) || !(f[i] == f[i])) return;   /* NaN: leave the game's */
    if (!rsx_photo_view(r, u, f, p)) return;
    for (int i = 0; i < 3; i++) {
        wrf(mgr + 0x2B00u + 4u * (uint32_t)i, r[i]);
        wrf(mgr + 0x2B10u + 4u * (uint32_t)i, u[i]);
        wrf(mgr + 0x2B20u + 4u * (uint32_t)i, f[i]);
        wrf(mgr + 0x2B30u + 4u * (uint32_t)i, p[i]);
    }
}

/* Once a frame from the game's clock (stubs.cpp nexus_clock_smooth), level or
 * not: with no level camera running (a menu, a load, a movie) photo mode is
 * told there is nothing to take pictures of. */
extern "C" void nexus_photo_frame(void)
{
    if (!rsx_photo_enabled()) return;
    const unsigned long long t = s_lens_us.load(std::memory_order_relaxed);
    if (!t || ps3_qpc_us() - t > 300000ull) rsx_photo_title_allow(0, "not in a level");
}
