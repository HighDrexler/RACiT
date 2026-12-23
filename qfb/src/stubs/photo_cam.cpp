/*
 * photo_cam.cpp -- RACiT photo mode, the game's side (src/ui/tod_photo.h).
 *
 * free camera  func_005996D8(r3 = camera C, r4 = M) runs once a frame for each camera: it copies the 4x4 world matrix M
 *              (rows +0 / +0x10 / +0x20, the position at +0x30) to C+0xD0, its inverse (the view) to C+0x90 and the
 *              view-projection, view x the projection at C+0x110, to C+0x150 (func_00250178), then tail-calls the frustum
 *              (func_005994E0, C+0x200). The render camera is the object at 0x1072BB80 (src/stubs/aspect_hor.cpp). It is
 *              renamed *_lifted (CMakeLists.txt, tod_lift_rename) and wrapped here: while photo mode is open M is the free
 *              camera's for the call -- put back after it, so the game's own cameras run on underneath and take over again
 *              when it closes -- and the projection's P00 / P11 are scaled for its field of view. The culling follows.
 *              Which of M's rows is right, up and forward (and their signs, and the world's handedness) is not assumed:
 *              on the first frame after opening it is read from the view-projection the game itself built.
 *   time       clock 3 (the world's) of the timer object 0x10731D00: its scale at +0xA0, which the game's Lua
 *              time_set_scale writes (func_002773E8). 0 stops the world, the picture keeps rendering.
 *   Ratchet    his entity and what is attached to it (component 0xBB of its object: the list the game's own hide()
 *              walks, func_0068E2A0) get the game's hidden bit (entity +0x68 bit 0), each part that is showing on its
 *              own, and only those are shown again; set again at every tick while hidden, for a part the game shows
 *              again by itself.
 *   HUD        the renderer leaves out the Anark UI's draws (g_rsx_photo_hide_ui, set by tod_photo_open).
 * It may open while a level plays: the hero is there, no pause or quick select ([0x10731D00] = 0), no cut scene
 * ([0x101B88E0 + 0x74] = 0) and no movie.
 */
#include "ppu_recomp.h"

#include <atomic>
#include <initializer_list>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui/tod_photo.h"

extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
extern "C" PPU_THREAD_LOCAL ppu_context* g_active_ctx;
extern "C" uint32_t tod_hero_handle(void);            /* tod_cheat.cpp */
extern "C" uint64_t tod_gcall(void (*fn)(ppu_context*), uint64_t a0, uint64_t a1);   /* tod_cheat.cpp: a guest call */
extern "C" void tod_cheat_arm(void);                  /* tod_cheat.cpp: runs the poller (its entity scan finds the hero) */
extern "C" int rsx_present_frame_video(void);         /* rsx_draw_engine.c: a movie is on */
extern "C" unsigned long long ps3_qpc_us(void);
void func_005996D8_lifted(ppu_context* ctx);

namespace {

const uint32_t kRenderCam = 0x1072BB80u;
const uint32_t kTimeScale = 0x10731DA0u;   /* the timer object 0x10731D00, clock 3 (+0xA0): its scale at +0 */

inline float rdf(uint32_t a) { uint32_t u = vm_read32(a); float f; memcpy(&f, &u, 4); return f; }
inline void  wrf(uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); vm_write32(a, u); }

std::atomic<unsigned long long> s_hook_us{ 0 };

/* The camera's axes in M: rows ax[0] right, ax[1] up, ax[2] forward, each times sg[] gives the screen's direction; hd the
 * world's handedness (+1: right = up x forward with Y up). 0 = not read yet for this opening. */
int s_axes;
int s_ax[3]; float s_sg[3]; float s_hd = 1.0f;
/* The projection's P00 / P11 as the game had them, and as photo mode wrote them. */
bool s_proj_set; float s_p_orig[2], s_p_ours[2];

void xform(const float* m, const float v[3], int conv, float out[4])
{
    const float v4[4] = { v[0], v[1], v[2], 1.0f };
    for (int j = 0; j < 4; j++) {
        float s = 0.0f;
        for (int i = 0; i < 4; i++) s += conv == 0 ? v4[i] * m[i * 4 + j] : m[j * 4 + i] * v4[i];
        out[j] = s;
    }
}

/* From the game's M and the view-projection it gave: which row is the screen's right / up / forward. */
bool detect_axes(const float* M, const float* VP)
{
    const float pos[3] = { M[12], M[13], M[14] };
    float ax[3][3];
    for (int i = 0; i < 3; i++) {
        const float l = sqrtf(M[i * 4] * M[i * 4] + M[i * 4 + 1] * M[i * 4 + 1] + M[i * 4 + 2] * M[i * 4 + 2]);
        if (!(l > 1e-4f)) { fprintf(stderr, "[photo] camera axes: row %d is empty\n", i); return false; }
        for (int k = 0; k < 3; k++) ax[i][k] = M[i * 4 + k] / l;
    }
    /* the multiply that sends the camera's own position to x = y = w = 0 */
    int conv = 0; float best = 1e30f;
    for (int c = 0; c < 2; c++) {
        float o[4]; xform(VP, pos, c, o);
        float scale = 1e-6f;
        for (int i = 0; i < 3; i++) {
            const float p[3] = { pos[0] + 10.0f * ax[i][0], pos[1] + 10.0f * ax[i][1], pos[2] + 10.0f * ax[i][2] };
            float q[4]; xform(VP, p, c, q);
            scale = fmaxf(scale, fmaxf(fabsf(q[3]), fmaxf(fabsf(q[0]), fabsf(q[1]))));
        }
        const float rel = (fabsf(o[0]) + fabsf(o[1]) + fabsf(o[3])) / scale;
        if (rel < best) { best = rel; conv = c; }
    }
    /* forward: the row along which w grows */
    float wv[3]; int fi = 0;
    for (int i = 0; i < 3; i++) {
        const float p[3] = { pos[0] + 10.0f * ax[i][0], pos[1] + 10.0f * ax[i][1], pos[2] + 10.0f * ax[i][2] };
        float q[4]; xform(VP, p, conv, q); wv[i] = q[3];
        if (fabsf(wv[i]) > fabsf(wv[fi])) fi = i;
    }
    const float sf = wv[fi] > 0.0f ? 1.0f : -1.0f;
    const int a = (fi + 1) % 3, b = (fi + 2) % 3;
    float xn[3] = { 0, 0, 0 }, yn[3] = { 0, 0, 0 };
    for (int k : { a, b }) {
        const float p[3] = { pos[0] + 10.0f * sf * ax[fi][0] + ax[k][0], pos[1] + 10.0f * sf * ax[fi][1] + ax[k][1],
                             pos[2] + 10.0f * sf * ax[fi][2] + ax[k][2] };
        float q[4]; xform(VP, p, conv, q);
        if (!(fabsf(q[3]) > 1e-6f)) { fprintf(stderr, "[photo] camera axes: w = 0\n"); return false; }
        xn[k] = q[0] / q[3]; yn[k] = q[1] / q[3];
    }
    const int ri = fabsf(xn[a]) > fabsf(xn[b]) ? a : b, ui = ri == a ? b : a;
    const float sr = xn[ri] > 0.0f ? 1.0f : -1.0f;
    /* up: the world is Y up (a camera is never upside down); the screen's y only when the row is about level */
    const float su = fabsf(ax[ui][1]) > 0.2f ? (ax[ui][1] > 0.0f ? 1.0f : -1.0f) : (yn[ui] > 0.0f ? 1.0f : -1.0f);
    const float r[3] = { sr * ax[ri][0], sr * ax[ri][1], sr * ax[ri][2] }, f[3] = { sf * ax[fi][0], sf * ax[fi][1], sf * ax[fi][2] };
    const float d = r[0] * f[2] - r[2] * f[0];   /* right . ((0,1,0) x forward) */
    s_hd = d >= 0.0f ? 1.0f : -1.0f;
    s_ax[0] = ri; s_ax[1] = ui; s_ax[2] = fi; s_sg[0] = sr; s_sg[1] = su; s_sg[2] = sf;
    fprintf(stderr, "[photo] camera axes: multiply %s (fit %.4f), right = %s row %d, up = %s row %d (screen y %+.2f), forward = %s row %d, "
            "world %s-handed; pos %.2f %.2f %.2f fwd %.3f %.3f %.3f\n",
            conv ? "VP*v" : "v*VP", (double)best, sr > 0 ? "+" : "-", ri, su > 0 ? "+" : "-", ui, (double)(su * yn[ui]),
            sf > 0 ? "+" : "-", fi, s_hd > 0 ? "left" : "right", (double)pos[0], (double)pos[1], (double)pos[2],
            (double)f[0], (double)f[1], (double)f[2]);
    return true;
}

void proj_restore(uint32_t cam)
{
    if (!s_proj_set) return;
    s_proj_set = false;
    const uint32_t p = cam + 0x110u;
    if (rdf(p) == s_p_ours[0] && rdf(p + 0x14u) == s_p_ours[1]) { wrf(p, s_p_orig[0]); wrf(p + 0x14u, s_p_orig[1]); }
}

}  // namespace

void func_005996D8(ppu_context* ctx)
{
    const uint32_t cam = (uint32_t)ctx->gpr[3], m = (uint32_t)ctx->gpr[4];
    if (cam != kRenderCam || !tod_photo_enabled()) { func_005996D8_lifted(ctx); return; }
    s_hook_us.store(ps3_qpc_us(), std::memory_order_relaxed);
    if (!tod_photo_active()) {
        if (s_axes || s_proj_set) { proj_restore(cam); s_axes = 0; }
        float r[3], u[3], f[3], p[3]; tod_photo_view(r, u, f, p, 1.0f);   /* (resets its state) */
        float fv = 0.0f; tod_photo_fov(&fv);
        func_005996D8_lifted(ctx);
        return;
    }
    float M[16];
    for (int i = 0; i < 16; i++) M[i] = rdf(m + 4u * (uint32_t)i);
    for (int i = 0; i < 16; i++) if (!(M[i] == M[i])) { func_005996D8_lifted(ctx); return; }   /* NaN: leave the game's */
    if (!s_axes) {
        /* this frame as the game has it; its view-projection says how M's rows lie on the screen */
        func_005996D8_lifted(ctx);
        float VP[16];
        for (int i = 0; i < 16; i++) VP[i] = rdf(cam + 0x150u + 4u * (uint32_t)i);
        s_axes = detect_axes(M, VP) ? 1 : -1;
        if (s_axes < 0) fprintf(stderr, "[photo] the camera's axes could not be read: the free camera stays the game's\n");
        return;
    }
    if (s_axes < 0) { func_005996D8_lifted(ctx); return; }
    /* the game's camera in world terms, and the free camera's in its place */
    float len[3], g[3][3];
    for (int i = 0; i < 3; i++) {
        len[i] = sqrtf(M[i * 4] * M[i * 4] + M[i * 4 + 1] * M[i * 4 + 1] + M[i * 4 + 2] * M[i * 4 + 2]);
        if (!(len[i] > 1e-6f)) { func_005996D8_lifted(ctx); return; }
    }
    for (int k = 0; k < 3; k++) for (int c = 0; c < 3; c++) g[k][c] = s_sg[k] * M[s_ax[k] * 4 + c] / len[s_ax[k]];
    float right[3] = { g[0][0], g[0][1], g[0][2] }, up[3] = { g[1][0], g[1][1], g[1][2] }, fwd[3] = { g[2][0], g[2][1], g[2][2] };
    float pos[3] = { M[12], M[13], M[14] };
    if (!tod_photo_view(right, up, fwd, pos, s_hd)) { func_005996D8_lifted(ctx); return; }
    const float* out[3] = { right, up, fwd };
    uint32_t saved[16];
    for (int i = 0; i < 16; i++) saved[i] = vm_read32(m + 4u * (uint32_t)i);
    for (int k = 0; k < 3; k++) {
        const int row = s_ax[k];
        for (int c = 0; c < 3; c++) wrf(m + 4u * (uint32_t)(row * 4 + c), s_sg[k] * out[k][c] * len[row]);
    }
    for (int c = 0; c < 3; c++) wrf(m + 4u * (uint32_t)(12 + c), pos[c]);
    /* the lens: P00 and P11 scaled together (the game's own projection is kept, and put back on closing) */
    {
        const uint32_t p = cam + 0x110u;
        const float c00 = rdf(p), c11 = rdf(p + 0x14u);
        if (!s_proj_set || c00 != s_p_ours[0] || c11 != s_p_ours[1]) {   /* first time, or the game built it again */
            s_proj_set = true; s_p_orig[0] = c00; s_p_orig[1] = c11;
        }
        if (fabsf(s_p_orig[0]) > 1e-3f && fabsf(s_p_orig[1]) > 1e-3f) {
            const float game = 2.0f * atanf(1.0f / fabsf(s_p_orig[0])) * (180.0f / 3.14159265f);
            float fov = game;
            if (tod_photo_fov(&fov) && fov > 1.0f && fov < 179.0f) {
                const float s = tanf(game * (3.14159265f / 360.0f)) / tanf(fov * (3.14159265f / 360.0f));
                s_p_ours[0] = s_p_orig[0] * s; s_p_ours[1] = s_p_orig[1] * s;
                wrf(p, s_p_ours[0]); wrf(p + 0x14u, s_p_ours[1]);
            }
        }
    }
    func_005996D8_lifted(ctx);
    while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf((void*)ctx); }   /* the frustum, from the free camera */
    if (m != cam + 0xD0u)   /* the caller's matrix as it was: its camera runs on from its own state */
        for (int i = 0; i < 16; i++) vm_write32(m + 4u * (uint32_t)i, saved[i]);
}

extern "C" void tod_photo_hooked(void) { s_hook_us.store(ps3_qpc_us(), std::memory_order_relaxed); }

namespace {

bool gptr(uint32_t a) { return a >= 0x10000u && a < 0xF0000000u; }

/* func_00276D48 on the host: the entity of a handle (the table [0x898F3C], 384 bytes an entity, its handle at +0x64). */
uint32_t ent_of(uint32_t h)
{
    if (!h) return 0;
    const uint32_t T = vm_read32(0x898F3Cu);
    if (!gptr(T)) return 0;
    const uint32_t idx = h & 0xFFFFu, base = vm_read32(T);
    if (!gptr(base) || vm_read32(T + 0x10u) < idx) return 0;
    const uint32_t ent = base + idx * 384u;
    return vm_read32(ent + 0x64u) == h ? ent : 0;
}

/* Ratchet's handle and those of what is attached to him: component 0xBB of his object ([entity+0x40]), +0 the list,
 * +4 the count, 0x30 an entry, the handle at +0x10 -- as the game's hide (func_0068E2A0) walks it. Guest thread. */
int hero_parts(uint32_t* out, int max)
{
    const uint32_t h = tod_hero_handle(), e = ent_of(h);
    if (!e || max < 1) return 0;
    int n = 0;
    out[n++] = h;
    const uint32_t obj = vm_read32(e + 0x40u);
    if (!gptr(obj) || !g_active_ctx) return n;   /* the guest call needs this thread's guest context */
    const uint32_t att = (uint32_t)tod_gcall(func_0068FFA0, obj, 0xBB);
    if (!gptr(att)) return n;
    const uint32_t list = vm_read32(att), cnt = vm_read32(att + 4u);
    for (uint32_t j = 0; gptr(list) && j < cnt && j < 64 && n < max; j++) {
        const uint32_t ph = vm_read32(list + j * 0x30u + 0x10u);
        if (ent_of(ph)) out[n++] = ph;
    }
    return n;
}

/* Hides Ratchet (and what is attached) or shows again what it hid. While hidden, called at each tick: a part the
 * game has shown again since is hidden again. */
void hero_hide(int mode)   /* 1 hide, 2 keep hidden, 0 show */
{
    static uint32_t ours[33];
    static int n_ours;
    static unsigned again; static unsigned long long since;
    if (mode == 0) {
        int shown = 0;
        for (int i = 0; i < n_ours; i++) {
            const uint32_t e = ent_of(ours[i]);
            if (e && (vm_read32(e + 0x68u) & 1u)) { vm_write32(e + 0x68u, vm_read32(e + 0x68u) & ~1u); shown++; }
        }
        fprintf(stderr, "[photo] Ratchet shown again (%d of %d parts; hidden again %u times)\n", shown, n_ours, again);
        n_ours = 0;
        return;
    }
    if (mode == 2) {
        for (int i = 0; i < n_ours; i++) {
            const uint32_t e = ent_of(ours[i]);
            if (e && !(vm_read32(e + 0x68u) & 1u)) { vm_write32(e + 0x68u, vm_read32(e + 0x68u) | 1u); again++; }
        }
        if (since && ps3_qpc_us() - since > 1000000ull) {
            since = 0;
            fprintf(stderr, "[photo] Ratchet: parts the game showed again in the first second: %u\n", again);
        }
        return;
    }
    uint32_t parts[33];
    const int n = hero_parts(parts, 33);
    n_ours = 0; again = 0; since = ps3_qpc_us();
    for (int i = 0; i < n; i++) {
        const uint32_t e = ent_of(parts[i]);
        const uint32_t f = e ? vm_read32(e + 0x68u) : 0;
        fprintf(stderr, "[photo]   part %d: handle %08X entity %08X flags %08X%s\n", i, parts[i], e, f, (f & 1u) ? " (hidden by the game)" : "");
        if (!e || (f & 1u)) continue;
        vm_write32(e + 0x68u, f | 1u);
        ours[n_ours++] = parts[i];
    }
    fprintf(stderr, "[photo] Ratchet hidden: %d parts, %d hidden here\n", n, n_ours);
}

}  // namespace

/* Once a pad poll, on the guest thread (host_input.cpp). */
extern "C" void tod_photo_tick(void)
{
    if (!tod_photo_enabled()) return;
    {   /* the hero handle's chain is empty in ordinary play: the cheat poller's entity scan finds Ratchet (once a
         * second until found, on this thread), and it runs the Lua that hides him */
        static bool armed; if (!armed) { armed = true; tod_cheat_arm(); } }
    const unsigned long long now = ps3_qpc_us(), hook = s_hook_us.load(std::memory_order_relaxed);
    const bool hooked = hook && now - hook < 1000000ull;
    const bool hero = tod_hero_handle() != 0;
    const bool menu = vm_read32(0x10731D00u) != 0;
    const bool cine = vm_read32(0x101B88E0u + 0x74u) != 0;
    const bool movie = rsx_present_frame_video() != 0;
    const bool active = tod_photo_active() != 0;
    /* RACiT 12/11 (owner: "photo mode isn't working on the first mission, says 'photo mode not available: not in level'
     * ... photo mode should be available at any point if the mod is enabled"): the hero handle (found by the cheat
     * poller's entity scan, not on every level) only matters to "hide Ratchet", and cut scenes and the pause menu are
     * fine to photograph. Photo mode now only waits for what it cannot work without: a 3D camera (not a pre-rendered
     * movie, and the game's camera hook running). Without a hero, "hide Ratchet" does nothing. */
    (void)cine; (void)menu;
    if (movie) tod_photo_title_allow(0, "a movie is playing");
    else if (!hooked && !active) tod_photo_title_allow(0, "the game's camera is not running");
    else tod_photo_title_allow(1, nullptr);
    {   static int last = -1;   /* the log says when photo mode becomes allowed or not, and why */
        static const char* const kWhy[] = { "allowed", "allowed (Ratchet not found: hide Ratchet off)", "movie", "camera hook not running" };
        const int st = movie ? 2 : (!hooked && !active) ? 3 : !hero ? 1 : 0;
        if (st != last) { last = st; fprintf(stderr, "[photo] %s\n", kWhy[st]); } }

    int time_mode = 2, hide_hero = 0;
    const bool on = tod_photo_title_scene(&time_mode, &hide_hero) != 0;
    /* What photo mode changed, to put back when it closes or the option changes. */
    static bool ts_set; static float ts_old, ts_ours;
    static bool hero_hidden;
    if (on) {
        if (!ts_set) { ts_old = rdf(kTimeScale); ts_set = true; ts_ours = -1.0f; }
        const float want = time_mode == 0 ? 0.0f : time_mode == 1 ? ts_old * 0.25f : ts_old;
        if (want != ts_ours) fprintf(stderr, "[photo] time scale %.2f (the game's %.2f)\n", (double)want, (double)ts_old);
        if (rdf(kTimeScale) != want) wrf(kTimeScale, want);
        ts_ours = want;
    } else if (ts_set) {
        ts_set = false;
        if (rdf(kTimeScale) == ts_ours) wrf(kTimeScale, ts_old);   /* unless the game has set its own since */
        fprintf(stderr, "[photo] time scale back to %.2f\n", (double)ts_old);
    }
    const bool hide = on && hide_hero && hero;
    if (hide != hero_hidden) { hero_hidden = hide; hero_hide(hide ? 1 : 0); }
    else if (hide) hero_hide(2);
}
