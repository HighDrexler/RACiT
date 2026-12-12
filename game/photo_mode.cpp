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
 *   Ratchet      hide(get_hero()) / reveal(get_hero()), the level's Lua.
 *
 * Only the USA disc 1.00 lift has the hooks: elsewhere (1.20, the European
 * disc) they are never called, photo mode says it is not available, and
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
int racacit_photo_lua(ppu_context* ctx, const char* code);   /* stubs.cpp: on the level's Lua, quiet */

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
        racacit_photo_lua(ctx, hide ? "local h = get_hero() if h then hide(h) end"
                                    : "local h = get_hero() if h then reveal(h) end");
    }
}
