/*
 * qfb_photo_cam.cpp -- RACiT photo mode in Quest for Booty, the game's side. The panel, the input, the pass and the
 * PNG are ACiT's photo mode (src/ui/racit/rsx_photo.c, hooked up in src/ui/qfb_ui.cpp); this is what only the game
 * can do. Addresses: the European disc BCES00301 1.01.
 *
 * free camera  The cameras are finished by func_00481B60(r3 = camera C, r4 = M) and func_00481C78 (the same, for the
 *              one camera func_00423720 builds): M, the 4x4 world matrix (rows +0 / +0x10 / +0x20, the position at
 *              +0x30), is copied to C+0xD0, its inverse (the view) to C+0x90 and the view x the projection at C+0x110
 *              to C+0x150, then the frustum (func_00481958) from them -- ToD's func_005996D8 (src/stubs/photo_cam.cpp).
 *              Both are renamed *_lifted (CMakeLists.txt) and wrapped here. Which camera draws the picture is found
 *              at run time (QFB_PHOTO_CAM=0x... sets it): a perspective camera with the screen's shape (not square:
 *              func_00423720's stack cameras, 0x0FEFF080.., are 1:1, 300 a second), finished every frame, the widest
 *              of them (run photo1, the harbour: 0x00E61980, P11 2.30; 0x00E61D00 beside it is 3.95, same place).
 *              While photo mode is open its M is the free camera's for the call
 *              (put back after it, so the game's cameras run on underneath) and P00 / P11 are scaled for the field of
 *              view. Which of M's rows is right, up and forward, and the world's handedness, is read from the
 *              view-projection the game built on the first frame after opening.
 *   time       the game clock G ([0x84B330] = 0xE67B00, func_001A8248 time_set_scale writes G+0xA0): 0 stops the
 *              world, the picture keeps rendering.
 *   Ratchet    his entity and what is attached to it (component 0xBB of his object, func_0057E6D8: the list the game's
 *              own hide func_0057C9E8 walks, 0x30 an entry, the handle at +0x10, the table [TOC 0x84DA0C + 0x73EC])
 *              get the hidden bit (entity +0x68 bit 0), only the parts that were showing, and only those are shown
 *              again; set again at every tick while hidden.
 *   HUD        the renderer leaves out the UI's draws (g_rsx_photo_hide_ui).
 * It may open while a level plays, in a cut scene or the pause menu; not during a movie or before the game's camera
 * runs.
 */
#include "ppu_recomp.h"
#include "qfb_release.h"   /* this release's addresses */

#include <atomic>
#include <initializer_list>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui/racit/rsx_photo.h"

extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
extern "C" PPU_THREAD_LOCAL ppu_context* g_active_ctx;
extern "C" int rsx_present_frame_video(void);          /* rsx_draw_engine.c: a movie is on */
extern "C" unsigned long long ps3_qpc_us(void);
extern "C" volatile int g_rsx_photo_hide_ui;            /* rsx_draw_engine.c: leave out the UI's draws */
extern "C" uint32_t qfb_player_entity(uint32_t* handle);   /* qfb_dualsense.cpp */
void QFB_FN_CAM_A_LIFTED(ppu_context* ctx);
void QFB_FN_CAM_B_LIFTED(ppu_context* ctx);
void QFB_FN_COMPONENT(ppu_context* ctx);                   /* an object's component r4 */

extern "C" { volatile int g_qfb_fov_pct = 100; }   /* the settings menu's Field of view (qfb_ui.cpp) */
namespace {

const uint32_t kClockSlot = QFB_CLOCK_SLOT;   /* -> G; its time scale at +0xA0 */
const uint32_t kPartTab = QFB_PART_TAB_SLOT;     /* -> the entity table the hide walks (TOC 0x84DA0C + 0x73EC) */
const uint32_t kTocMain = QFB_TOC_MAIN;

inline bool gptr(uint32_t a) { return a >= 0x10000u && a < 0xF0000000u; }
inline float rdf(uint32_t a) { uint32_t u = vm_read32(a); float f; memcpy(&f, &u, 4); return f; }
inline void  wrf(uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); vm_write32(a, u); }

/* ---- which camera draws the picture -------------------------------------------------------------------------- */
struct CamStat { uint32_t cam; uint8_t fn; unsigned calls; unsigned last_calls; float p00, p11, p23, p33; float pos[3]; };
const int kStats = 24;
CamStat s_st[kStats];
int s_nst;
std::atomic<uint32_t> s_render_cam{ 0 };
std::atomic<unsigned long long> s_hook_us{ 0 };   /* the render camera's last frame */
unsigned long long s_window_us;
uint32_t s_forced = 0xFFFFFFFFu;

bool camlog()
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("QFB_PHOTO_CAMLOG"); on = e && *e && *e != '0'; }
    return on != 0;
}

/* Once a second (the guest thread of the camera calls): the stats of the last second pick the render camera. */
void cam_window(unsigned long long now)
{
    if (s_forced == 0xFFFFFFFFu) {
        const char* e = getenv("QFB_PHOTO_CAM");
        s_forced = (e && *e) ? (uint32_t)strtoul(e, nullptr, 0) : 0;
        if (s_forced) fprintf(stderr, "[photo] render camera set: %08X (QFB_PHOTO_CAM)\n", s_forced);
    }
    if (!s_window_us) { s_window_us = now; return; }
    if (now - s_window_us < 1000000ull) return;
    s_window_us = now;
    int best = -1;
    for (int i = 0; i < s_nst; i++) {
        CamStat& c = s_st[i];
        c.last_calls = c.calls; c.calls = 0;
        const bool persp = fabsf(fabsf(c.p23) - 1.0f) < 0.01f && fabsf(c.p33) < 0.01f && fabsf(c.p00) > 1e-3f;
        const float shape = persp ? fabsf(c.p11 / c.p00) : 0.0f;   /* the picture's width / height */
        if (!persp || shape < 1.2f || shape > 2.6f || c.last_calls < 10) continue;
        if (best < 0 || fabsf(c.p11) < fabsf(s_st[best].p11)) best = i;   /* the widest view */
    }
    const uint32_t pick = s_forced ? s_forced : best >= 0 ? s_st[best].cam : 0;
    const uint32_t was = s_render_cam.exchange(pick);
    static int logs;
    if (pick != was || (camlog() && logs < 40)) {
        logs++;
        fprintf(stderr, "[photo] cameras (last second):%s\n", pick != was ? " render camera changed" : "");
        for (int i = 0; i < s_nst; i++) {
            const CamStat& c = s_st[i];
            if (!c.last_calls) continue;
            fprintf(stderr, "[photo]   %08X fn %s %3u/s P00 %+.3f P11 %+.3f P23 %+.2f P33 %+.2f pos %.1f %.1f %.1f%s\n", c.cam,
                    c.fn ? "481C78" : "481B60", c.last_calls, (double)c.p00, (double)c.p11, (double)c.p23, (double)c.p33,
                    (double)c.pos[0], (double)c.pos[1], (double)c.pos[2], c.cam == pick ? "  <- render camera" : "");
        }
    }
    /* cameras not seen for a while leave the table */
    int k = 0;
    for (int i = 0; i < s_nst; i++) if (s_st[i].last_calls || s_st[i].cam == pick) s_st[k++] = s_st[i];
    s_nst = k;
}

void cam_seen(uint32_t cam, uint32_t m, int fn)
{
    const unsigned long long now = ps3_qpc_us();
    int i = 0;
    while (i < s_nst && s_st[i].cam != cam) i++;
    if (i == s_nst) {
        if (s_nst == kStats) return;
        memset(&s_st[s_nst], 0, sizeof s_st[0]);
        s_st[s_nst].cam = cam; s_st[s_nst].fn = (uint8_t)fn;
        s_nst++;
    }
    CamStat& c = s_st[i];
    c.calls++;
    const uint32_t p = cam + 0x110u;
    c.p00 = rdf(p); c.p11 = rdf(p + 0x14u); c.p23 = rdf(p + 0x2Cu); c.p33 = rdf(p + 0x3Cu);
    for (int k = 0; k < 3; k++) c.pos[k] = rdf(m + 0x30u + 4u * (uint32_t)k);
    cam_window(now);
}

/* ---- the free camera ------------------------------------------------------------------------------------------- */
int s_axes;                                /* 0 not read yet for this opening, 1 read, -1 could not be read */
int s_ax[3]; float s_sg[3]; float s_hd = 1.0f;
bool s_proj_set; float s_p_orig[2], s_p_ours[2]; uint32_t s_proj_cam;
/* The render camera's M as the game gave it and as photo mode wrote it, the last frame: a camera finished from the
 * same M (0x00E61D00 beside 0x00E61980: same place, a narrower lens) follows the free camera too. */
bool s_have_m; float s_game_m[16]; uint32_t s_ours_m[16];

void xform(const float* m, const float v[3], int conv, float out[4])
{
    const float v4[4] = { v[0], v[1], v[2], 1.0f };
    for (int j = 0; j < 4; j++) {
        float s = 0.0f;
        for (int i = 0; i < 4; i++) s += conv == 0 ? v4[i] * m[i * 4 + j] : m[j * 4 + i] * v4[i];
        out[j] = s;
    }
}

/* From the game's M and the view-projection it gave: which row is the screen's right / up / forward (as ToD's). */
bool detect_axes(const float* M, const float* VP)
{
    const float pos[3] = { M[12], M[13], M[14] };
    float ax[3][3];
    for (int i = 0; i < 3; i++) {
        const float l = sqrtf(M[i * 4] * M[i * 4] + M[i * 4 + 1] * M[i * 4 + 1] + M[i * 4 + 2] * M[i * 4 + 2]);
        if (!(l > 1e-4f)) { fprintf(stderr, "[photo] camera axes: row %d is empty\n", i); return false; }
        for (int k = 0; k < 3; k++) ax[i][k] = M[i * 4 + k] / l;
    }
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

void proj_restore()
{
    if (!s_proj_set) return;
    s_proj_set = false;
    const uint32_t p = s_proj_cam + 0x110u;
    if (rdf(p) == s_p_ours[0] && rdf(p + 0x14u) == s_p_ours[1]) { wrf(p, s_p_orig[0]); wrf(p + 0x14u, s_p_orig[1]); }
}

/* rsx_photo_view's world is Y up with right = up x forward. In a world of the other handedness the camera is
 * handed over mirrored in X (and its answer mirrored back): the controls turn and move the same way on screen. */
inline void mirror_x(float v[3]) { v[0] = -v[0]; }

/* The settings menu's Field of view (75..150 % of the game's angle; 100 = the game's own, nothing written). The render
 * camera's lens only, in play: a cutscene keeps its framing, as in A Crack in Time. */
int play_fov_pct()
{
    const int v = g_qfb_fov_pct;
    if (v < 75 || v > 150 || v == 100) return 100;
    const uint32_t T = vm_read32(QFB_CINE_T_SLOT);
    return gptr(T) && vm_read32(T + QFB_CINE_FLAG_OFF) == 1 ? 100 : v;
}
float widen(float deg, int pct) { const float v = deg * (float)pct / 100.0f; return pct == 100 ? deg : v > 150.0f ? 150.0f : v; }
/* The lens at cam: P00 and P11 scaled together (the game's projection is kept, and put back by proj_restore).
 * photo: photo mode's slider decides, starting from the angle play has. */
void lens(uint32_t cam, bool photo, int pct)
{
    const uint32_t p = cam + 0x110u;
    const float c00 = rdf(p), c11 = rdf(p + 0x14u);
    if (!s_proj_set || s_proj_cam != cam || c00 != s_p_ours[0] || c11 != s_p_ours[1]) {   /* first time, or rebuilt */
        s_proj_set = true; s_proj_cam = cam; s_p_orig[0] = s_p_ours[0] = c00; s_p_orig[1] = s_p_ours[1] = c11;
    }
    if (!(fabsf(s_p_orig[0]) > 1e-3f && fabsf(s_p_orig[1]) > 1e-3f)) return;
    const float game = 2.0f * atanf(1.0f / fabsf(s_p_orig[0])) * (180.0f / 3.14159265f);
    float fov = widen(game, pct);
    if (photo && !rsx_photo_fov(&fov)) return;
    if (!(fov > 1.0f && fov < 179.0f)) return;
    const float s = tanf(game * (3.14159265f / 360.0f)) / tanf(fov * (3.14159265f / 360.0f));
    s_p_ours[0] = s_p_orig[0] * s; s_p_ours[1] = s_p_orig[1] * s;
    wrf(p, s_p_ours[0]); wrf(p + 0x14u, s_p_ours[1]);
}

void cam_hook(ppu_context* ctx, void (*lifted)(ppu_context*), int fn)
{
    const uint32_t cam = (uint32_t)ctx->gpr[3], m = (uint32_t)ctx->gpr[4];
    if ((!rsx_photo_enabled() && g_qfb_fov_pct == 100 && !s_proj_set) || !gptr(cam) || !gptr(m)) { lifted(ctx); return; }
    cam_seen(cam, m, fn);
    if (cam != s_render_cam.load(std::memory_order_relaxed)) {
        if (rsx_photo_active() && s_axes > 0 && s_have_m) {   /* a companion of the render camera: the same M */
            bool same = true;
            for (int i = 0; i < 16 && same; i++) { const float a = rdf(m + 4u * (uint32_t)i), b = s_game_m[i];
                                                   same = fabsf(a - b) <= 1e-3f * (1.0f + fabsf(b)); }
            if (same) {
                uint32_t saved[16];
                for (int i = 0; i < 16; i++) { saved[i] = vm_read32(m + 4u * (uint32_t)i); vm_write32(m + 4u * (uint32_t)i, s_ours_m[i]); }
                lifted(ctx);
                while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf((void*)ctx); }
                if (m != cam + 0xD0u) for (int i = 0; i < 16; i++) vm_write32(m + 4u * (uint32_t)i, saved[i]);
                static uint32_t said;
                if (said != cam) { said = cam; fprintf(stderr, "[photo] camera %08X follows the free camera (same matrix as the render camera)\n", cam); }
                return;
            }
        }
        lifted(ctx); return;
    }
    s_hook_us.store(ps3_qpc_us(), std::memory_order_relaxed);
    if (!rsx_photo_active()) {
        s_have_m = false;
        s_axes = 0;
        const int pct = play_fov_pct();
        if (pct == 100 || (s_proj_set && s_proj_cam != cam)) proj_restore();
        if (pct != 100) lens(cam, false, pct);
        float r[3] = { 1, 0, 0 }, u[3] = { 0, 1, 0 }, f[3] = { 0, 0, 1 }, p[3] = { 0, 0, 0 };
        rsx_photo_view(r, u, f, p);   /* (resets its state) */
        float fv = 0.0f; rsx_photo_fov(&fv);
        lifted(ctx);
        return;
    }
    float M[16];
    for (int i = 0; i < 16; i++) M[i] = rdf(m + 4u * (uint32_t)i);
    for (int i = 0; i < 16; i++) if (!(M[i] == M[i])) { lifted(ctx); return; }   /* NaN: leave the game's */
    if (!s_axes) {
        lifted(ctx);
        float VP[16];
        for (int i = 0; i < 16; i++) VP[i] = rdf(cam + 0x150u + 4u * (uint32_t)i);
        s_axes = detect_axes(M, VP) ? 1 : -1;
        if (s_axes < 0) fprintf(stderr, "[photo] the camera's axes could not be read: the free camera stays the game's\n");
        return;
    }
    if (s_axes < 0) { lifted(ctx); return; }
    float len[3], g[3][3];
    for (int i = 0; i < 3; i++) {
        len[i] = sqrtf(M[i * 4] * M[i * 4] + M[i * 4 + 1] * M[i * 4 + 1] + M[i * 4 + 2] * M[i * 4 + 2]);
        if (!(len[i] > 1e-6f)) { lifted(ctx); return; }
    }
    for (int k = 0; k < 3; k++) for (int c = 0; c < 3; c++) g[k][c] = s_sg[k] * M[s_ax[k] * 4 + c] / len[s_ax[k]];
    float right[3] = { g[0][0], g[0][1], g[0][2] }, up[3] = { g[1][0], g[1][1], g[1][2] }, fwd[3] = { g[2][0], g[2][1], g[2][2] };
    float pos[3] = { M[12], M[13], M[14] };
    if (s_hd < 0.0f) { mirror_x(right); mirror_x(up); mirror_x(fwd); mirror_x(pos); }
    if (!rsx_photo_view(right, up, fwd, pos)) { lifted(ctx); return; }
    if (s_hd < 0.0f) { mirror_x(right); mirror_x(up); mirror_x(fwd); mirror_x(pos); }
    const float* out[3] = { right, up, fwd };
    uint32_t saved[16];
    for (int i = 0; i < 16; i++) saved[i] = vm_read32(m + 4u * (uint32_t)i);
    for (int k = 0; k < 3; k++) {
        const int row = s_ax[k];
        for (int c = 0; c < 3; c++) wrf(m + 4u * (uint32_t)(row * 4 + c), s_sg[k] * out[k][c] * len[row]);
    }
    for (int c = 0; c < 3; c++) wrf(m + 4u * (uint32_t)(12 + c), pos[c]);
    for (int i = 0; i < 16; i++) { s_game_m[i] = M[i]; s_ours_m[i] = vm_read32(m + 4u * (uint32_t)i); }
    s_have_m = true;
    lens(cam, true, play_fov_pct());
    lifted(ctx);
    while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf((void*)ctx); }   /* the frustum */
    if (m != cam + 0xD0u)   /* the caller's matrix as it was: its camera runs on from its own state */
        for (int i = 0; i < 16; i++) vm_write32(m + 4u * (uint32_t)i, saved[i]);
}

/* ---- Ratchet ----------------------------------------------------------------------------------------------------- */
/* A guest call on this thread (the game's TOC). */
uint64_t gcall(void (*fn)(ppu_context*), uint64_t a0, uint64_t a1)
{
    ppu_context* cur = g_active_ctx;
    ppu_context c = *cur;
    const uint32_t sp = ((uint32_t)cur->gpr[1] - 0x1000u) & ~0xFu;
    vm_write64(sp, (uint32_t)cur->gpr[1]);
    c.gpr[1] = sp; c.gpr[2] = kTocMain; c.gpr[3] = a0; c.gpr[4] = a1; c.lr = 0; c.cr = 0;
    void (*saved_tf)(void*) = g_trampoline_fn;
    g_trampoline_fn = nullptr;
    g_active_ctx = &c;
    fn(&c);
    while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = nullptr; tf(&c); }
    g_active_ctx = cur;
    g_trampoline_fn = saved_tf;
    return c.gpr[3];
}

/* The entity of a handle in the table the game's hide walks (entities 0x180 bytes, the handle at +0x64). */
uint32_t part_entity(uint32_t h)
{
    if (!h) return 0;
    const uint32_t T = vm_read32(kPartTab);
    if (!gptr(T)) return 0;
    const uint32_t idx = h & 0xFFFFu, base = vm_read32(T);
    if (!gptr(base) || vm_read32(T + 0x10u) < idx) return 0;
    const uint32_t ent = base + idx * 0x180u;
    return vm_read32(ent + 0x64u) == h ? ent : 0;
}

/* Ratchet's entity and those of what is attached to him (guest thread). */
int hero_parts(uint32_t* out, int max)
{
    uint32_t h = 0;
    const uint32_t e = qfb_player_entity(&h);
    if (!e || max < 1) return 0;
    int n = 0;
    out[n++] = e;
    const uint32_t obj = vm_read32(e + 0x40u);
    if (!gptr(obj) || !g_active_ctx) return n;
    const uint32_t att = (uint32_t)gcall(QFB_FN_COMPONENT, obj, 0xBB);
    if (!gptr(att)) return n;
    const uint32_t list = vm_read32(att), cnt = vm_read32(att + 4u);
    for (uint32_t j = 0; gptr(list) && j < cnt && j < 64 && n < max; j++) {
        const uint32_t pe = part_entity(vm_read32(list + j * 0x30u + 0x10u));
        if (pe) out[n++] = pe;
    }
    return n;
}

/* 1 hide, 2 keep hidden (each tick: a part the game showed again is hidden again), 0 show what was hidden here. */
void hero_hide(int mode)
{
    static uint32_t ours[33]; static uint32_t ours_h[33];
    static int n_ours;
    static unsigned again;
    auto alive = [](int i) { return vm_read32(ours[i] + 0x64u) == ours_h[i]; };   /* the same entity still */
    if (mode == 0) {
        int shown = 0;
        for (int i = 0; i < n_ours; i++)
            if (alive(i) && (vm_read32(ours[i] + 0x68u) & 1u)) { vm_write32(ours[i] + 0x68u, vm_read32(ours[i] + 0x68u) & ~1u); shown++; }
        fprintf(stderr, "[photo] Ratchet shown again (%d of %d parts; hidden again %u times)\n", shown, n_ours, again);
        n_ours = 0;
        return;
    }
    if (mode == 2) {
        for (int i = 0; i < n_ours; i++)
            if (alive(i) && !(vm_read32(ours[i] + 0x68u) & 1u)) { vm_write32(ours[i] + 0x68u, vm_read32(ours[i] + 0x68u) | 1u); again++; }
        return;
    }
    uint32_t parts[33];
    const int n = hero_parts(parts, 33);
    n_ours = 0; again = 0;
    for (int i = 0; i < n; i++) {
        const uint32_t f = vm_read32(parts[i] + 0x68u);
        if (f & 1u) continue;   /* hidden by the game: left to it */
        vm_write32(parts[i] + 0x68u, f | 1u);
        ours_h[n_ours] = vm_read32(parts[i] + 0x64u);
        ours[n_ours++] = parts[i];
    }
    fprintf(stderr, "[photo] Ratchet hidden: %d parts, %d hidden here\n", n, n_ours);
}

}  // namespace

void QFB_FN_CAM_A(ppu_context* ctx) { cam_hook(ctx, QFB_FN_CAM_A_LIFTED, 0); }
void QFB_FN_CAM_B(ppu_context* ctx) { cam_hook(ctx, QFB_FN_CAM_B_LIFTED, 1); }

/* host_input.cpp, once a pad poll on the guest thread: what allows photo mode, the clock, Ratchet and the HUD. */
extern "C" int tod_photo_enabled(void) { return rsx_photo_enabled(); }
extern "C" int tod_photo_active(void) { return rsx_photo_active(); }
extern "C" void tod_photo_pad(uint32_t, const uint8_t[6], int) {}   /* the pad reaches photo mode through qfb_ui.cpp */
extern "C" void tod_photo_tick(void)
{
    if (!rsx_photo_enabled()) return;
    const unsigned long long now = ps3_qpc_us(), hook = s_hook_us.load(std::memory_order_relaxed);
    const bool hooked = hook && now - hook < 1000000ull;
    const bool movie = rsx_present_frame_video() != 0;
    const bool active = rsx_photo_active() != 0;
    uint32_t hh = 0;
    const bool hero = qfb_player_entity(&hh) != 0;
    rsx_photo_title_caps(RSX_PHOTO_CAP_TIME | (hero ? RSX_PHOTO_CAP_HERO : 0u));
    if (movie) rsx_photo_title_allow(0, "a movie is playing");
    else if (!hooked && !active) rsx_photo_title_allow(0, "the game's camera is not running");
    else rsx_photo_title_allow(1, nullptr);
    {   static int last = -1;
        static const char* const kWhy[] = { "allowed", "allowed (no Ratchet: hide Ratchet off)", "movie", "camera hook not running" };
        const int st = movie ? 2 : (!hooked && !active) ? 3 : !hero ? 1 : 0;
        if (st != last) { last = st; fprintf(stderr, "[photo] %s\n", kWhy[st]); } }

    rsx_photo_scene sc;
    rsx_photo_title_scene(&sc);
    const bool on = sc.active != 0;
    g_rsx_photo_hide_ui = on && sc.hide_hud ? 1 : 0;
    /* the world's clock: what photo mode changed, put back when it closes or the option changes */
    static bool ts_set; static float ts_old, ts_ours; static uint32_t ts_addr;
    const uint32_t G = vm_read32(kClockSlot);
    if (on && gptr(G)) {
        const uint32_t a = G + 0xA0u;
        if (!ts_set || ts_addr != a) { ts_old = rdf(a); ts_set = true; ts_addr = a; ts_ours = -1.0f; }
        const float want = sc.time_mode == 0 ? 0.0f : sc.time_mode == 1 ? ts_old * 0.25f : ts_old;
        if (want != ts_ours) fprintf(stderr, "[photo] time scale %.2f (the game's %.2f)\n", (double)want, (double)ts_old);
        if (rdf(a) != want) wrf(a, want);
        ts_ours = want;
    } else if (ts_set) {
        ts_set = false;
        if (gptr(G) && G + 0xA0u == ts_addr && rdf(ts_addr) == ts_ours) wrf(ts_addr, ts_old);   /* unless the game set its own */
        fprintf(stderr, "[photo] time scale back to %.2f\n", (double)ts_old);
    }
    static bool hero_hidden;
    const bool hide = on && sc.hide_hero && hero && g_active_ctx;
    if (hide != hero_hidden) { hero_hidden = hide; hero_hide(hide ? 1 : 0); }
    else if (hide) hero_hide(2);
}
