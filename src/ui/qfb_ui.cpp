/*
 * Quest for Booty: RACiT's Settings menu (src/ui/racit/rsx_host_ui.c, A Crack in Time's and Into the Nexus's menu)
 * on the D3D12 engine's window. ToD's own F1 page (src/ui/tod_overlay.cpp, ImGui) is not built into qfb.exe.
 *
 *   - Input. The engine's window is Win32: its messages (keys, mouse, focus) come through the overlay's message hook
 *     on the window thread and go to rsx_host_ui_event as the SDL events ACiT's SDL window would give. The
 *     controller: cellPad.c reads it on its own thread (no SDL event queue), so the pad feed (host_input.cpp calls
 *     tod_overlay_pad_feed every sweep) turns button and stick changes into SDL controller events, queues them and
 *     wakes the window thread, which hands them over. While the menu (or photo mode, or a save or message screen)
 *     has the input, port 0 reads as an untouched pad (g_cellPad_input_block) and host_input.cpp leaves the keyboard.
 *   - Drawing. The overlay's render hook runs on the thread that records the present, after the frame's blit into
 *     the back buffer: the menu's quads (rsx_host_ui_build, target pixels, font atlas + save-icon sheet) are drawn
 *     there with a small pipeline of their own, the shaders of ACiT's Vulkan backend (k_ui_vs / k_ui_ps).
 *   - Options. The menu keeps ACiT's RACACIT_* options and writes them to the settings file (RACACIT_SETTINGS_FILE,
 *     qfb.ini by default). The engine reads RSX_* ones: at start (qfb_ui_env_init) and after every change, on the
 *     window thread, they are written to the environment and the engine reloads its display (g_rsx_display_reload),
 *     as ToD's F1 page does.
 *   - A 15 ms timer on the window thread runs the menu's pump: the queued pad events, its test script
 *     (RACACIT_UI_FILE), photo mode's pump and the options.
 *   - Photo mode (rsx_photo.c, ACiT's, RACACIT_PHOTO_MODE=1): F2, Select + R3 or the menu's row. The engine runs its
 *     pass and reads the photo back (rsx_d3d12_set_photo); SDL's keyboard, mouse and relative mode, which it asks
 *     for, are kept here from the window's messages (qfb_ui_key_state ...), the right-button look takes the engine's
 *     raw mouse (rsx_host_mouse.c). The frame's decorations (border, stamp) are drawn into the photo here, on the
 *     CPU (photo_save): the engine reads the photo back before the overlay. The game's side: src/stubs/qfb_photo_cam.cpp.
 */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <d3d12.h>
#include <d3dcompiler.h>
/* clang-cl: SDL_endian.h defines _m_prefetch, a clang builtin, unless this guard is set (only C++ refuses it) */
#ifndef __PRFCHWINTRIN_H
#define __PRFCHWINTRIN_H
#endif
#include <SDL2/SDL.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui/racit/rsx_host_ui.h"
#include "ui/racit/rsx_photo.h"
#include "rsx_d3d12_engine.h"
#include "rsx_host_mouse.h"

#pragma comment(lib, "d3dcompiler.lib")

/* ---- what rsx_host_ui.c expects from ACiT's runtime ------------------------------------------------------------ */
extern "C" {
volatile int g_racacit_spu_spin_us = 30;     /* ACiT's SPU lanes: no such knob here (the CPU row is hidden) */
volatile int g_racacit_present_pace = 1;     /* ACiT's present pacing: the engine paces itself (row hidden) */
int g_racacit_bloom = 1;                     /* ACiT's bloom (row hidden) */
int g_racacit_msaa;                          /* the Anti-aliasing row's mode; the engine takes RSX_AA */
volatile int g_racacit_pad_family;           /* button names in the footers: 0 PlayStation, 1 Xbox, 2 Switch */
extern volatile int g_racacit_kbm_on;        /* rsx_host_ui.c: 1 = Esc is the game's START, F1 the menu */
void racit_pad_host_cancel(void) {}          /* ACiT's "Continue at start" (no such option here) */
void racit_save_autopick_cancel(void) {}
int cellMsgDialog_test_open(unsigned, const char*) { return 0; }   /* the menu script's "dialog" (ACiT's cellMsgDialog) */

extern volatile int g_cellPad_input_block;   /* cellPad.c: port 0 reads as an untouched pad */
extern volatile int g_rsx_display_reload;    /* rsx_draw_engine.c: the window pump reloads RSX_DISPLAY/WINDOW/VSYNC/SCALE */
extern volatile int g_rsx_aa_pending;        /* rsx_draw_engine.c: a new RSX_AA mode, taken by that reload */
extern int g_rsx_aniso;                      /* rsx_d3d12_engine.c: live */
extern volatile int g_rsx_trilinear, g_rsx_out_upscale;             /* rsx_d3d12_engine.c: live (the output pass) */
extern volatile float g_rsx_out_sharpness, g_rsx_out_gamma;
extern volatile float g_rsx_tex_lod_bias;                           /* rsx_draw_engine.c: live */
extern volatile int g_rsx_crop_bars, g_rsx_present_stretch;
extern volatile int g_qfb_fov_pct;                                  /* qfb_photo_cam.cpp: live */
extern volatile int g_pad_rumble_pct;        /* cellPad.c (RACiT): the Rumble row, live */
int cellPad_host_pad0_menu_button(void);     /* cellPad.c: touchpad / PS / Guide on port 0 */
uint32_t cellPad_host_pad0_buttons(void);    /* cellPad.c: port 0's real pad */
int cellPad_host_pad0_analog(uint8_t out[6]);
int rsx_photo_capture_crop(int crop[4]);     /* rsx_photo.c (QfB): the frame's crop in the window, as last drawn */
}

namespace {

/* ---- options -> engine ----------------------------------------------------------------------------------------- */
int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

bool env_set(const char* k, const char* v)   /* true when it changed */
{
    const char* cur = getenv(k);
    if (cur && !strcmp(cur, v)) return false;
    _putenv_s(k, v);
    return true;
}
bool env_has(const char* k) { const char* v = getenv(k); return v && *v; }

const char* const kAaEnv[] = { "0", "fxaa", "msaa2", "msaa4", "msaa8" };
const int kAaVal[] = { 0, 1, 2, 4, 8 };

/* The options into the engine's environment; live = also into the running engine (window thread only). */
void apply_options(bool live)
{
    rsx_host_options o;
    rsx_host_ui_options(&o);
    bool disp = false;
    disp |= env_set("RSX_DISPLAY", o.display_mode == RSX_UI_DISPLAY_EXCLUSIVE ? "fullscreen"
                                 : o.display_mode == RSX_UI_DISPLAY_BORDERLESS ? "borderless" : "windowed");
    if (o.win_w > 0 && o.win_h > 0) { char b[32]; snprintf(b, sizeof b, "%dx%d", o.win_w, o.win_h); disp |= env_set("RSX_WINDOW", b); }
    disp |= env_set("RSX_VSYNC", o.vsync == RSX_UI_VSYNC_FIFO ? "1" : "0");
    { char b[32]; snprintf(b, sizeof b, "%g", (double)o.res_scale); disp |= env_set("RSX_SCALE", b); }
    const int aa = clampi(o.msaa, 0, 4);
    const bool aa_new = env_set("RSX_AA", kAaEnv[aa]);
    { char b[8]; snprintf(b, sizeof b, "%d", o.aniso ? o.aniso : 1); env_set("RSX_ANISO", b); }
    { char b[8]; snprintf(b, sizeof b, "%d", o.shadow_res); disp |= env_set("RSX_SHADOW_SCALE", b); }
    { char b[8]; snprintf(b, sizeof b, "%d", o.bloom_res); disp |= env_set("RSX_BLOOM_SCALE", b); }
    /* Live in the engine without a reload (RACiT's options, 2026-12-21) */
    g_rsx_trilinear = o.trilinear;
    g_rsx_out_upscale = o.upscale == RSX_UI_UPSCALE_SHARP ? 1 : o.upscale == RSX_UI_UPSCALE_NEAREST ? 2 : 0;
    g_rsx_out_sharpness = (float)o.sharpness / 10.0f;
    g_rsx_out_gamma = o.brightness ? exp2f(-0.1f * (float)o.brightness) : 1.0f;
    g_rsx_tex_lod_bias = o.tex_sharp == 2 ? -1.0f : o.tex_sharp ? -0.5f : 0.0f;
    g_rsx_crop_bars = o.crop_bars ? 8 : 0;
    g_rsx_present_stretch = !o.keep_aspect;
    g_qfb_fov_pct = o.fov;
    /* DualSense Plus' live settings, read by cellPad.c from the process environment */
    env_set("TOD_DS_LIGHT", o.ds_lightbar ? "1" : "0");
    env_set("TOD_DS_MOTION", o.ds_motion ? "1" : "0");
    /* ... and by qfb_dualsense.cpp (every 250 ms) and ds_haptics.c (every second) */
    env_set("TOD_DS_TRIGGERS", o.ds_triggers ? "1" : "0");
    { char b[8]; snprintf(b, sizeof b, "%d", clampi(o.ds_trig_str, 10, 100)); env_set("TOD_DS_TRIGGER_STRENGTH", b); }
    env_set("TOD_DS_FIRE_R2", o.ds_swap ? "1" : "0");
    env_set("TOD_DS_SPEAKER", o.ds_speaker ? "1" : "0");
    { char b[8]; snprintf(b, sizeof b, "%d", clampi(o.ds_volume, 0, 100)); env_set("TOD_DS_SPEAKER_VOLUME", b); }
    env_set("TOD_DS_HAPTICS", o.ds_haptics ? "1" : "0");
    { char b[8]; snprintf(b, sizeof b, "%d", clampi(o.ds_haptic_vol, 10, 100)); env_set("TOD_DS_HAPTIC_STRENGTH", b); }
    { char b[8]; snprintf(b, sizeof b, "%d", clampi(o.ds_rumble, 0, 100)); env_set("RACACIT_DS_RUMBLE", b); }
    if (!live) return;
    g_pad_rumble_pct = clampi(o.ds_rumble, 0, 100);
    g_rsx_aniso = o.aniso ? o.aniso : 1;
    if (aa_new) { g_rsx_aa_pending = kAaVal[aa]; disp = true; }
    if (disp) g_rsx_display_reload = 1;
}

/* An RSX_* setting from before the menu (qfb.ini, test scripts) becomes the menu's when the menu's own is not set. */
void from_rsx(const char* racacit, const char* rsx, const char* (*map)(const char*))
{
    if (env_has(racacit) || !env_has(rsx)) return;
    const char* v = map ? map(getenv(rsx)) : getenv(rsx);
    if (v && *v) _putenv_s(racacit, v);
}

/* ---- window thread ---------------------------------------------------------------------------------------------- */
HWND s_hwnd;
const UINT_PTR kTimer = 0x51FB;
const UINT kWmWake = WM_APP + 0x1A1;
std::mutex s_q_lock;
std::vector<SDL_Event> s_q;                 /* pad events for the window thread, under s_q_lock */
std::atomic<int> s_q_posted{0};
unsigned s_applied_gen = ~0u;
int s_mx = -1, s_my = -1;                   /* the last mouse position (relative motion) */
bool s_quitting;
uint8_t s_keys[SDL_NUM_SCANCODES];          /* held keys (photo mode's hold-to-repeat), window thread */
std::atomic<int> s_rel{0};                  /* photo mode's look: the engine's raw mouse, motion handed over in ui_tick */
std::atomic<uint32_t> s_pad_real{0};        /* port 0's real buttons (the pad thread's last sweep) */

void ui_quit()
{
    if (s_quitting) return;
    s_quitting = true;
    fprintf(stderr, "[settings] Quit game (Settings menu)\n");
    if (s_hwnd) PostMessageA(s_hwnd, WM_CLOSE, 0, 0);
}

void ui_dispatch(const SDL_Event& e)
{
    if (rsx_host_ui_event(&e) == 1) ui_quit();
}

void ui_tick()
{
    std::vector<SDL_Event> q;
    { std::lock_guard<std::mutex> g(s_q_lock); q.swap(s_q); s_q_posted = 0; }
    for (const SDL_Event& e : q) ui_dispatch(e);
    if (s_rel.load()) {   /* photo mode's look: the raw mouse while the right button is held */
        int dx = 0, dy = 0;
        rsx_host_mouse_take_motion(&dx, &dy);
        if (dx || dy) {
            SDL_Event e; memset(&e, 0, sizeof e);
            e.type = SDL_MOUSEMOTION;
            e.motion.x = s_mx; e.motion.y = s_my; e.motion.xrel = dx; e.motion.yrel = dy;
            e.motion.state = SDL_BUTTON_RMASK;
            ui_dispatch(e);
        }
    }
    rsx_host_ui_poll_script();
    rsx_host_options o;
    rsx_host_ui_options(&o);
    if (o.gen != s_applied_gen) { s_applied_gen = o.gen; apply_options(true); }
}

/* Win32 virtual key -> SDL key and scan code (SDL's keyboard is not initialized here: no video subsystem). */
bool map_key(WPARAM vk, LPARAM lp, SDL_Keycode* sym, SDL_Scancode* sc)
{
    const bool ext = (lp >> 24) & 1;
    if (vk >= VK_F1 && vk <= VK_F12) { *sym = SDLK_F1 + (SDL_Keycode)(vk - VK_F1); *sc = (SDL_Scancode)(SDL_SCANCODE_F1 + (vk - VK_F1)); return true; }
    if (vk >= 'A' && vk <= 'Z') { *sym = SDLK_a + (SDL_Keycode)(vk - 'A'); *sc = (SDL_Scancode)(SDL_SCANCODE_A + (vk - 'A')); return true; }
    if (vk >= '1' && vk <= '9') { *sym = SDLK_1 + (SDL_Keycode)(vk - '1'); *sc = (SDL_Scancode)(SDL_SCANCODE_1 + (vk - '1')); return true; }
    switch (vk) {
    case '0':        *sym = SDLK_0;         *sc = SDL_SCANCODE_0; return true;
    case VK_ESCAPE:  *sym = SDLK_ESCAPE;    *sc = SDL_SCANCODE_ESCAPE; return true;
    case VK_RETURN:  *sym = ext ? SDLK_KP_ENTER : SDLK_RETURN; *sc = ext ? SDL_SCANCODE_KP_ENTER : SDL_SCANCODE_RETURN; return true;
    case VK_SPACE:   *sym = SDLK_SPACE;     *sc = SDL_SCANCODE_SPACE; return true;
    case VK_BACK:    *sym = SDLK_BACKSPACE; *sc = SDL_SCANCODE_BACKSPACE; return true;
    case VK_TAB:     *sym = SDLK_TAB;       *sc = SDL_SCANCODE_TAB; return true;
    case VK_UP:      *sym = SDLK_UP;        *sc = SDL_SCANCODE_UP; return true;
    case VK_DOWN:    *sym = SDLK_DOWN;      *sc = SDL_SCANCODE_DOWN; return true;
    case VK_LEFT:    *sym = SDLK_LEFT;      *sc = SDL_SCANCODE_LEFT; return true;
    case VK_RIGHT:   *sym = SDLK_RIGHT;     *sc = SDL_SCANCODE_RIGHT; return true;
    case VK_PRIOR:   *sym = SDLK_PAGEUP;    *sc = SDL_SCANCODE_PAGEUP; return true;
    case VK_NEXT:    *sym = SDLK_PAGEDOWN;  *sc = SDL_SCANCODE_PAGEDOWN; return true;
    case VK_HOME:    *sym = SDLK_HOME;      *sc = SDL_SCANCODE_HOME; return true;
    case VK_END:     *sym = SDLK_END;       *sc = SDL_SCANCODE_END; return true;
    case VK_DELETE:  *sym = SDLK_DELETE;    *sc = SDL_SCANCODE_DELETE; return true;
    case VK_SHIFT:   *sym = SDLK_LSHIFT;    *sc = SDL_SCANCODE_LSHIFT; return true;
    case VK_CONTROL: *sym = SDLK_LCTRL;     *sc = SDL_SCANCODE_LCTRL; return true;
    default: return false;
    }
}

Uint16 key_mods()
{
    Uint16 m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= KMOD_LSHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= KMOD_LCTRL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= KMOD_LALT;
    return m;
}

int ui_message(void* hwnd_, unsigned msg, uintptr_t wp, intptr_t lp, intptr_t* res)
{
    const HWND hwnd = (HWND)hwnd_;
    if (!s_hwnd && hwnd) { s_hwnd = hwnd; SetTimer(hwnd, kTimer, 15, NULL); }
    *res = 0;
    switch (msg) {
    case WM_TIMER:
        if (wp != kTimer) return 0;
        ui_tick();
        return 1;
    case kWmWake:
        ui_tick();
        return 1;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        SDL_Keycode sym; SDL_Scancode sc;
        if (!map_key(wp, lp, &sym, &sc)) return 0;
        const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
        const bool had = rsx_host_ui_capturing() != 0;
        if ((unsigned)sc < SDL_NUM_SCANCODES) s_keys[sc] = down ? 1 : 0;
        SDL_Event e; memset(&e, 0, sizeof e);
        e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
        e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
        e.key.repeat = down && ((lp >> 30) & 1) ? 1 : 0;
        e.key.keysym.sym = sym;
        e.key.keysym.scancode = sc;
        e.key.keysym.mod = key_mods();
        ui_dispatch(e);
        const bool alt_enter = sym == SDLK_RETURN && (e.key.keysym.mod & KMOD_ALT);
        /* The menu's own keys never reach the game's window procedure (Alt+Enter would beep); while the menu or
         * photo mode has the input, no key does. */
        return (had || rsx_host_ui_capturing() || sym == SDLK_F1 || sym == SDLK_F2 || sym == SDLK_F11 || alt_enter) ? 1 : 0;
    }
    case WM_MOUSEMOVE: {
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (s_rel.load()) return 1;   /* looking: the raw mouse's motion (ui_tick), the cursor is held still */
        SDL_Event e; memset(&e, 0, sizeof e);
        e.type = SDL_MOUSEMOTION;
        e.motion.x = x; e.motion.y = y;
        e.motion.xrel = s_mx < 0 ? 0 : x - s_mx; e.motion.yrel = s_my < 0 ? 0 : y - s_my;
        e.motion.state = (wp & MK_LBUTTON ? SDL_BUTTON_LMASK : 0) | (wp & MK_RBUTTON ? SDL_BUTTON_RMASK : 0) | (wp & MK_MBUTTON ? SDL_BUTTON_MMASK : 0);
        s_mx = x; s_my = y;
        const bool had = rsx_host_ui_capturing() != 0;
        ui_dispatch(e);
        return had ? 1 : 0;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONDOWN: case WM_MBUTTONUP: {
        const bool down = msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN;
        SDL_Event e; memset(&e, 0, sizeof e);
        e.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
        e.button.button = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) ? SDL_BUTTON_LEFT
                        : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) ? SDL_BUTTON_RIGHT : SDL_BUTTON_MIDDLE;
        e.button.state = down ? SDL_PRESSED : SDL_RELEASED;
        e.button.clicks = 1;
        e.button.x = GET_X_LPARAM(lp); e.button.y = GET_Y_LPARAM(lp);
        const bool had = rsx_host_ui_capturing() != 0;
        ui_dispatch(e);
        return (had || rsx_host_ui_capturing()) ? 1 : 0;
    }
    case WM_MOUSEWHEEL: {
        SDL_Event e; memset(&e, 0, sizeof e);
        e.type = SDL_MOUSEWHEEL;
        e.wheel.y = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
        if (!e.wheel.y) return 0;
        const bool had = rsx_host_ui_capturing() != 0;
        ui_dispatch(e);
        return had ? 1 : 0;
    }
    case WM_KILLFOCUS: {
        memset(s_keys, 0, sizeof s_keys);
        SDL_Event e; memset(&e, 0, sizeof e);
        e.type = SDL_WINDOWEVENT;
        e.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
        ui_dispatch(e);
        return 0;   /* the engine sees it too */
    }
    default:
        return 0;
    }
}

/* ---- pad thread ------------------------------------------------------------------------------------------------- */
struct PadMap { uint32_t bit; Uint8 button; };
/* cellPad's button word: digital1 in the low byte (SELECT 0x01 L3 0x02 R3 0x04 START 0x08 UP 0x10 RIGHT 0x20 DOWN 0x40
 * LEFT 0x80), digital2 above it (L2 R2 L1 R1 TRIANGLE CIRCLE CROSS SQUARE from 0x100). SDL's positions: A = bottom. */
const PadMap kPad[] = {
    { 0x4000, SDL_CONTROLLER_BUTTON_A },        { 0x2000, SDL_CONTROLLER_BUTTON_B },
    { 0x8000, SDL_CONTROLLER_BUTTON_X },        { 0x1000, SDL_CONTROLLER_BUTTON_Y },
    { 0x0400, SDL_CONTROLLER_BUTTON_LEFTSHOULDER }, { 0x0800, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER },
    { 0x0008, SDL_CONTROLLER_BUTTON_START },    { 0x0001, SDL_CONTROLLER_BUTTON_BACK },
    { 0x0002, SDL_CONTROLLER_BUTTON_LEFTSTICK }, { 0x0004, SDL_CONTROLLER_BUTTON_RIGHTSTICK },
    { 0x0010, SDL_CONTROLLER_BUTTON_DPAD_UP },  { 0x0040, SDL_CONTROLLER_BUTTON_DPAD_DOWN },
    { 0x0080, SDL_CONTROLLER_BUTTON_DPAD_LEFT }, { 0x0020, SDL_CONTROLLER_BUTTON_DPAD_RIGHT },
};

void push_events(const SDL_Event* ev, int n)
{
    if (n <= 0) return;
    { std::lock_guard<std::mutex> g(s_q_lock); s_q.insert(s_q.end(), ev, ev + n); }
    if (s_hwnd && !s_q_posted.exchange(1)) PostMessageA(s_hwnd, kWmWake, 0, 0);
}

int pad_family()
{
    const int n = SDL_NumJoysticks();
    for (int i = 0; i < n; i++) {
        if (!SDL_IsGameController(i)) continue;
        switch (SDL_GameControllerTypeForIndex(i)) {
        case SDL_CONTROLLER_TYPE_XBOX360: case SDL_CONTROLLER_TYPE_XBOXONE: return 1;
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO:
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return 2;
        default: return 0;
        }
    }
    return 0;
}

}  // namespace

extern "C" volatile int g_cellPad_select_tap;   /* cellPad.c (QfB copy) */

/* host_input.cpp, every pad sweep (pad thread), with port 0's real buttons. */
extern "C" void tod_overlay_pad_feed(uint32_t real)
{
    static uint32_t last;
    static int last_menu, last_chord, sweeps;
    static Sint16 last_ax[SDL_CONTROLLER_AXIS_MAX];
    SDL_Event ev[48]; int n = 0;
    auto button = [&](Uint8 b, bool down) {
        SDL_Event& e = ev[n++]; memset(&e, 0, sizeof e);
        e.type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
        e.cbutton.which = -1; e.cbutton.button = b; e.cbutton.state = down ? SDL_PRESSED : SDL_RELEASED;
    };
    if ((sweeps++ % 120) == 0) g_racacit_pad_family = pad_family();
    const int menu = cellPad_host_pad0_menu_button();
    if (menu != last_menu) { button(SDL_CONTROLLER_BUTTON_GUIDE, menu != 0); last_menu = menu; }
    /* L3 + R3 together opens and closes the menu, as in ACiT (its check asks SDL for the other stick, which has no
     * controller object here) */
    const int chord = (real & 0x0006) == 0x0006;
    if (chord && !last_chord) { button(SDL_CONTROLLER_BUTTON_GUIDE, true); button(SDL_CONTROLLER_BUTTON_GUIDE, false); }
    last_chord = chord;
    {   /* Select + R3 opens photo mode (as ACiT's cellPad.c), when the menu has not got the pad. While photo mode is on,
         * cellPad gives the game Select only once it has been held 100 ms without R3 (g_cellPad_select_tap): Select
         * alone opens the map, which could come up behind photo mode */
        g_cellPad_select_tap = rsx_photo_enabled() ? 1 : 0;
        static int last_photo;
        const int photo = (real & 0x0005) == 0x0005;
        if (photo && !last_photo && rsx_photo_enabled() && !rsx_photo_active() && !rsx_host_ui_capturing())
            rsx_photo_request_open();
        last_photo = photo;
    }
    s_pad_real.store(real);
    for (const PadMap& m : kPad) {
        const bool now = (real & m.bit) != 0, was = (last & m.bit) != 0;
        if (now != was) button(m.button, now);
    }
    last = real;
    uint8_t an[6];
    if (cellPad_host_pad0_analog(an)) {
        const int axis[6] = { SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_LEFTY, SDL_CONTROLLER_AXIS_RIGHTX,
                              SDL_CONTROLLER_AXIS_RIGHTY, SDL_CONTROLLER_AXIS_TRIGGERLEFT, SDL_CONTROLLER_AXIS_TRIGGERRIGHT };
        for (int i = 0; i < 6; i++) {
            const int v = i < 4 ? clampi(((int)an[i] - 128) * 256, -32768, 32767) : (int)an[i] * 32767 / 255;
            const int a = axis[i];
            if (abs(v - last_ax[a]) < 1024 && !((v == 0) != (last_ax[a] == 0))) continue;
            last_ax[a] = (Sint16)v;
            SDL_Event& e = ev[n++]; memset(&e, 0, sizeof e);
            e.type = SDL_CONTROLLERAXISMOTION;
            e.caxis.which = -1; e.caxis.axis = (Uint8)a; e.caxis.value = (Sint16)v;
        }
    }
    push_events(ev, n);
    g_cellPad_input_block = rsx_host_ui_capturing() ? 1 : 0;
}

/* host_input.cpp: the keyboard and the input script leave port 0 alone while this returns 1. */
extern "C" int tod_overlay_open(void) { return rsx_host_ui_capturing() ? 1 : 0; }

/* rsx_photo.c (QfB): what SDL would say of its window. Relative mode = the engine's raw mouse (the cursor held and
 * hidden in the window); its motion reaches photo mode from ui_tick. Window thread. */
extern "C" int qfb_ui_rel_mouse(int set)
{
    if (set >= 0 && (set != 0) != (s_rel.load() != 0)) {
        s_rel.store(set ? 1 : 0);
        if (set) { int dx, dy; rsx_host_mouse_take_motion(&dx, &dy); }   /* what it did before is not a look */
        rsx_host_mouse_capture(set ? 1 : 0);
    }
    return s_rel.load();
}
extern "C" const unsigned char* qfb_ui_key_state(int* n) { if (n) *n = SDL_NUM_SCANCODES; return s_keys; }
extern "C" void qfb_ui_mouse_pos(int* x, int* y) { if (x) *x = s_mx < 0 ? 0 : s_mx; if (y) *y = s_my < 0 ? 0 : s_my; }
extern "C" int qfb_ui_pad_held(int sdl_button)
{
    const uint32_t real = s_pad_real.load();
    for (const PadMap& m : kPad) if (m.button == sdl_button) return (real & m.bit) ? 1 : 0;
    return 0;
}
/* host_input.cpp: the right button looks (the cursor stays held). */
extern "C" int tod_photo_looking(void) { return s_rel.load(); }

/* rsx_host_ui.c (QfB): the screen and the window's size. */
extern "C" int qfb_ui_desktop_size(int* w, int* h)
{
    HMONITOR mon = MonitorFromWindow(s_hwnd ? s_hwnd : GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi; mi.cbSize = sizeof mi;
    if (!mon || !GetMonitorInfoA(mon, &mi)) return -1;
    *w = mi.rcMonitor.right - mi.rcMonitor.left; *h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    return 0;
}
extern "C" int qfb_ui_window_size(int* w, int* h)
{
    RECT r;
    if (!s_hwnd || !GetClientRect(s_hwnd, &r)) { *w = 1280; *h = 720; return -1; }
    *w = r.right - r.left; *h = r.bottom - r.top;
    return 0;
}

/* ---- drawing (the thread that records the present) ------------------------------------------------------------- */
namespace {

const char* const kVs =
    "cbuffer PC : register(b0) { float4 pc_src; };\n"
    "struct VSIn { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "VSOut main(VSIn i) {\n"
    "    VSOut o;\n"
    "    o.pos = float4(i.pos.x * pc_src.x - 1.0, 1.0 - i.pos.y * pc_src.y, 0.0, 1.0);\n"
    "    o.uv = i.uv; o.col = i.col;\n"
    "    return o;\n"
    "}\n";
const char* const kPs =
    "Texture2D font : register(t0);\n"
    "SamplerState smp : register(s0);\n"
    "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0, float4 col : COLOR0) : SV_Target {\n"
    "    float4 t = font.SampleLevel(smp, uv, 0.0);\n"
    "    return float4(col.rgb * t.rgb, col.a * t.a);\n"
    "}\n";

const int kMaxVerts = 98304;   /* as ACiT's VK_UI_MAX_VERTS */

struct Slot {
    ID3D12Resource* vb = nullptr; size_t cap = 0; void* map = nullptr;
    std::vector<ID3D12Resource*> dead;   /* released when this slot comes round again (the GPU is past it) */
};
struct Gpu {
    ID3D12Device* dev = nullptr;
    ID3D12RootSignature* rs = nullptr;
    ID3D12PipelineState* pso = nullptr;
    ID3D12DescriptorHeap* heap = nullptr;
    ID3D12Resource* tex = nullptr; int tw = 0, th = 0;
    unsigned font_gen = ~0u, sheet_gen = ~0u;
    std::vector<Slot> slots; unsigned frame = 0;
    rsx_ui_font font;
    rsx_ui_vtx* verts = nullptr;
    bool failed = false, ready = false;
} g;
std::mutex s_font_lock;   /* g.font: rebuilt on the present's thread (font_upload), read by photo_save */

template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

ID3DBlob* compile(const char* src, const char* target)
{
    ID3DBlob* code = nullptr; ID3DBlob* err = nullptr;
    const HRESULT hr = D3DCompile(src, strlen(src), "qfb_ui", nullptr, nullptr, "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) fprintf(stderr, "[settings] overlay shader (%s) failed: %s\n", target, err ? (const char*)err->GetBufferPointer() : "?");
    release(err);
    return SUCCEEDED(hr) ? code : nullptr;
}

bool gpu_init(ID3D12Device* dev)
{
    g.dev = dev;
    D3D12_DESCRIPTOR_RANGE range = {};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; range.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER p[2] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[0].Constants.Num32BitValues = 4;
    p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[1].DescriptorTable.NumDescriptorRanges = 1; p[1].DescriptorTable.pDescriptorRanges = &range;
    p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC ss = {};
    ss.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    ss.AddressU = ss.AddressV = ss.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    ss.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    ss.MaxLOD = D3D12_FLOAT32_MAX;
    ss.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rd = {};
    rd.NumParameters = 2; rd.pParameters = p; rd.NumStaticSamplers = 1; rd.pStaticSamplers = &ss;
    rd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* sig = nullptr; ID3DBlob* err = nullptr;
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) ||
        FAILED(dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g.rs)))) {
        fprintf(stderr, "[settings] overlay root signature failed\n");
        release(sig); release(err); return false;
    }
    release(sig); release(err);
    ID3DBlob* vs = compile(kVs, "vs_5_0");
    ID3DBlob* ps = compile(kPs, "ps_5_0");
    if (!vs || !ps) { release(vs); release(ps); return false; }
    const D3D12_INPUT_ELEMENT_DESC il[3] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 0,  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 8,  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = g.rs;
    pd.VS = { vs->GetBufferPointer(), vs->GetBufferSize() };
    pd.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
    D3D12_RENDER_TARGET_BLEND_DESC& b = pd.BlendState.RenderTarget[0];
    b.BlendEnable = TRUE;
    b.SrcBlend = D3D12_BLEND_SRC_ALPHA; b.DestBlend = D3D12_BLEND_INV_SRC_ALPHA; b.BlendOp = D3D12_BLEND_OP_ADD;
    b.SrcBlendAlpha = D3D12_BLEND_ZERO; b.DestBlendAlpha = D3D12_BLEND_ONE; b.BlendOpAlpha = D3D12_BLEND_OP_ADD;   /* as ACiT's */
    b.LogicOp = D3D12_LOGIC_OP_NOOP;
    b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pd.SampleMask = UINT_MAX;
    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pd.RasterizerState.DepthClipEnable = TRUE;
    pd.DepthStencilState.DepthEnable = FALSE;
    pd.InputLayout = { il, 3 };
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.NumRenderTargets = 1;
    pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;   /* the engine's swap chain */
    pd.SampleDesc.Count = 1;
    const HRESULT hr = dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&g.pso));
    release(vs); release(ps);
    if (FAILED(hr)) { fprintf(stderr, "[settings] overlay pipeline failed (0x%08lX)\n", (unsigned long)hr); return false; }
    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = 1; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g.heap)))) { fprintf(stderr, "[settings] overlay heap failed\n"); return false; }
    g.verts = (rsx_ui_vtx*)malloc(sizeof(rsx_ui_vtx) * kMaxVerts);
    memset(&g.font, 0, sizeof g.font);
    return g.verts != nullptr;
}

ID3D12Resource* upload_buffer(size_t size)
{
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = size; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
    rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* r = nullptr;
    if (FAILED(g.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
    return r;
}

void barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
{
    D3D12_RESOURCE_BARRIER br = {};
    br.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    br.Transition.pResource = r; br.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    br.Transition.StateBefore = a; br.Transition.StateAfter = b;
    list->ResourceBarrier(1, &br);
}

/* The atlas at the size this window wants: the font (white, coverage in alpha) with the save screen's icon sheet
 * below it, as ACiT's vk_pp_font. */
bool font_upload(ID3D12GraphicsCommandList* list, Slot& slot, unsigned w, unsigned h)
{
    std::unique_lock<std::mutex> lk(s_font_lock);   /* photo_save reads the font on the walker thread */
    const int font_new = rsx_host_ui_font_for(&g.font, (int)w, (int)h);
    lk.unlock();
    const unsigned sheet_gen = rsx_host_ui_sheet(nullptr);
    if (!font_new && g.tex && g.font_gen == g.font.gen && g.sheet_gen == sheet_gen) return true;
    if (!g.font.pixels) return false;
    int aw = 0, ah = 0;
    rsx_host_ui_atlas_size(&g.font, &aw, &ah);
    std::vector<uint8_t> px((size_t)aw * (size_t)ah * 4, 0);
    for (int y = 0; y < g.font.atlas_h; y++)
        for (int x = 0; x < g.font.atlas_w; x++) {
            uint8_t* d = &px[((size_t)y * aw + x) * 4];
            d[0] = d[1] = d[2] = 255; d[3] = g.font.pixels[(size_t)y * g.font.atlas_w + x];
        }
    rsx_host_ui_sheet(&px[(size_t)g.font.atlas_h * aw * 4]);
    if (aw != RSX_UI_SHEET_W) {   /* the sheet came in at its own width: spread its rows */
        for (int y = RSX_UI_SHEET_H - 1; y >= 0; y--) {
            memmove(&px[((size_t)(g.font.atlas_h + y) * aw) * 4], &px[(size_t)g.font.atlas_h * aw * 4 + (size_t)y * RSX_UI_SHEET_W * 4],
                    (size_t)RSX_UI_SHEET_W * 4);
            memset(&px[((size_t)(g.font.atlas_h + y) * aw + RSX_UI_SHEET_W) * 4], 0, (size_t)(aw - RSX_UI_SHEET_W) * 4);
        }
    }
    D3D12_RESOURCE_DESC td = {};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width = (UINT64)aw; td.Height = (UINT)ah; td.DepthOrArraySize = 1;
    td.MipLevels = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    bool fresh = false;
    if (!g.tex || g.tw != aw || g.th != ah) {
        if (g.tex) { slot.dead.push_back(g.tex); g.tex = nullptr; }
        D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        if (FAILED(g.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g.tex)))) {
            fprintf(stderr, "[settings] overlay atlas %dx%d failed\n", aw, ah);
            return false;
        }
        g.tw = aw; g.th = ah; fresh = true;
        D3D12_SHADER_RESOURCE_VIEW_DESC sd = {};
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sd.Texture2D.MipLevels = 1;
        g.dev->CreateShaderResourceView(g.tex, &sd, g.heap->GetCPUDescriptorHandleForHeapStart());
    }
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp; UINT rows = 0; UINT64 row_bytes = 0, total = 0;
    g.dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, &rows, &row_bytes, &total);
    ID3D12Resource* up = upload_buffer((size_t)total);
    if (!up) return false;
    uint8_t* dst = nullptr;
    D3D12_RANGE none = { 0, 0 };
    if (FAILED(up->Map(0, &none, (void**)&dst))) { up->Release(); return false; }
    for (UINT y = 0; y < rows; y++) memcpy(dst + fp.Offset + (size_t)y * fp.Footprint.RowPitch, &px[(size_t)y * aw * 4], (size_t)aw * 4);
    up->Unmap(0, nullptr);
    if (!fresh) barrier(list, g.tex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION dl = {}; dl.pResource = g.tex; dl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; dl.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION sl = {}; sl.pResource = up; sl.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; sl.PlacedFootprint = fp;
    list->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
    barrier(list, g.tex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    slot.dead.push_back(up);
    g.font_gen = g.font.gen; g.sheet_gen = sheet_gen;
    return true;
}

void ui_render(void* dev_, void*, void* list_, uint64_t rtv, unsigned w, unsigned h, int frames)
{
    rsx_host_ui_on_present();   /* the FPS counter and its lows, the pacing and refresh notices */
    if (g.failed || !w || !h) return;
    if (!rsx_host_ui_visible()) return;
    ID3D12Device* dev = (ID3D12Device*)dev_;
    ID3D12GraphicsCommandList* list = (ID3D12GraphicsCommandList*)list_;
    if (!g.ready) {
        if (!gpu_init(dev)) { g.failed = true; fprintf(stderr, "[settings] the menu cannot be drawn (overlay setup failed)\n"); return; }
        g.ready = true;
    }
    if (frames < 1) frames = 1;
    if ((int)g.slots.size() < frames) g.slots.resize((size_t)frames);
    Slot& slot = g.slots[g.frame++ % (unsigned)frames];
    for (ID3D12Resource* r : slot.dead) r->Release();
    slot.dead.clear();
    if (!font_upload(list, slot, w, h) || !g.tex) return;
    const int n = rsx_host_ui_build(&g.font, (int)w, (int)h, g.verts, kMaxVerts);
    if (n <= 0) return;
    const size_t bytes = (size_t)n * sizeof(rsx_ui_vtx);
    if (slot.cap < bytes) {
        if (slot.vb) { slot.vb->Unmap(0, nullptr); slot.dead.push_back(slot.vb); slot.vb = nullptr; slot.map = nullptr; }
        size_t cap = 64 * 1024; while (cap < bytes) cap *= 2;
        slot.vb = upload_buffer(cap);
        D3D12_RANGE none = { 0, 0 };
        if (!slot.vb || FAILED(slot.vb->Map(0, &none, &slot.map))) { release(slot.vb); slot.cap = 0; return; }
        slot.cap = cap;
    }
    memcpy(slot.map, g.verts, bytes);
    list->SetGraphicsRootSignature(g.rs);
    list->SetPipelineState(g.pso);
    ID3D12DescriptorHeap* heaps[1] = { g.heap };
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(1, g.heap->GetGPUDescriptorHandleForHeapStart());
    const float pc[4] = { 2.0f / (float)w, 2.0f / (float)h, 0.0f, 0.0f };
    list->SetGraphicsRoot32BitConstants(0, 4, pc, 0);
    D3D12_VIEWPORT vp = { 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
    D3D12_RECT sc = { 0, 0, (LONG)w, (LONG)h };
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &sc);
    D3D12_CPU_DESCRIPTOR_HANDLE rh; rh.ptr = (SIZE_T)rtv;
    list->OMSetRenderTargets(1, &rh, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D12_VERTEX_BUFFER_VIEW vbv = { slot.vb->GetGPUVirtualAddress(), (UINT)bytes, (UINT)sizeof(rsx_ui_vtx) };
    list->IASetVertexBuffers(0, 1, &vbv);
    list->DrawInstanced((UINT)n, 1, 0, 0);
}

/* ---- photo mode's picture ------------------------------------------------------------------------------------------ */

/* One overlay quad (rsx_photo.c's pq: 6 vertices, axis-aligned, corners at 0 and 2) over the RGBA picture, as the
 * overlay's shader and blend would draw it: the colour times the atlas (white glyphs, coverage in alpha). (sx, sy, ox,
 * oy): window pixels -> picture pixels. */
void raster_quad(uint8_t* px, int w, int h, int stride, const rsx_ui_vtx* v, float sx, float sy, float ox, float oy,
                 const rsx_ui_font& f, int aw, int ah)
{
    const float X0 = ox + v[0].x * sx, Y0 = oy + v[0].y * sy, X1 = ox + v[2].x * sx, Y1 = oy + v[2].y * sy;
    if (!(X1 > X0) || !(Y1 > Y0)) return;
    /* the pixels whose centre is inside, as the GPU's rasterizer: quads that meet leave no seam */
    const int x0 = std::max(0, (int)ceilf(X0 - 0.5f)), x1 = std::min(w, (int)ceilf(X1 - 0.5f));
    const int y0 = std::max(0, (int)ceilf(Y0 - 0.5f)), y1 = std::min(h, (int)ceilf(Y1 - 0.5f));
    const uint32_t c = v[0].rgba;
    const float cr = (float)(c & 255), cg = (float)((c >> 8) & 255), cb = (float)((c >> 16) & 255), ca = (float)(c >> 24) / 255.0f;
    const bool solid = v[0].u == v[2].u && v[0].v == v[2].v;
    for (int y = y0; y < y1; y++) {
        const float py = (float)y + 0.5f;
        const float ty = (py - Y0) / (Y1 - Y0), tv = (v[0].v + (v[2].v - v[0].v) * ty) * (float)ah - 0.5f;
        uint8_t* row = px + (size_t)y * stride;
        for (int x = x0; x < x1; x++) {
            const float pxc = (float)x + 0.5f;
            float cov = 1.0f;
            if (!solid) {   /* bilinear, as the overlay's sampler, from the font's coverage */
                const float tu = (v[0].u + (v[2].u - v[0].u) * ((pxc - X0) / (X1 - X0))) * (float)aw - 0.5f;
                const int ix = (int)floorf(tu), iy = (int)floorf(tv);
                const float fx = tu - (float)ix, fy = tv - (float)iy;
                auto at = [&](int qx, int qy) -> float {
                    if (qx < 0 || qy < 0 || qx >= f.atlas_w || qy >= f.atlas_h) return 0.0f;
                    return (float)f.pixels[(size_t)qy * f.atlas_w + qx] / 255.0f;
                };
                cov = (at(ix, iy) * (1 - fx) + at(ix + 1, iy) * fx) * (1 - fy) + (at(ix, iy + 1) * (1 - fx) + at(ix + 1, iy + 1) * fx) * fy;
            }
            const float a = ca * cov;
            if (a <= 0.0f) continue;
            uint8_t* d = row + (size_t)x * 4;
            d[0] = (uint8_t)(d[0] + (cr - d[0]) * a + 0.5f);
            d[1] = (uint8_t)(d[1] + (cg - d[1]) * a + 0.5f);
            d[2] = (uint8_t)(d[2] + (cb - d[2]) * a + 0.5f);
        }
    }
}

/* The engine's save (walker thread): the frame's decorations as the window shows them, scaled from the window's crop
 * onto the photo's, then rsx_photo_save (the crop, the PNG). */
void photo_save(const unsigned char* rgba, int w, int h, int stride, const int crop[4])
{
    int wc[4] = { 0, 0, 0, 0 };
    std::vector<rsx_ui_vtx> verts;
    int n = 0;
    std::lock_guard<std::mutex> lk(s_font_lock);
    if (g.font.pixels && rsx_photo_capture_crop(wc) && wc[2] > 0 && wc[3] > 0 && crop[2] > 0 && crop[3] > 0) {
        int aw = 0, ah = 0;
        rsx_host_ui_atlas_size(&g.font, &aw, &ah);
        verts.resize(8192);
        n = rsx_photo_build(&g.font, (float)aw, (float)ah, wc[0] + wc[2], wc[1] + wc[3], verts.data(), (int)verts.size(), 1);
        if (n > 0) {
            std::vector<uint8_t> pic((size_t)h * stride);
            memcpy(pic.data(), rgba, pic.size());
            const float sx = (float)crop[2] / (float)wc[2], sy = (float)crop[3] / (float)wc[3];
            const float ox = (float)crop[0] - (float)wc[0] * sx, oy = (float)crop[1] - (float)wc[1] * sy;
            for (int i = 0; i + 6 <= n; i += 6) raster_quad(pic.data(), w, h, stride, &verts[(size_t)i], sx, sy, ox, oy, g.font, aw, ah);
            fprintf(stderr, "[photo] frame decorations: %d quads (window crop %dx%d -> photo %dx%d)\n", n / 6, wc[2], wc[3], crop[2], crop[3]);
            rsx_photo_save(pic.data(), w, h, stride, crop);
            return;
        }
    }
    rsx_photo_save(rgba, w, h, stride, crop);
}

}  // namespace

/* RACiT 12/20 (owner: "hitting save just makes the screen blink and load doesn't show a menu of saves, just loads the
 * most recent save"): the game's Save and Load are cellSaveDataListSave2 / ListLoad2, where a PS3 shows its save list.
 * cellSaveData.c asks a picker hook and, with none installed, takes the newest save itself -- QfB never installed one
 * (Tools of Destruction's picker lives in tod_overlay.cpp, which QfB does not build). This hook puts up the Settings
 * menu's save screen (A Crack in Time's, rsx_host_ui_save_pick): every save with its ICON0, title, place and time, a
 * "New save" row when saving, overwrite and delete with a confirmation. RACACIT_SAVE_UI=0 (or TOD_SAVE_PICKER=0)
 * goes back to the automatic pick. */
extern "C" {
typedef int (*cellSaveData_pick_hook_t)(int, int, const char* const*, const char* const*, int, int);
void cellSaveData_set_pick_hook(cellSaveData_pick_hook_t fn);   /* cellSaveData.c */
const char* cellSaveData_root(void);
unsigned char* stbi_load(const char* filename, int* x, int* y, int* comp, int req_comp);   /* cellPngDec.c owns stb_image */
void stbi_image_free(void* p);
}
namespace {
/* PARAM.SFO: one UTF-8 string value by key ("" when missing). */
std::string sfo_value(const std::string& path, const char* key)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return {};
    std::vector<unsigned char> b;
    unsigned char buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0 && b.size() < (1u << 20)) b.insert(b.end(), buf, buf + n);
    fclose(f);
    auto u32 = [&](size_t o) { return o + 4 <= b.size() ? (uint32_t)b[o] | (uint32_t)b[o + 1] << 8 | (uint32_t)b[o + 2] << 16 | (uint32_t)b[o + 3] << 24 : 0u; };
    auto u16 = [&](size_t o) { return o + 2 <= b.size() ? (uint32_t)b[o] | (uint32_t)b[o + 1] << 8 : 0u; };
    if (b.size() < 20 || memcmp(b.data(), "\0PSF", 4)) return {};
    const uint32_t kt = u32(8), dt = u32(12), cnt = u32(16);
    for (uint32_t i = 0; i < cnt && 20 + i * 16 + 16 <= b.size(); i++) {
        const size_t e = 20 + i * 16;
        const size_t ko = kt + u16(e);
        if (ko >= b.size() || strcmp((const char*)&b[ko], key)) continue;
        const size_t vo = dt + u32(e + 12), vl = u32(e + 4);
        if (vo + vl > b.size()) return {};
        std::string v((const char*)&b[vo], vl);
        v.resize(strlen(v.c_str()));
        return v;
    }
    return {};
}
int del_save(const char* dir)
{
    const char* root = cellSaveData_root();
    if (!root || !dir || !*dir || strchr(dir, '/') || strchr(dir, '\\') || strstr(dir, "..")) return -1;
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", root, dir);
    for (char* c = path; *c; c++) if (*c == '/') *c = '\\';
    char from[1210] = {};                     /* SHFileOperation wants a double-NUL list */
    snprintf(from, sizeof from - 1, "%s", path);
    SHFILEOPSTRUCTA op = {};
    op.wFunc = FO_DELETE; op.pFrom = from; op.fFlags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    const int r = SHFileOperationA(&op);
    fprintf(stderr, "[savepick] delete %s -> %s\n", dir, r == 0 ? "done" : "failed");
    return r == 0 && !op.fAnyOperationsAborted ? 0 : -1;
}
int save_pick_hook(int is_save, int n, const char* const* names, const char* const* infos, int new_idx, int def_idx)
{
    const char* root = cellSaveData_root();
    std::vector<rsx_save_entry> ent;
    std::vector<int> idx;                     /* ent[k] -> names[idx[k]] */
    std::vector<unsigned char*> icons;
    for (int i = 0; i < n; i++) {
        if (i == new_idx) continue;
        rsx_save_entry e;
        memset(&e, 0, sizeof e);
        snprintf(e.dir, sizeof e.dir, "%s", names[i]);
        const std::string d = std::string(root ? root : ".") + "/" + names[i];
        const std::string t = sfo_value(d + "/PARAM.SFO", "TITLE"), st = sfo_value(d + "/PARAM.SFO", "SUB_TITLE"),
                          dt = sfo_value(d + "/PARAM.SFO", "DETAIL");
        snprintf(e.title, sizeof e.title, "%s", t.empty() ? names[i] : t.c_str());
        snprintf(e.subtitle, sizeof e.subtitle, "%s", st.c_str());
        snprintf(e.detail, sizeof e.detail, "%s", dt.c_str());
        const char* inf = infos[i] ? infos[i] : "";         /* "YYYY-MM-DD  HH:MM   -   subtitle" (cellSaveData.c) */
        if (inf[0] >= '0' && inf[0] <= '9' && strlen(inf) >= 17) snprintf(e.when, sizeof e.when, "%.17s", inf);
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExA(d.c_str(), GetFileExInfoStandard, &fa))
            e.mtime = (long long)(((unsigned long long)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime);
        int w = 0, h = 0, c = 0;
        unsigned char* px = stbi_load((d + "/ICON0.PNG").c_str(), &w, &h, &c, 4);
        if (px) { e.icon = px; e.icon_w = w; e.icon_h = h; icons.push_back(px); }
        ent.push_back(e);
        idx.push_back(i);
    }
    int initial = RSX_SAVE_PICK_NEW;
    for (size_t k = 0; k < idx.size(); k++) if (idx[k] == def_idx) initial = (int)k;
    if (def_idx == new_idx && new_idx >= 0) initial = RSX_SAVE_PICK_NEW;
    else if (initial == RSX_SAVE_PICK_NEW && !ent.empty()) initial = 0;
    fprintf(stderr, "[savepick] save screen (%s, %d saves%s)\n", is_save ? "save" : "load", (int)ent.size(), new_idx >= 0 ? ", new save offered" : "");
    const int r = rsx_host_ui_save_pick(is_save, ent.data(), (int)ent.size(), new_idx >= 0, initial, del_save);
    for (unsigned char* p : icons) stbi_image_free(p);
    if (r == RSX_SAVE_PICK_UNAVAILABLE) return -2;
    if (r == RSX_SAVE_PICK_CANCEL) return -1;
    if (r == RSX_SAVE_PICK_NEW) return new_idx >= 0 ? new_idx : -1;
    return r >= 0 && r < (int)idx.size() ? idx[r] : -1;
}
}  // namespace

/* qfb_main.cpp, after qfb.ini is in the environment and before the engine starts: the menu's options (with
 * older RSX_* settings taken over), the engine's environment from them, and the overlay hooks. */
extern "C" void qfb_ui_env_init(const char* settings_path)
{
    if (!env_has("RACACIT_SETTINGS_FILE") && settings_path && *settings_path) _putenv_s("RACACIT_SETTINGS_FILE", settings_path);
    from_rsx("RACACIT_DISPLAY_MODE", "RSX_DISPLAY", [](const char* v) -> const char* {
        return !_stricmp(v, "borderless") ? "borderless" : (!_stricmp(v, "fullscreen") || !_stricmp(v, "exclusive")) ? "fullscreen" : "windowed"; });
    from_rsx("RACACIT_WINDOW_SIZE", "RSX_WINDOW", nullptr);
    from_rsx("RACACIT_PRESENT_MODE", "RSX_VSYNC", [](const char* v) -> const char* { return atoi(v) ? "fifo" : "immediate"; });
    from_rsx("RACACIT_RES_SCALE", "RSX_SCALE", nullptr);
    from_rsx("RACACIT_ANISO", "RSX_ANISO", nullptr);
    from_rsx("RACACIT_MSAA", "RSX_AA", [](const char* v) -> const char* {
        return (!_stricmp(v, "fxaa") || !strcmp(v, "1")) ? "fxaa" : !_stricmp(v, "msaa2") ? "2" : !_stricmp(v, "msaa4") ? "4"
             : !_stricmp(v, "msaa8") ? "8" : "off"; });
    from_rsx("RACACIT_SHADOW_RES", "RSX_SHADOW_SCALE", nullptr);
    from_rsx("RACACIT_BLOOM_RES", "RSX_BLOOM_SCALE", nullptr);
    from_rsx("RACACIT_CROP_BARS", "RSX_CROP_BARS", nullptr);
    from_rsx("RACACIT_TEX_SHARP", "RSX_TEX_LOD_BIAS", [](const char* v) -> const char* {
        const double b = atof(v); return b <= -0.75 ? "2" : b < -0.1 ? "1" : "0"; });
    if (!env_has("RACACIT_ANISO")) _putenv_s("RACACIT_ANISO", "16");   /* the engine's own default */
    rsx_host_ui_load_options();
    rsx_host_options o;
    rsx_host_ui_options(&o);
    rsx_host_ui_attach(nullptr, 16.0f, o.res_scale);
    g_racacit_kbm_on = 1;   /* Esc is the game's START (host_input.cpp); F1, the touchpad, PS / Guide or L3+R3 open the menu */
    g_racacit_msaa = o.msaa;
    apply_options(false);
    s_applied_gen = o.gen;
    RsxD3D12Overlay ov = {};
    ov.message = ui_message;
    ov.render = ui_render;
    rsx_d3d12_set_overlay(&ov);
    { const char* sp = getenv("TOD_SAVE_PICKER"); if (!(sp && sp[0] == '0')) cellSaveData_set_pick_hook(save_pick_hook); }   /* 12/20 */
    if (rsx_photo_enabled()) {   /* photo mode's pass, its view and the photo (rsx_photo.c) */
        RsxD3D12Photo ph = {};
        ph.pass = rsx_photo_pass; ph.view = rsx_photo_set_view; ph.take = rsx_photo_take_request; ph.save = photo_save;
        rsx_d3d12_set_photo(&ph);
        fprintf(stderr, "[photo] photo mode on (RACACIT_PHOTO_MODE=1): F2, Select + R3, or Photo mode in the Settings menu\n");
    }
    fprintf(stderr, "[settings] RACiT Settings menu: F1, the touchpad, PS / Guide or L3+R3 (saved to %s)\n",
            env_has("RACACIT_SETTINGS_FILE") ? getenv("RACACIT_SETTINGS_FILE") : "(nowhere)");
}
