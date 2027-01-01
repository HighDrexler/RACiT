// RaCACiT Launcher (Windows): imports the player's own copy of A Crack in Time,
// manages settings, saves, mods and builds, and starts the game. The Windows
// counterpart of the Android launcher (android/), in the same look. The same screens on
// macOS: an SDL window feeding this file's window procedure (mac/launcher/app_mac.h, main at the end).
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX   // windows.h min/max macros break std::min/std::max with MSVC
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#else
#include "app_mac.h"
#endif
#include <SDL2/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <thread>
#include <vector>

#include "gfx.h"
#include "store.h"
#ifdef _WIN32
#include "shortcut.h"
#endif

static const char* kLauncherVersion = "1.7";
const char* g_launcher_version = kLauncherVersion;
// Frame pacing's default, as the game's (rsx_be_proxy.c PX_PACE_DEFAULT): on for Windows,
// where unpaced presents at a steady 60 spread 14-21 ms; off on macOS (update 1.20 on Macs
// fell from 57 to 33 fps paced, #119).
#ifdef __APPLE__
static const char* const kPaceDefault = "0";
#else
static const char* const kPaceDefault = "1";
#endif
enum { WM_APP_TASK = WM_APP + 1, WM_APP_GAME_EXIT, WM_APP_UPDATE, WM_APP_PAD, WM_APP_GAME_NEXT, WM_APP_PLAY, TIMER_TICK = 1 };

// ---- screen model ------------------------------------------------------------------------
enum Kind { K_BUTTON, K_OPTION, K_HEADER, K_FIELD };
struct Item {
    Kind kind = K_BUTTON;
    std::string label, sub;                       // K_OPTION: sub = the value; K_FIELD: sub = the text
    std::function<void()> act;
    std::function<void(int)> change;              // K_OPTION: -1 / +1
    std::function<void(const std::string&)> commit;   // K_FIELD
    bool enabled = true, accent = false;
    Rect rc{};
};
struct Info { std::string label, value; uint32_t color = col::TEXT; };
struct Screen {
    std::string title, subtitle;
    std::vector<Info> info;
    std::vector<Item> items;
    std::function<void()> back;
    std::function<void()> build;
};
struct Overlay {
    enum Type { NONE, MESSAGE, CONFIRM, PROGRESS, CAPTURE } type = NONE;
    std::string title, text, yes = "OK", no = "Cancel";
    std::function<void()> on_yes;
    std::function<void(const std::string&)> on_input;   // CAPTURE: the key or mouse input's name
    ULONGLONG deadline = 0;                              // CAPTURE: cancelled then
    bool pad = false;                                    // CAPTURE: a controller input, not a key (Controller buttons)
    int focus = 0;
    Rect btn[2]{};
};

static HWND g_hwnd;
static Gfx g;
static Store* S;                 // the game on screen
static Store* R;                 // A Crack in Time's: the launcher's own (updates, launcher.ini)
static Store* g_games[4];        // A Crack in Time, Into the Nexus, Tools of Destruction, Quest for Booty
static const int kGames = 4;
// The game bar's order, top to bottom (Tab and L1 / R1 follow it): Tools of Destruction first, then A Crack in Time and
// Into the Nexus (owner, 2026-12-11). g_games keeps its indices (code reads g_games[1] as Into the Nexus), and a first
// start, with no last_game in launcher.ini, still opens A Crack in Time.
// Quest for Booty (2026-12-14) goes after Tools of Destruction, in the games' release order.
static const int kBarOrder[kGames] = { 2, 3, 0, 1 };
static Screen scr;
static int focus = 0;
static float scroll = 0, scroll_to = 0;
// The list follows the focused row while the keyboard or a controller moves it; the wheel
// and the mouse scroll it freely. Until 1.3 it always followed: the wheel moved the list a
// little and the focused row pulled it back, and pointing at a half-hidden row scrolled the
// list under the pointer (owner: "the launcher itself scrolls awkwardly").
static bool follow_focus = true;
static Overlay ov;
static Progress* prog = nullptr;
static std::thread worker;
static std::function<void(const std::string&)> task_done;
static std::string task_title;
static bool editing = false;
static std::string edit_text;
static HANDLE game_proc = nullptr;
static ULONGLONG game_start = 0;
static std::string last_session;
static int hover = -1;
static ULONGLONG t0 = GetTickCount64();
static bool pad_ps = true;
[[maybe_unused]] static SDL_GameController* pad = nullptr;   // macOS (Windows: the controller thread's, below)
static int pad_kind = -1;                    // the controller on hand: its SDL_GameControllerType, -1 none
[[maybe_unused]] static bool sdl_ok = false;   // macOS
static int pad_dir = 0; static ULONGLONG pad_next = 0;
static bool s_swallow_up = false;   // a mouse button that was captured as a binding: its release is not a click

static void redraw() { InvalidateRect(g_hwnd, nullptr, FALSE); }

// How far the launcher got on its way up: data\launcher_start.txt, new each start. For a
// launcher that never shows its window (a player, 1.3), the last line says where it stopped.
static std::wstring g_trace_path;
static void trace(const std::string& what)
{
    if (g_trace_path.empty()) return;
    static std::mutex m;
    static const ULONGLONG t_start = GetTickCount64();
    std::lock_guard<std::mutex> lk(m);
#ifdef _WIN32
    FILE* f = _wfopen(g_trace_path.c_str(), L"ab");
#else
    FILE* f = fopen(narrow(g_trace_path).c_str(), "ab");
#endif
    if (!f) return;
    fprintf(f, "%7llu ms  %s\r\n", (unsigned long long)(GetTickCount64() - t_start), what.c_str());
    fclose(f);
}

static void pad_set_kind(int t)
{
    pad_kind = t;
    if (t >= 0) pad_ps = t == SDL_CONTROLLER_TYPE_PS3 || t == SDL_CONTROLLER_TYPE_PS4 || t == SDL_CONTROLLER_TYPE_PS5;
    redraw();
}
static bool focusable(const Item& i) { return i.kind != K_HEADER; }

static void set_screen(std::function<void()> build)
{
    editing = false;
    build();
    scr.build = build;
    focus = 0;
    while (focus < (int)scr.items.size() && !focusable(scr.items[focus])) focus++;
    for (int i = 0; i < (int)scr.items.size(); i++) if (scr.items[i].accent && focusable(scr.items[i])) { focus = i; break; }   // the next step
    scroll = scroll_to = 0; follow_focus = true;
    redraw();
}

static void refresh()
{
    if (!scr.build) return;
    const int f = focus;
    auto build = scr.build;   // the builder resets scr (and so scr.build): run a copy, then put it back
    build();
    scr.build = build;
    focus = std::min(f, (int)scr.items.size() - 1);
    while (focus > 0 && !focusable(scr.items[focus])) focus--;
    redraw();
}

static void message(const std::string& title, const std::string& text)
{
    ov = Overlay(); ov.type = Overlay::MESSAGE; ov.title = title; ov.text = text; ov.yes = "OK";
    redraw();
}

static void confirm(const std::string& title, const std::string& text, const std::string& yes, std::function<void()> fn)
{
    ov = Overlay(); ov.type = Overlay::CONFIRM; ov.title = title; ov.text = text; ov.yes = yes; ov.no = "Cancel"; ov.on_yes = std::move(fn);
    ov.focus = 1;   // Cancel first: nothing happens by accident
    redraw();
}

// A job off the UI thread with the progress overlay; `done` runs back on the UI thread.
// Waits for one key, mouse button or wheel turn (wndproc) and hands its name, as the
// game's bindings spell it (SDL key names, Mouse1-5, WheelUp/WheelDown), to fn. A
// controller's Circle / B, or 6 seconds, cancels: every key can be a binding.
static void capture_input(const std::string& title, const std::string& text, std::function<void(const std::string&)> fn)
{
    ov = Overlay(); ov.type = Overlay::CAPTURE; ov.title = title; ov.text = text; ov.on_input = std::move(fn);
    ov.deadline = GetTickCount64() + 6000;
    redraw();
}
// The same for a controller button or trigger (pad_event): its SDL name, by position
// ("a" is the bottom face button), as the game reads RACACIT_PAD_<BUTTON> (cellPad.c).
static void capture_pad(const std::string& title, const std::string& text, std::function<void(const std::string&)> fn)
{
    capture_input(title, text, std::move(fn));
    ov.pad = true;
}
static void capture_done(const std::string& name)
{
    if (ov.type != Overlay::CAPTURE || name.empty()) return;
    auto fn = ov.on_input;
    ov.type = Overlay::NONE; redraw();
    if (fn) fn(name);
}

// The name a binding is saved under: SDL's, except the comma key, whose name ","
// is the separator of the key list; the game reads "Comma" back (cellPad.c).
static std::string bind_name(SDL_Scancode s)
{
    if (s == SDL_SCANCODE_UNKNOWN) return std::string();
    return s == SDL_SCANCODE_COMMA ? std::string("Comma") : std::string(SDL_GetScancodeName(s));
}

// A key's SDL name from its hardware scan code (WM_KEYDOWN's lParam), the way SDL
// itself reads the keyboard on Windows: by position, so the game sees the same key.
static std::string key_name_from_scan(LPARAM l)
{
#ifdef __APPLE__
    // The Mac loop sends SDL's own scan code (a USB HID position, as above) in bits 16-25.
    const SDL_Scancode mac_sc = (SDL_Scancode)((l >> 16) & 0x3FF);
    return bind_name(mac_sc);
#endif
    const unsigned sc = (unsigned)(l >> 16) & 0xFF; const bool ext = (l >> 24) & 1;
    static const SDL_Scancode base[0x59] = {
        SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_ESCAPE, SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_3, SDL_SCANCODE_4, SDL_SCANCODE_5,
        SDL_SCANCODE_6, SDL_SCANCODE_7, SDL_SCANCODE_8, SDL_SCANCODE_9, SDL_SCANCODE_0, SDL_SCANCODE_MINUS, SDL_SCANCODE_EQUALS,
        SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_TAB, SDL_SCANCODE_Q, SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_R, SDL_SCANCODE_T,
        SDL_SCANCODE_Y, SDL_SCANCODE_U, SDL_SCANCODE_I, SDL_SCANCODE_O, SDL_SCANCODE_P, SDL_SCANCODE_LEFTBRACKET,
        SDL_SCANCODE_RIGHTBRACKET, SDL_SCANCODE_RETURN, SDL_SCANCODE_LCTRL, SDL_SCANCODE_A, SDL_SCANCODE_S, SDL_SCANCODE_D,
        SDL_SCANCODE_F, SDL_SCANCODE_G, SDL_SCANCODE_H, SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_L, SDL_SCANCODE_SEMICOLON,
        SDL_SCANCODE_APOSTROPHE, SDL_SCANCODE_GRAVE, SDL_SCANCODE_LSHIFT, SDL_SCANCODE_BACKSLASH, SDL_SCANCODE_Z, SDL_SCANCODE_X,
        SDL_SCANCODE_C, SDL_SCANCODE_V, SDL_SCANCODE_B, SDL_SCANCODE_N, SDL_SCANCODE_M, SDL_SCANCODE_COMMA, SDL_SCANCODE_PERIOD,
        SDL_SCANCODE_SLASH, SDL_SCANCODE_RSHIFT, SDL_SCANCODE_KP_MULTIPLY, SDL_SCANCODE_LALT, SDL_SCANCODE_SPACE,
        SDL_SCANCODE_CAPSLOCK, SDL_SCANCODE_F1, SDL_SCANCODE_F2, SDL_SCANCODE_F3, SDL_SCANCODE_F4, SDL_SCANCODE_F5, SDL_SCANCODE_F6,
        SDL_SCANCODE_F7, SDL_SCANCODE_F8, SDL_SCANCODE_F9, SDL_SCANCODE_F10, SDL_SCANCODE_NUMLOCKCLEAR, SDL_SCANCODE_SCROLLLOCK,
        SDL_SCANCODE_KP_7, SDL_SCANCODE_KP_8, SDL_SCANCODE_KP_9, SDL_SCANCODE_KP_MINUS, SDL_SCANCODE_KP_4, SDL_SCANCODE_KP_5,
        SDL_SCANCODE_KP_6, SDL_SCANCODE_KP_PLUS, SDL_SCANCODE_KP_1, SDL_SCANCODE_KP_2, SDL_SCANCODE_KP_3, SDL_SCANCODE_KP_0,
        SDL_SCANCODE_KP_PERIOD, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_NONUSBACKSLASH, SDL_SCANCODE_F11,
        SDL_SCANCODE_F12 };
    SDL_Scancode s = SDL_SCANCODE_UNKNOWN;
    if (ext) {
        switch (sc) {
        case 0x1C: s = SDL_SCANCODE_KP_ENTER; break;     case 0x1D: s = SDL_SCANCODE_RCTRL; break;
        case 0x35: s = SDL_SCANCODE_KP_DIVIDE; break;    case 0x38: s = SDL_SCANCODE_RALT; break;
        case 0x47: s = SDL_SCANCODE_HOME; break;         case 0x48: s = SDL_SCANCODE_UP; break;
        case 0x49: s = SDL_SCANCODE_PAGEUP; break;       case 0x4B: s = SDL_SCANCODE_LEFT; break;
        case 0x4D: s = SDL_SCANCODE_RIGHT; break;        case 0x4F: s = SDL_SCANCODE_END; break;
        case 0x50: s = SDL_SCANCODE_DOWN; break;         case 0x51: s = SDL_SCANCODE_PAGEDOWN; break;
        case 0x52: s = SDL_SCANCODE_INSERT; break;       case 0x53: s = SDL_SCANCODE_DELETE; break;
        case 0x5B: s = SDL_SCANCODE_LGUI; break;         case 0x5C: s = SDL_SCANCODE_RGUI; break;
        case 0x5D: s = SDL_SCANCODE_APPLICATION; break;
        }
    } else if (sc < 0x59) s = base[sc];
    return bind_name(s);
}

static void run_task(const std::string& title, std::function<std::string(Progress*)> fn, std::function<void(const std::string&)> done)
{
    if (prog) return;
    prog = new Progress();
    task_title = title;
    task_done = std::move(done);
    ov = Overlay(); ov.type = Overlay::PROGRESS; ov.title = title; ov.no = "Cancel";
    Progress* p = prog;
    worker = std::thread([fn, p] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        std::string r = fn(p);
        CoUninitialize();
        PostMessageW(g_hwnd, WM_APP_TASK, 0, (LPARAM) new std::string(r));
    });
    redraw();
}

static void done_or_error(const std::string& ok_title, const std::string& ok_text, const std::string& r)
{
    if (r.empty()) message(ok_title, ok_text); else message("Could not finish", r);
    refresh();
}

// ---- settings screen definitions -----------------------------------------------------------
struct Opt { const char* section; const char* key; const char* label; const char* def; std::vector<std::pair<std::string, std::string>> ch; };
static const std::vector<Opt>& opts()
{
    static const std::vector<Opt> o = {
        { "Display", "RACACIT_DISPLAY_MODE", "Display mode", "windowed", { { "windowed", "Windowed" }, { "borderless", "Borderless fullscreen" }, { "fullscreen", "Exclusive fullscreen" } } },
        { "Display", "RACACIT_WINDOW_SIZE", "Window size", "", { { "", "Default" }, { "1280x720", "1280 x 720" }, { "1600x900", "1600 x 900" }, { "1920x1080", "1920 x 1080" }, { "2560x1440", "2560 x 1440" }, { "3840x2160", "3840 x 2160" } } },
        { "Display", "RACACIT_PRESENT_MODE", "VSync", "mailbox", { { "mailbox", "Off (no tearing)" }, { "fifo", "On" }, { "immediate", "Off (allow tearing)" } } },
        { "Display", "RACACIT_ASPECT", "Aspect ratio", "keep", { { "keep", "16:9" }, { "stretch", "Stretch to window" } } },
        // Also in the in-game menu (rsx_host_ui.c R_FOV, R_CAMDIST): percent of the game's own.
        { "Display", "RACACIT_FOV", "Field of view", "100", { { "75", "75%" }, { "80", "80%" }, { "85", "85%" }, { "90", "90%" }, { "95", "95%" }, { "100", "100% (as the game has it)" },
                                                           { "105", "105%" }, { "110", "110%" }, { "115", "115%" }, { "120", "120%" }, { "125", "125%" }, { "130", "130%" },
                                                           { "135", "135%" }, { "140", "140%" }, { "145", "145%" }, { "150", "150%" } } },
        { "Display", "RACACIT_CAM_DIST", "Camera distance", "100", { { "50", "50%" }, { "60", "60%" }, { "70", "70%" }, { "80", "80%" }, { "90", "90%" }, { "100", "100% (as the game has it)" },
                                                                   { "110", "110%" }, { "120", "120%" }, { "130", "130%" }, { "140", "140%" }, { "150", "150%" }, { "160", "160%" },
                                                                   { "170", "170%" }, { "180", "180%" }, { "190", "190%" }, { "200", "200%" } } },
        { "Image", "RACACIT_RES_SCALE", "Internal resolution", "1", { { "0.5", "0.5x (480x352)" }, { "0.75", "0.75x (720x528)" }, { "1", "1x (960x704, PS3)" }, { "1.5", "1.5x (1440x1056)" }, { "2", "2x (1920x1408)" }, { "3", "3x (2880x2112)" }, { "4", "4x (3840x2816)" } } },
        { "Image", "RACACIT_UPSCALE", "Upscaling", "bilinear", { { "bilinear", "Bilinear" }, { "sharp", "Sharp (bicubic + sharpen)" }, { "nearest", "Nearest (pixelated)" } } },
        { "Image", "RACACIT_SHARPNESS", "Sharpness", "5", { { "0", "0%" }, { "1", "10%" }, { "2", "20%" }, { "3", "30%" }, { "4", "40%" }, { "5", "50%" }, { "6", "60%" }, { "7", "70%" }, { "8", "80%" }, { "9", "90%" }, { "10", "100%" } } },
        { "Image", "RACACIT_BRIGHTNESS", "Brightness", "0", { { "-5", "-5" }, { "-4", "-4" }, { "-3", "-3" }, { "-2", "-2" }, { "-1", "-1" }, { "0", "Default" }, { "1", "+1" }, { "2", "+2" }, { "3", "+3" }, { "4", "+4" }, { "5", "+5" } } },
        { "Image", "RACACIT_BLOOM", "Bloom", "on", { { "on", "On" }, { "off", "Off" } } },
        // A Crack in Time only for now (add_options): its 2x scene pass at the sample grid (rsx_draw_engine.c
        // eng_aa_grid), the PS3's edge anti-aliasing. Also in the in-game menu (rsx_host_ui.c R_MSAA).
        { "Image", "RACACIT_MSAA", "Anti-aliasing (MSAA)", "on", { { "off", "Off" }, { "on", "On (2x, as on the PS3)" } } },
        { "Image", "RACACIT_ANISO", "Anisotropic filtering", "0", { { "0", "Off" }, { "2", "2x" }, { "4", "4x" }, { "8", "8x" }, { "16", "16x" } } },
        { "Image", "RACACIT_TRILINEAR", "Trilinear filtering", "0", { { "0", "Off" }, { "1", "On" } } },
        { "Image", "RACACIT_TEX_QUALITY", "Texture quality", "high", { { "high", "High (original)" }, { "medium", "Medium" }, { "low", "Low" } } },
        { "Performance", "RACACIT_PRESENT_PACE", "Frame pacing", kPaceDefault, { { "0", "Off" }, { "1", "On (even 60 Hz, turn on if motion stutters)" } } },
        // Into the Nexus only (add_options): the game's own 30 fps mode, as on the PS3. The game
        // reads NEXUS_FPS=30 at start (rac-nexus patch_lift_nexus.py fps60); unset = 60 fps; 120 = game/stubs.cpp nexus_fps.
        { "Performance", "NEXUS_FPS", "Frame rate", "", { { "", "60 fps" }, { "30", "30 fps (as the PS3)" }, { "120", "120 fps" } } },
        // A Crack in Time only (add_options): RACACIT_FPS_CAP=30 runs the game's frame limiter at a
        // steady 30 (game/stubs.cpp racacit_frame_limit; USA disc and update 1.20). Above 60 is the
        // frame-rate unlock (120 here; another value set by hand shows as "(custom)"); Store::launch adds its vblank rate.
        { "Performance", "RACACIT_FPS_CAP", "Frame rate", "", { { "", "60 fps" }, { "30", "Steady 30 fps (for slower PCs)" }, { "120", "120 fps" } } },
        { "Performance", "RACACIT_CPU_MODE", "CPU usage", "efficient", { { "efficient", "Efficient" }, { "max", "Maximum (spin on all cores)" } } },
        // Which exe Play starts (Store::launch): RaCACiT.exe (AVX2, FMA, BMI2) or RaCACiT_compat.exe
        // (SSE4.2, for older processors). Automatic: by what this PC's processor has.
        { "Performance", "RACACIT_GAME_BUILD", "Game build", "", { { "", "Automatic" }, { "standard", "Standard (AVX2 processors)" }, { "compat", "Older processors (no AVX2)" } } },
        { "Controller", "RACACIT_SWAP_SHOULDERS", "Bumpers and triggers", "0", { { "0", "As on the PS3" }, { "1", "Swapped (triggers are L1 / R1)" } } },
        { "Controller", "RACACIT_DS_SWAP", "Fire button", "1", { { "1", "R2 / RT (R1 and R2 swapped)" }, { "0", "R1 / RB (PS3 layout)" } } },
        { "Controller", "RACACIT_DS_RUMBLE", "Rumble", "100", {} },
        { "Controller", "RACACIT_DS_TRIGGERS", "Adaptive triggers", "1", { { "1", "On" }, { "0", "Off" } } },
        { "Controller", "RACACIT_DS_TRIG_STR", "Trigger strength", "100", { { "10", "10%" }, { "20", "20%" }, { "30", "30%" }, { "40", "40%" }, { "50", "50%" },
                                                                         { "60", "60%" }, { "70", "70%" }, { "80", "80%" }, { "90", "90%" }, { "100", "100%" } } },
        { "DualSense controller", "RACACIT_DS_SPEAKER", "Controller speaker", "1", { { "1", "On" }, { "0", "Off" } } },
        { "DualSense controller", "RACACIT_DS_SPK_VOL", "Speaker volume", "49", {} },
        { "DualSense controller", "RACACIT_DS_HAPTICS", "Haptic feedback", "1", { { "1", "On" }, { "0", "Off (rumble motors)" } } },
        { "DualSense controller", "RACACIT_DS_HAPTIC_VOL", "Haptic strength", "50", {} },
        { "DualSense controller", "RACACIT_DS_LIGHT", "Light bar", "1", { { "1", "On" }, { "0", "Off" } } },
        { "DualSense controller", "RACACIT_DS_MOTION", "Motion sensors", "1", { { "1", "On" }, { "0", "Off" } } },
        { "Keyboard and mouse", "RACACIT_KBM", "Play with keyboard and mouse", "1", { { "1", "On" }, { "0", "Off" } } },
        { "Keyboard and mouse", "RACACIT_MOUSE_SENS", "Mouse sensitivity", "1", { { "0.25", "25%" }, { "0.5", "50%" }, { "0.75", "75%" }, { "1", "100%" }, { "1.25", "125%" }, { "1.5", "150%" }, { "2", "200%" }, { "3", "300%" }, { "4", "400%" } } },
        { "Keyboard and mouse", "RACACIT_MOUSE_INVERT_Y", "Invert mouse Y", "0", { { "0", "Off" }, { "1", "On" } } },
        // The disc's own translations: the game picks its language from the PS3's system
        // language, which the build answers from this (game/stubs.cpp). Unset = English.
        { "Game", "RACACIT_LANGUAGE", "Language", "", { { "", "English" }, { "fr", "Français (French)" }, { "es", "Español (Spanish)" }, { "de", "Deutsch (German)" }, { "it", "Italiano (Italian)" }, { "nl", "Nederlands (Dutch)" } } },
        { "Game", "RACACIT_SKIP_INTRO", "Logos and notices at boot", "0", { { "0", "Show (as the game)" }, { "1", "Skip" } } },
        { "Game", "RACACIT_SKIP_PRESS_START", "PRESS START screen", "0", { { "0", "Show (as the game)" }, { "1", "Skip (with logos skipped)" } } },
        { "Game", "RACACIT_AUTO_CONTINUE", "Continue at start", "0", { { "0", "Off (main menu)" }, { "1", "Load the latest save" } } },
        { "Game", "RACACIT_START_SKIPS_MOVIES", "START skips movies", "1", { { "1", "Yes" }, { "0", "No" } } },
        { "Game", "RACACIT_ALL_CUTSCENES_SKIPPABLE", "Every cutscene skippable", "1", { { "1", "Yes" }, { "0", "No (as the game)" } } },
        { "Game", "RACACIT_SPACE_FREE_LANDING", "Land anywhere in space", "1", { { "1", "Yes" }, { "0", "No (as the game)" } } },
        // The game's discount for Tools of Destruction owners: five weapons cheaper at the
        // vendor (game/stubs.cpp racacit_bonus_grant; set or cleared in each save as it loads).
        { "Game", "RACACIT_TOD_DISCOUNT", "Tools of Destruction discount", "1", { { "1", "On" }, { "0", "Off" } } },
        // The Power pack pre-order bonus: more health, the CryoMine Glove and an outfit variant.
        // Off takes the health and outfit back from a save as it loads (the glove stays).
        { "Game", "RACACIT_POWER_PACK", "Power pack (pre-order bonus)", "1", { { "1", "On" }, { "0", "Off" } } },
        // The cheat menu: a Cheats page in the game's Settings menu (F1), in the Trophies page's
        // place. No skill points or trophies while it is on, and none ever in a save a cheat was
        // used in (game/stubs.cpp). Turning it on shows a notice (add_options).
        { "Game", "RACACIT_CHEATS", "Cheat menu", "0", { { "0", "Off" }, { "1", "On" } } },
        // Into the Nexus only: the game keeps one save and shows New Game only with none, so the
        // port gives it save slots (rac-nexus cellSaveData.c NEXUS_SAVE_SLOT: slot 2-8 = a save
        // folder of its own under home 00001\save_slots\<n>). An empty slot = New Game.
        { "Game", "NEXUS_SAVE_SLOT", "Save slot", "", { { "", "Slot 1" }, { "2", "Slot 2" }, { "3", "Slot 3" }, { "4", "Slot 4" },
                                                       { "5", "Slot 5" }, { "6", "Slot 6" }, { "7", "Slot 7" }, { "8", "Slot 8" } } },
        { "Game", "RACACIT_SAVE_UI", "Save list screen", "1", { { "1", "On" }, { "0", "Off" } } },
        { "Game", "RACACIT_FPS", "FPS counter", "0", { { "0", "Off" }, { "1", "On" } } },
        { "Game", "RACACIT_DISCORD", "Discord status", "1", { { "1", "On" }, { "0", "Off" } } },
        { "Game", "RACACIT_SKIP_CLANK", "Clank levels (testing)", "0", { { "0", "Play" }, { "1", "Skip" } } },
    };
    return o;
}

static std::vector<std::pair<std::string, std::string>> percent_choices(int step, bool off_at_zero)
{
    std::vector<std::pair<std::string, std::string>> v;
    for (int p = 0; p <= 100; p += step) v.push_back({ std::to_string(p), p == 0 && off_at_zero ? "Off" : std::to_string(p) + "%" });
    return v;
}

// The languages past the ones in the option's own list, by what the game's files hold (voices and texts both):
// Into the Nexus's USA disc has a sound bank for each of these, though its box names only English, French and Spanish.
// Quest for Booty's PlayStation Store release (USA) has voices in English, French and Spanish only; the European disc
// in these too. Japanese, Korean and Chinese are left out: not all of them have voices, and none was seen in a game yet.
static void language_choices(const Opt& o, std::vector<std::pair<std::string, std::string>>* choices)
{
    auto add = [&](std::initializer_list<std::pair<const char*, const char*>> l) { for (auto& c : l) choices->push_back({ c.first, c.second }); };
    if (g_prof == &kNexusProfile && !strcmp(o.key, "RACACIT_LANGUAGE"))
        add({ { "pt", "Português (Portuguese)" }, { "ru", "Russian" }, { "pl", "Polski (Polish)" }, { "sv", "Svenska (Swedish)" },
              { "no", "Norsk (Norwegian)" }, { "da", "Dansk (Danish)" }, { "fi", "Suomi (Finnish)" } });
    if (g_prof == &kQfbProfile && !strcmp(o.key, "PS3_LANG") && S->game().title_id == "BCES00301")
        add({ { "german", "Deutsch (German)" }, { "italian", "Italiano (Italian)" }, { "dutch", "Nederlands (Dutch)" },
              { "portuguese", "Português (Portuguese)" }, { "swedish", "Svenska (Swedish)" }, { "norwegian", "Norsk (Norwegian)" },
              { "danish", "Dansk (Danish)" }, { "finnish", "Suomi (Finnish)" } });
}

static void option_value(const Opt& o, std::string* value, std::string* label, int* index, std::vector<std::pair<std::string, std::string>>* choices)
{
    *choices = o.ch;
    if (choices->empty()) *choices = percent_choices(!strcmp(o.key, "RACACIT_DS_RUMBLE") ? 10 : 5, !strcmp(o.key, "RACACIT_DS_RUMBLE"));
    language_choices(o, choices);
    *value = S->settings.get(o.key, o.def);
    *index = -1;
    for (size_t i = 0; i < choices->size(); i++) {
        const std::string& c = (*choices)[i].first;
        if (c == *value || (!c.empty() && !value->empty() && atof(c.c_str()) == atof(value->c_str()) && isdigit((unsigned char)c.back())))
            *index = (int)i;
    }
    *label = *index >= 0 ? (*choices)[*index].second : o.ch.empty() ? *value + "%" : *value + " (custom)";
    /* Save slots: say which hold a save (an empty one starts a New Game). */
    if (!strcmp(o.key, "NEXUS_SAVE_SLOT")) {
        auto has_save = [](const std::string& v) {
            std::error_code ec;
            const fs::path d = v.empty() ? S->saves() : S->hdd() / L"home" / L"00000001" / L"save_slots" / std::wstring(v.begin(), v.end()) / L"savedata";
            return fs::exists(d / L"NPUA80908_SAVE_0" / L"GAME.SAV", ec);
        };
        for (auto& c : *choices) c.second += has_save(c.first) ? "  (saved game)" : "  (empty: New Game)";
        if (*index >= 0) *label = (*choices)[*index].second;
    }
}

// The next choice from `value` in direction d: from a value between two choices
// (29 on a 5% grid), the nearest one that way.
static int step_choice(const std::vector<std::pair<std::string, std::string>>& ch, const std::string& value, int idx, int d)
{
    const int n = (int)ch.size();
    if (idx >= 0) return ((idx + d) % n + n) % n;
    const bool num = !value.empty() && (isdigit((unsigned char)value[0]) || value[0] == '-' || value[0] == '.');
    if (!num) return 0;
    const double v = atof(value.c_str());
    if (d > 0) { for (int i = 0; i < n; i++) if (!ch[i].first.empty() && atof(ch[i].first.c_str()) > v) return i; return 0; }
    for (int i = n - 1; i >= 0; i--) if (!ch[i].first.empty() && atof(ch[i].first.c_str()) < v) return i;
    return n - 1;
}

// ---- screens ------------------------------------------------------------------------------
static void home();
static void play();
static void benchmark();
static void switch_game(int k);   // the game bar
// launcher.ini is one file, but every game's Store holds its own copy of it: write through this, or a
// stale copy puts back what another one changed (check_updates, update_seen, what was offered already).
static void ini_put(const std::string& key, const std::string& value)
{
    R->ini.load();
    R->ini.put(key, value);
    R->ini.save();
    for (int k = 0; k < kGames; k++) if (g_games[k] != R) g_games[k]->ini.load();
}
static int game_slot() { for (int s = 0; s < kGames; s++) if (g_games[kBarOrder[s]] == S) return s; return 0; }   // its place in the game bar

static Item button(const std::string& label, const std::string& sub, std::function<void()> act, bool enabled = true)
{
    Item i; i.kind = K_BUTTON; i.label = label; i.sub = sub; i.act = std::move(act); i.enabled = enabled; return i;
}
static Item header(const std::string& label) { Item i; i.kind = K_HEADER; i.label = label; return i; }

// Set up: one screen. The player brings two things from their own copy of the
// game -- the disc image (.iso) and EBOOT.elf, its main program unlocked with
// RPCS3 (the launcher ships no PS3 keys) -- in either order.
static void import_screen();
static void add_elf_picked(const fs::path& p)
{
    bool known = false;
    int version = 0;
    const std::string bad = Store::check_elf(p, &known, &version);
    if (!bad.empty()) { message("EBOOT.elf", bad); return; }
    auto put = [p, version] {
        const std::string r = S->add_elf(p);
        if (!r.empty()) { message("EBOOT.elf", r); return; }
        if (version == 120 && !S->update_added()) { message("Update 1.20's EBOOT.elf", "Added. Now add the update itself (step 3)."); set_screen(import_screen); }
        else if (S->game().ok) { message("Ready to play", std::string(S->plays_update() ? "Version 1.20 is set up." : "Your game is set up.") + " Press Play."); set_screen(home); }
        else set_screen(import_screen);
    };
    if (known) put();
    else confirm("A different EBOOT.elf", "This is not the exact EBOOT.elf of a disc this build is made from (" + S->prof->disc_list() +
                 ", version " + S->prof->disc_version() + "), though its layout does not rule it out: it may be a changed copy. The game may not start with it.", "Use it anyway", put);
}

// An earlier launcher's folder (Store::migrate_from_launcher).
static void bring_over_launcher(const fs::path& old)
{
    const std::string name = u8(old.filename());
    confirm("Bring over 0.8", "From " + name + ". Copies its saves, settings, shader caches and save backups into this launcher, and plays its game from "
            "where it is. Save slots with the same name are replaced; the saves here are backed up first. " + name + " itself is not changed.",
            "Bring it over", [old] {
        std::string* sum = new std::string();
        run_task("Bringing over " + u8(old.filename()), [old, sum](Progress* pr) { return S->migrate_from_launcher(old, pr, sum); },
                 [sum](const std::string& r) { done_or_error("Done", *sum, r); delete sum; if (r.empty()) set_screen(home); });
    });
}
static void pick_old_launcher()
{
    const fs::path p = pick_folder(g_hwnd, L"Pick your 0.8 launcher's folder (it holds RaCACiT Launcher.exe and data)");
    if (p.empty()) return;
    std::error_code ec;
    if (!fs::exists(p / L"data" / L"settings.txt", ec)) {
        message("Bring over a 0.8 launcher", "No data\\settings.txt in " + u8(p) + ". Pick the folder that holds RaCACiT Launcher.exe.");
        return;
    }
    bring_over_launcher(p);
}

// After an import (an .iso, or a disc in a drive).
static void imported(const std::string& summary, const std::string& r)
{
    if (!r.empty()) message("Could not import", r);
    else if (S->game().ok) { message("Ready to play", summary + "\nPress Play."); set_screen(home); }
    else { message("Game imported", summary + "\nNow add EBOOT.elf (step 2)."); set_screen(import_screen); }
    ::g.forget_images(); refresh();
}

static void import_screen()
{
    const GameInfo gi = S->game();
    std::error_code ec;
    const bool wrong = gi.status.rfind("This is", 0) == 0 || gi.status.rfind("PS3_GAME not found", 0) == 0;
    const bool have_game = !gi.dir.empty() && fs::is_directory(gi.dir, ec) && !wrong;
    const bool have_elf = gi.ok || fs::exists(S->pending_elf(), ec);
    const bool show_update120 = S->supports_update120() &&
        (gi.title_id.empty() || gi.title_id == "BCUS98124");
    const GameProfile& P = *S->prof;
    std::string discs;
    bool store_release = false;   // Quest for Booty USA: a PlayStation Store game (a folder, no disc image)
    for (size_t k = 0; k < P.discs.size(); k++) {
        const bool store = !strncmp(P.discs[k].id, "NP", 2);
        store_release |= store;
        discs += (k ? ", or " : "") + std::string(P.discs[k].region) + (store ? " PlayStation Store " : " ") + P.discs[k].id;
    }
    if (store_release) discs += "; the USA one is preferred";
    scr = Screen(); scr.title = gi.ok ? "Your game" : "Set up"; scr.subtitle = "";
    scr.back = [] { set_screen(home); };
    if (gi.ok) scr.info.push_back({ "Ready", u8(gi.root), col::TEXT_GOOD });
    else if (wrong) scr.info.push_back({ "Problem", gi.status, col::TEXT_BAD });
    else if (gi.wrong_elf) scr.info.push_back({ "Problem", gi.status + ". " + gi.fix, col::TEXT_BAD });
    else if (have_game) scr.info.push_back({ "Game found", (gi.title.empty() ? std::string() : gi.title + " " + gi.app_ver + "\n") + u8(gi.root), col::TEXT_GOOD });
    scr.info.push_back({ "What you need", "Your own copy of " + std::string(P.name) + " (" + discs + "):\n"
                                          "1. The game: its disc image (.iso), the dumped game's folder (pick "
                                          "its USRDIR), or a disc drive with the mounted .iso. A Redump .iso is encrypted: keep its .dkey file beside it, "
                                          "with the same name, and the launcher unlocks it.\n" + std::string(store_release ?
                                          "   The USA release came out on the PlayStation Store only, never on disc: pick the game's "
                                          "folder with PARAM.SFO and USRDIR (RPCS3 installs it to dev_hdd0/game/" + std::string(P.discs[0].id) +
                                          "), or its USRDIR.\n" : "") +
                                          "2. EBOOT.elf, the game's main program unlocked with RPCS3. Already in "
                                          "USRDIR? Then it is found by itself." + (show_update120 ?
                                          "\n"
                                          "3. Optional, update 1.20 (USA disc): install its .pkg in RPCS3, pick the folder it "
                                          "makes (dev_hdd0/game/BCUS98124), and add its EBOOT.elf (its USRDIR/EBOOT.BIN "
                                          "unlocked with RPCS3) in step 2. Then Play runs 1.20." : "") });
    scr.info.push_back({ "Making EBOOT.elf", "You must provide your own legally dumped copy of " + std::string(P.full_name) +
                                             ", and the EBOOT.elf file from your dump. If your EBOOT.elf "
                                             "reads as encrypted, RPCS3 has a decryption tool available. RACiT does "
                                             "not and will not assist with acquiring the .iso dump of the game." });
    Item iso = button(have_game ? "1. Game found: import another .iso" : "1. Import the game: a .iso",
                      S->prof == &kRacitProfile ? "Unpacks it into the launcher (about 25 GB)" : "Unpacks it into the launcher", [] {
        const fs::path p = pick_open_file(g_hwnd, (L"Pick your " + widen(S->prof->name) + L" disc image").c_str(), L"Disc image (*.iso)", L"*.iso");
        if (p.empty()) return;
        std::string* sum = new std::string();
        run_task("Importing the game", [p, sum](Progress* pr) { return S->import_iso(p, pr, sum); },
                 [sum](const std::string& r) { imported(*sum, r); delete sum; });
    });
    iso.accent = !have_game;
    scr.items.push_back(iso);
    // Or a dumped game folder, played where it is (Store::game_folder_from_pick takes USRDIR,
    // PS3_GAME or the folder holding it). A decrypted EBOOT.elf already in USRDIR finishes set up.
    scr.items.push_back(button(have_game ? "   or another game folder" : "   or pick the game's folder (USRDIR)",
                               "A dumped game, played where it is; its EBOOT.elf is found by itself", [] {
        const fs::path p = pick_folder(g_hwnd, has_store_release(*S->prof) ? L"Pick your game's USRDIR folder (in PS3_GAME, or in the Store game's folder)"
                                                                        : L"Pick your game's USRDIR folder (in PS3_GAME)");
        if (p.empty()) return;
        // A disc in a drive, or an .iso Windows has mounted: read-only (EBOOT.elf cannot go beside EBOOT.BIN)
        // and gone after a restart, so it is unpacked into the launcher like an .iso.
        if (on_disc_drive(p)) {
            confirm("Import from the disc", "This folder is on a disc, or on an .iso that Windows has mounted. The game is copied into the launcher"
                    + std::string(S->prof == &kRacitProfile ? " (about 25 GB)" : "") + ", so it plays without the disc.", "Import it", [p] {
                std::string* sum = new std::string();
                run_task("Importing the game", [p, sum](Progress* pr) { return S->import_disc(p, pr, sum); },
                         [sum](const std::string& r) { imported(*sum, r); delete sum; });
            });
            return;
        }
        const std::string r = S->use_game_in_place(p);
        ::g.forget_images();   // its art (refresh_art), not the picture cached from the last disc
        std::error_code ec;
        if (r.empty() && !S->game().ok && fs::exists(S->pending_elf(), ec)) S->add_elf(S->pending_elf());
        const GameInfo g = S->game();
        if (!r.empty()) message("Game folder", r);
        else if (g.ok) { message("Ready to play", "Found your game and its EBOOT.elf. Press Play."); set_screen(home); return; }
        else if (g.wrong_elf) message("Game found", g.status + ". " + g.fix);
        else if (g.need_decrypt) message("Game found", g.status + ". Add EBOOT.elf (step 2).");
        else message("Game folder", "Found it, but: " + g.status);
        set_screen(import_screen);
    }));
    Item elf = button(gi.ok ? "2. EBOOT.elf added" : have_elf ? "2. EBOOT.elf added (waits for the game)" : "2. Add EBOOT.elf",
                      gi.ok || have_elf ? "Pick another to replace it" : "The file RPCS3 made", [] {
        const fs::path p = pick_open_file(g_hwnd, L"Pick EBOOT.elf (made by RPCS3)", L"PS3 program (*.elf)", L"*.elf;*.ELF");
        if (!p.empty()) add_elf_picked(p);
    });
    elf.accent = have_game && !gi.ok;
    scr.items.push_back(elf);
    if (have_game && !gi.ok) {
        const fs::path usrdir = gi.dir / L"USRDIR";
        scr.items.push_back(button("Show EBOOT.BIN", "Its folder, to decrypt it in RPCS3", [usrdir] { shell_open(usrdir); }));
    }
    if (show_update120) {
    // Update 1.20 (Store::import_update): the installed update's folder and its EBOOT.elf.
    const bool upd = S->update_added(), upd_elf = fs::exists(S->update_elf(), ec);
    Item u = button(upd ? (S->update_ready() ? "3. Update 1.20 added" : "3. Update 1.20 added (add its EBOOT.elf in step 2)")
                        : upd_elf ? "3. Add update 1.20 (its EBOOT.elf is in)" : "3. Optional: add update 1.20",
                    "The installed update's folder (RPCS3: dev_hdd0/game/BCUS98124)", [] {
        const fs::path p = pick_folder(g_hwnd, L"Pick the installed update's folder (it holds PARAM.SFO and USRDIR)");
        if (p.empty()) return;
        std::string* sum = new std::string();
        run_task("Adding update 1.20", [p, sum](Progress* pr) { return S->import_update(p, pr, sum); },
                 [sum](const std::string& r) { done_or_error("Update 1.20", *sum, r); delete sum; set_screen(import_screen); refresh(); });
    });
    scr.items.push_back(u);
    if (upd && !S->update_ready()) {
        const fs::path usrdir = S->update_dir() / L"USRDIR";
        scr.items.push_back(button("Show the update's EBOOT.BIN", "Its folder, to decrypt it in RPCS3", [usrdir] { shell_open(usrdir); }));
    }
    if (S->update_ready()) {
        const bool on = S->ini.get("play_version", "1.20") != "1.00";
        scr.items.push_back(button(on ? "Play version: 1.20 (update)" : "Play version: 1.00 (disc)", "Switch",
                                   [on] { ini_put("play_version", on ? "1.00" : "1.20"); set_screen(import_screen); }));
    }
    }
    if (gi.ok) { Item pl = button("Play", "", [] { set_screen(home); play(); }); pl.accent = true; scr.items.push_back(pl); }
    // The way most players arrive: from their 0.8 launcher, its saves, settings and game in one step.
    // (A Crack in Time only: no earlier launcher ever held another game.)
    if (S->prof == &kRacitProfile) {
    scr.items.push_back(header("Other ways"));
    // The label stays "0.8" whatever the folder is called; another copy of this version is no source.
    fs::path old;
    for (const auto& o : S->find_old_launchers())
        if (u8(o.filename()).find(kLauncherVersion) == std::string::npos) { old = o; break; }
    if (!old.empty()) {
        scr.items.push_back(button("Bring over 0.8", "From " + u8(old.filename()) + ": saves, settings, game and shader caches",
                                   [old] { bring_over_launcher(old); }));
    } else {
        scr.items.push_back(button("Bring over a 0.8 launcher", "Your saves, settings, game and shader caches: pick its folder", [] { pick_old_launcher(); }));
    }
    }
    scr.items.push_back(button("Back", "", [] { set_screen(home); }));
}

// The DualSense Plus mod (mods\dualsense_plus, mod.json settings RACACIT_DUALSENSE_PLUS=1): the
// DualSense extras. Off, every controller is a plain pad, and the DualSense-only options are
// hidden (Rumble stays: every controller's).
static const char* const k_ds_plus_mod = "dualsense_plus";
static bool ds_plus_on()
{
    const auto en = S->enabled_mods();
    for (auto& m : S->mods())
        if (m.problem.empty() && std::find(en.begin(), en.end(), m.id) != en.end())
            for (auto& kv : m.settings)
                if (lower(kv.first) == "racacit_dualsense_plus" && kv.second == "1") return true;
    return S->settings.get("RACACIT_DUALSENSE_PLUS") == "1";
}
static bool ds_plus_only(const char* key) { return !strncmp(key, "RACACIT_DS_", 11) && strcmp(key, "RACACIT_DS_RUMBLE"); }
static Item ds_plus_item()
{
    bool have = false;
    for (auto& m : S->mods()) if (m.id == k_ds_plus_mod && m.problem.empty()) have = true;
    const bool on = ds_plus_on();
    Item it; it.kind = K_OPTION; it.label = "DualSense Plus";
    it.sub = on ? (S->prof == &kTodProfile ? "On (PS5 DualSense: haptics, adaptive triggers, light bar, motion, fire on R2)"
                                           : "On (PS5 DualSense: speaker, haptics, adaptive triggers, light bar, motion, fire on R2)")
         : have ? "Off (every controller plays as a plain pad)" : "Not installed (mods\\dualsense_plus)";
    auto flip = [have, on](int) { if (have) { S->set_mod_enabled(k_ds_plus_mod, !on); refresh(); } };
    it.change = flip;
    it.act = [flip] { flip(+1); };
    return it;
}

/* Game build set to Older processors by hand on a PC whose processor has AVX2: Play starts the
 * slower exe (Store::launch reads the setting the same way). A Crack in Time and Into the Nexus;
 * the other two pick by the processor alone. */
static bool compat_on_avx2()
{
    return (S->prof == &kRacitProfile || S->prof == &kNexusProfile) && lower(trim(S->settings.get("RACACIT_GAME_BUILD"))) == "compat" && cpu_has_avx2();
}

static int s_bind_tab = 0;   // Key bindings: 0 by button, 1 by key
static void bindings_screen();
static void pad_bindings_screen();
/* Quest for Booty's options: the ones its in-game menu has (rac-qfb src/ui/racit/rsx_host_ui.c, the same RACACIT_*
 * names in data\settings.txt, which the game reads at start), with its own defaults and the D3D12 engine's choices:
 * VSync on, MSAA off, anisotropic 16x, the speaker at 30% and haptics at 100% as tuned for its weapons, and an internal
 * resolution of 1280 x 720 at 1x. */
static const std::vector<Opt>& qfb_opts()
{
    static const std::vector<Opt> o = {
        { "Display", "RACACIT_DISPLAY_MODE", "Display mode", "windowed", { { "windowed", "Windowed" }, { "borderless", "Borderless fullscreen" }, { "fullscreen", "Exclusive fullscreen" } } },
        { "Display", "RACACIT_WINDOW_SIZE", "Window size", "", { { "", "Default" }, { "1280x720", "1280 x 720" }, { "1600x900", "1600 x 900" }, { "1920x1080", "1920 x 1080" }, { "2560x1440", "2560 x 1440" }, { "3840x2160", "3840 x 2160" } } },
        { "Display", "RACACIT_PRESENT_MODE", "VSync", "fifo", { { "fifo", "On" }, { "immediate", "Off" } } },
        { "Display", "RACACIT_FPS_CAP", "Frame rate", "", { { "", "60 fps" }, { "120", "120 fps" } } },
        { "Display", "RACACIT_ASPECT", "Aspect ratio", "keep", { { "keep", "16:9" }, { "stretch", "Stretch to window" } } },
        { "Display", "RACACIT_CROP_BARS", "Crop black bars", "0", { { "0", "Off" }, { "1", "On" } } },
        { "Display", "RACACIT_FOV", "Field of view", "100", { { "75", "75%" }, { "80", "80%" }, { "85", "85%" }, { "90", "90%" }, { "95", "95%" }, { "100", "100% (as the game has it)" },
                                                             { "105", "105%" }, { "110", "110%" }, { "115", "115%" }, { "120", "120%" }, { "125", "125%" }, { "130", "130%" }, { "135", "135%" }, { "140", "140%" }, { "145", "145%" }, { "150", "150%" } } },
        { "Image", "RACACIT_RES_SCALE", "Internal resolution", "1", { { "0.5", "0.5x (640x360)" }, { "0.75", "0.75x (960x540)" }, { "1", "1x (1280x720, PS3)" }, { "1.5", "1.5x (1920x1080)" },
                                                                    { "2", "2x (2560x1440)" }, { "3", "3x (3840x2160)" }, { "4", "4x (5120x2880)" } } },
        { "Image", "RACACIT_UPSCALE", "Upscaling", "bilinear", { { "bilinear", "Bilinear" }, { "sharp", "Sharp (bicubic + sharpen)" }, { "nearest", "Nearest (pixelated)" } } },
        { "Image", "RACACIT_SHARPNESS", "Sharpness", "5", { { "0", "0%" }, { "1", "10%" }, { "2", "20%" }, { "3", "30%" }, { "4", "40%" }, { "5", "50%" }, { "6", "60%" }, { "7", "70%" }, { "8", "80%" }, { "9", "90%" }, { "10", "100%" } } },
        { "Image", "RACACIT_BRIGHTNESS", "Brightness", "0", { { "-5", "-5" }, { "-4", "-4" }, { "-3", "-3" }, { "-2", "-2" }, { "-1", "-1" }, { "0", "Default" }, { "1", "+1" }, { "2", "+2" }, { "3", "+3" }, { "4", "+4" }, { "5", "+5" } } },
        { "Image", "RACACIT_SHADOW_RES", "Shadow resolution", "2", { { "1", "Original (PS3)" }, { "2", "High (2x)" }, { "4", "Very high (4x)" } } },
        { "Image", "RACACIT_BLOOM_RES", "Bloom resolution", "2", { { "1", "Original (PS3)" }, { "2", "High (2x)" }, { "4", "Very high (4x)" } } },
        { "Image", "RACACIT_MSAA", "Anti-aliasing", "off", { { "off", "Off" }, { "fxaa", "FXAA" }, { "2", "MSAA 2x" }, { "4", "MSAA 4x" }, { "8", "MSAA 8x" } } },
        { "Image", "RACACIT_ANISO", "Anisotropic filtering", "16", { { "0", "Off" }, { "2", "2x" }, { "4", "4x" }, { "8", "8x" }, { "16", "16x" } } },
        { "Image", "RACACIT_TRILINEAR", "Trilinear filtering", "0", { { "0", "Off" }, { "1", "On" } } },
        { "Image", "RACACIT_TEX_SHARP", "Texture sharpness", "0", { { "0", "Default" }, { "1", "Sharper" }, { "2", "Sharpest" } } },
        { "Controller", "RACACIT_DS_SWAP", "Fire button", "1", { { "1", "R2 / RT (R1 and R2 swapped)" }, { "0", "R1 / RB (PS3 layout)" } } },
        { "Controller", "RACACIT_DS_RUMBLE", "Rumble", "100", {} },
        { "Controller", "RACACIT_DS_TRIGGERS", "Adaptive triggers", "1", { { "1", "On" }, { "0", "Off" } } },
        { "Controller", "RACACIT_DS_TRIG_STR", "Trigger strength", "100", { { "10", "10%" }, { "20", "20%" }, { "30", "30%" }, { "40", "40%" }, { "50", "50%" },
                                                                         { "60", "60%" }, { "70", "70%" }, { "80", "80%" }, { "90", "90%" }, { "100", "100%" } } },
        { "DualSense controller", "RACACIT_DS_SPEAKER", "Controller speaker", "1", { { "1", "On (weapon sounds)" }, { "0", "Off" } } },
        { "DualSense controller", "RACACIT_DS_SPK_VOL", "Speaker volume", "30", {} },
        { "DualSense controller", "RACACIT_DS_HAPTICS", "Haptic feedback", "1", { { "1", "On" }, { "0", "Off (rumble motors)" } } },
        { "DualSense controller", "RACACIT_DS_HAPTIC_VOL", "Haptic strength", "100", {} },
        { "DualSense controller", "RACACIT_DS_LIGHT", "Light bar", "1", { { "1", "On" }, { "0", "Off" } } },
        { "DualSense controller", "RACACIT_DS_MOTION", "Motion sensors", "1", { { "1", "On" }, { "0", "Off" } } },
        // The console language the game is told (rac-qfb cellSysutil.c PS3_LANG). Every release has these three; the
        // European disc's others are added in language_choices.
        { "Game", "PS3_LANG", "Language", "", { { "", "English" }, { "french", "Français (French)" }, { "spanish", "Español (Spanish)" } } },
        { "Game", "RACACIT_FPS", "FPS counter", "0", { { "0", "Off" }, { "1", "On" } } },
        { "Game", "RACACIT_DISCORD", "Discord status", "1", { { "1", "On" }, { "0", "Off" } } },
    };
    return o;
}
static void add_options(const std::vector<std::string>& sections)
{
    std::string section;
    const bool plus = ds_plus_on();
    for (const Opt& o : g_prof == &kQfbProfile ? qfb_opts() : opts()) {
        if (!sections.empty() && std::find(sections.begin(), sections.end(), std::string(o.section)) == sections.end()) continue;
        if (!plus && ds_plus_only(o.key)) continue;
        if (!strncmp(o.key, "NEXUS_", 6) && g_prof != &kNexusProfile) continue;   /* Into the Nexus's own */
        if (!strcmp(o.key, "RACACIT_GAME_UPDATE") && g_prof != &kRacitProfile) continue;   /* A Crack in Time's own */
        if (!strcmp(o.key, "RACACIT_FPS_CAP") && g_prof != &kRacitProfile && g_prof != &kQfbProfile) continue;   /* Into the Nexus has NEXUS_FPS */
        if (!strcmp(o.key, "RACACIT_MSAA") && g_prof != &kRacitProfile && g_prof != &kQfbProfile) continue;   /* not in Into the Nexus yet */
        if ((!strcmp(o.key, "RACACIT_FOV") || !strcmp(o.key, "RACACIT_CAM_DIST")) && g_prof != &kRacitProfile && g_prof != &kQfbProfile) continue;   /* only those two games have the camera hooks (Quest for Booty's list has no camera distance) */
        if (section != o.section) {
            section = o.section; scr.items.push_back(header(section));
            if (section == "Controller") scr.items.push_back(ds_plus_item());
        }
        std::string value, label; int idx; std::vector<std::pair<std::string, std::string>> ch;
        option_value(o, &value, &label, &idx, &ch);
        Item it; it.kind = K_OPTION; it.label = o.label; it.sub = label;
        /* Older processors chosen by hand on a PC that has AVX2: slower, and it stays visible
         * (players picked it hoping for more frames; the notice when it is chosen is easy to miss). */
        if (!strcmp(o.key, "RACACIT_GAME_BUILD") && compat_on_avx2())
            it.sub = "Older processors -- slower on this PC";   /* the row fits about 40 characters */
        const Opt* op = &o;
        auto step = [op](int d) {
            std::string value, label; int idx; std::vector<std::pair<std::string, std::string>> ch;
            option_value(*op, &value, &label, &idx, &ch);
            idx = step_choice(ch, value, idx, d);
            if (ch[idx].first.empty()) S->settings.remove(op->key); else S->settings.put(op->key, ch[idx].first);
            S->settings.save();
            refresh();
            if (!strcmp(op->key, "RACACIT_GAME_BUILD") && ch[idx].first == "standard" && !cpu_has_avx2())
                message("Standard build",
                        "This PC's processor has no AVX2, which the standard build needs: it will not start. "
                        "Automatic or Older processors picks the build made for it.");
            if (!strcmp(op->key, "RACACIT_GAME_BUILD") && ch[idx].first == "compat" && cpu_has_avx2())
                message("Older-processor build: slower on this PC",
                        "This PC's processor has AVX2, so the standard build runs here, and it is faster: the "
                        "older-processor build gave about 15% fewer frames in our tests.\n\n"
                        "It does not help a low frame rate. It only exists so processors without AVX2 (before "
                        "Intel 2013 / AMD Ryzen) can start the game at all. Automatic picks the right build.");
            if ((!strcmp(op->key, "RACACIT_FPS_CAP") || !strcmp(op->key, "NEXUS_FPS")) && ch[idx].first == "120")
                message("120 fps",
                        std::string("Up to 120 frames a second, for a display of 120 Hz or more. On a 60 Hz display VSync holds the game "
                        "at 60.\n\nIt needs about twice the processor and graphics power of 60 fps. Where the PC cannot "
                        "keep 120, the frame rate drops but the game keeps its speed.")
                        + std::string(g_prof == &kRacitProfile ? "\n\nIf it stays between 60 and 100, turn Frame pacing off: "
                                                                 "it is made for 60." : ""));
            if (!strcmp(op->key, "RACACIT_FPS_CAP") && ch[idx].first == "30") {
                message("Steady 30 fps",
                        std::string("The game holds an even 30 frames a second: every frame stays on screen for two refreshes of "
                        "a 60 Hz display. For PCs that cannot keep 60, where the frame rate swings between 25 and 50 and "
                        "feels uneven. Game speed stays right."));
            }
            if (!strcmp(op->key, "RACACIT_CHEATS") && ch[idx].first == "1")
                message("Cheat menu on",
                        "The game's Settings menu (F1) now has a Cheats page where the Trophies page was: bolts, "
                        "weapon levels, god mode and teleporting to any planet or boss fight.\n\n"
                        "Skill points and trophies are disabled while the cheat menu is on. A save you use a cheat in "
                        "never earns them again, even with the cheat menu off; a copy of that save from before still can.");
        };
        it.change = step;
        it.act = [step] { step(+1); };
        scr.items.push_back(it);
        if (!strcmp(o.key, "RACACIT_SWAP_SHOULDERS"))
            scr.items.push_back(button("Controller buttons", "Which controller button does what", [] { set_screen(pad_bindings_screen); }));
        if (!strcmp(o.key, "RACACIT_MOUSE_INVERT_Y"))
            scr.items.push_back(button("Key bindings", "Every button on keys and mouse buttons", [] { s_bind_tab = 0; set_screen(bindings_screen); }));
    }
}

// ---- key bindings -----------------------------------------------------------------------------
// The game's keyboard and mouse bindings (cellPad.c k_kb, the same names and defaults):
// RACACIT_BIND_<BUTTON>=<keys> in settings.txt, up to 4 keys a button, "none" for none.
// A key on several buttons presses them all.
// The quick select keys act only while the ring is open (TRIANGLE held), and a key on one of
// them presses nothing else then: 1-4 stay the d-pad the rest of the time.
struct Bind { const char* name; const char* group; const char* label; const char* def; };
static const Bind k_binds[] = {
    { "CROSS", "Buttons", "Cross (A): jump", "Space,Return" },
    { "CIRCLE", "Buttons", "Circle (B)", "E,Backspace" },
    { "SQUARE", "Buttons", "Square (X): melee", "F" },
    { "TRIANGLE", "Buttons", "Triangle (Y): quick select", "Q" },
    { "L1", "Buttons", "L1 (LB)", "Left Ctrl" },
    { "R1", "Buttons", "R1 (RB): fire", "Mouse1" },
    { "L2", "Buttons", "L2 (LT): strafe", "Mouse3" },
    { "R2", "Buttons", "R2 (RT)", "Left Shift" },
    { "L3", "Buttons", "L3 (left stick click)", "V" },
    { "R3", "Buttons", "R3 (right stick click)", "Mouse2,B" },
    { "START", "Buttons", "Start: pause", "Escape,P" },
    { "SELECT", "Buttons", "Select (Back): map", "Tab,M" },
    { "UP", "D-pad", "D-pad up", "Up,1" },
    { "DOWN", "D-pad", "D-pad down", "Down,3" },
    { "LEFT", "D-pad", "D-pad left", "Left,4" },
    { "RIGHT", "D-pad", "D-pad right", "Right,2" },
    { "LS_UP", "Move (left stick)", "Forward", "W" },
    { "LS_DOWN", "Move (left stick)", "Back", "S" },
    { "LS_LEFT", "Move (left stick)", "Left", "A" },
    { "LS_RIGHT", "Move (left stick)", "Right", "D" },
    { "WALK", "Move (left stick)", "Walk (hold: half speed)", "Left Alt" },
    { "RS_UP", "Camera keys (right stick; the mouse turns it too)", "Camera up", "I" },
    { "RS_DOWN", "Camera keys (right stick; the mouse turns it too)", "Camera down", "K" },
    { "RS_LEFT", "Camera keys (right stick; the mouse turns it too)", "Camera left", "J" },
    { "RS_RIGHT", "Camera keys (right stick; the mouse turns it too)", "Camera right", "L" },
    { "QS_1", "Quick select keys (only while the ring is open)", "Slot 1 (top)", "1" },
    { "QS_2", "Quick select keys (only while the ring is open)", "Slot 2 (then clockwise)", "2" },
    { "QS_3", "Quick select keys (only while the ring is open)", "Slot 3", "3" },
    { "QS_4", "Quick select keys (only while the ring is open)", "Slot 4", "4" },
    { "QS_5", "Quick select keys (only while the ring is open)", "Slot 5", "5" },
    { "QS_6", "Quick select keys (only while the ring is open)", "Slot 6", "6" },
    { "QS_7", "Quick select keys (only while the ring is open)", "Slot 7", "7" },
    { "QS_8", "Quick select keys (only while the ring is open)", "Slot 8", "8" },
    { "QS_PREV", "Quick select keys (only while the ring is open)", "Previous slot", "Z" },
    { "QS_NEXT", "Quick select keys (only while the ring is open)", "Next slot", "X" },
    { "QS_PREV_RING", "Quick select keys (only while the ring is open)", "Previous ring (L1)", "R" },
    { "QS_NEXT_RING", "Quick select keys (only while the ring is open)", "Next ring (R1)", "T" },
};
static const int k_max_keys = 4;

static std::vector<std::string> split_keys(const std::string& v)
{
    std::vector<std::string> out; size_t a = 0;
    for (;;) {
        // Settings saved before "Comma" have the comma key as itself: a "," that
        // starts an entry and is followed by another "," or the end.
        const bool old_comma = a < v.size() && v[a] == ',' && (a + 1 == v.size() || v[a + 1] == ',');
        const size_t c = v.find(',', old_comma ? a + 1 : a);
        std::string t = trim(v.substr(a, c == std::string::npos ? std::string::npos : c - a));
        if (t == ",") t = "Comma";
        if (!t.empty() && lower(t) != "none") out.push_back(t);
        if (c == std::string::npos) break;
        a = c + 1;
    }
    return out;
}
static std::string join_keys(const std::vector<std::string>& k)
{
    std::string s; for (auto& x : k) s += (s.empty() ? "" : ",") + x; return s;
}
static std::vector<std::string> bind_keys(const Bind& b)
{
    const std::string v = S->settings.get(std::string("RACACIT_BIND_") + b.name);
    return split_keys(v.empty() ? b.def : v);   // the game: empty = the default
}
static void set_bind_keys(const Bind& b, const std::vector<std::string>& k)
{
    const std::string key = std::string("RACACIT_BIND_") + b.name, v = join_keys(k);
    if (lower(v) == lower(b.def)) S->settings.remove(key);
    else S->settings.put(key, v.empty() ? "none" : v);
    S->settings.save();
}
static bool same_input(const std::string& a, const std::string& b) { return lower(a) == lower(b); }
static std::string input_label(const std::string& k)
{
    static const std::pair<const char*, const char*> m[] = { { "mouse1", "Left click" }, { "mouse2", "Middle click" },
        { "mouse3", "Right click" }, { "mouse4", "Mouse back" }, { "mouse5", "Mouse forward" }, { "wheelup", "Wheel up" },
        { "wheeldown", "Wheel down" }, { "comma", "," } };
    for (auto& e : m) if (lower(k) == e.first) return e.second;
    return k;
}
static std::string keys_label(const std::vector<std::string>& k)
{
    std::string s; for (auto& x : k) s += (s.empty() ? "" : ", ") + input_label(x);
    return s.empty() ? "Nothing" : s;
}

static void settings_screen();
static void bindings_screen();
static void key_detail(const std::string& key)
{
    scr = Screen(); scr.title = input_label(key); scr.subtitle = "Key bindings: by key";
    scr.back = [] { set_screen(bindings_screen); };
    scr.info.push_back({ "This key presses", "Every button turned on here, all at once. A button holds up to "
                                             + std::to_string(k_max_keys) + " keys. Changes apply the next time the game starts." });
    std::string group;
    for (const Bind& b : k_binds) {
        if (group != b.group) { group = b.group; scr.items.push_back(header(group)); }
        const auto keys = bind_keys(b);
        const bool on = std::any_of(keys.begin(), keys.end(), [&](const std::string& x) { return same_input(x, key); });
        Item it; it.kind = K_OPTION; it.label = b.label; it.sub = on ? "On" : "Off";
        const Bind* bp = &b;
        auto flip = [bp, key](int) {
            auto k = bind_keys(*bp);
            auto at = std::find_if(k.begin(), k.end(), [&](const std::string& x) { return same_input(x, key); });
            if (at != k.end()) k.erase(at);
            else if ((int)k.size() >= k_max_keys) { message("Full", std::string(bp->label) + " already has " + std::to_string(k_max_keys) +
                                                             " keys (" + keys_label(k) + "). Take one off first."); return; }
            else k.push_back(key);
            set_bind_keys(*bp, k); refresh();
        };
        it.change = flip; it.act = [flip] { flip(+1); };
        scr.items.push_back(it);
    }
    scr.items.push_back(header("This key"));
    scr.items.push_back(button("Take it off every button", "", [key] {
        for (const Bind& b : k_binds) {
            auto k = bind_keys(b);
            const auto n = k.size();
            k.erase(std::remove_if(k.begin(), k.end(), [&](const std::string& x) { return same_input(x, key); }), k.end());
            if (k.size() != n) set_bind_keys(b, k);
        }
        set_screen(bindings_screen);
    }));
    scr.items.push_back(button("Back", "", [] { set_screen(bindings_screen); }));
}

static void bindings_screen()
{
    scr = Screen(); scr.title = "Key bindings"; scr.subtitle = s_bind_tab ? "By key" : "By button";
    scr.back = [] { set_screen(settings_screen); };
    if (!s_bind_tab)
        scr.info.push_back({ "Rebinding", "Pick a button, then press the key or mouse button (or turn the wheel) "
                                          "for it; it replaces that button's keys. To put one key on several "
                                          "buttons, or more keys on one, use By key." });
    else
        scr.info.push_back({ "By key", "Each key and what it presses. Pick one to change its buttons, or add a "
                                       "key: one key can press several buttons at once (say H for D-pad right "
                                       "and R2)." });
    scr.info.push_back({ "When", "Changes apply the next time the game starts. Moving the mouse turns the camera "
                                 "(speed and invert in Settings). Keyboard and mouse work alongside a controller." });
    Item view; view.kind = K_OPTION; view.label = "View"; view.sub = s_bind_tab ? "By key" : "By button";
    view.change = [](int) { s_bind_tab ^= 1; set_screen(bindings_screen); };
    view.act = [] { s_bind_tab ^= 1; set_screen(bindings_screen); };
    scr.items.push_back(view);
    if (!s_bind_tab) {
        std::string group;
        for (const Bind& b : k_binds) {
            if (group != b.group) { group = b.group; scr.items.push_back(header(group)); }
            const Bind* bp = &b;
            scr.items.push_back(button(b.label, keys_label(bind_keys(b)), [bp] {
                capture_input(bp->label, "Press the key or mouse button for " + std::string(bp->label) + " (now: " +
                              keys_label(bind_keys(*bp)) + ").", [bp](const std::string& k) { set_bind_keys(*bp, { k }); refresh(); });
            }));
        }
    } else {
        scr.items.push_back(button("Add a key", "Press it, then pick its buttons", [] {
            capture_input("Add a key", "Press the key or mouse button to set up.", [](const std::string& k) {
                const std::string key = k;
                set_screen([key] { key_detail(key); });
            });
        }));
        scr.items.push_back(header("Keys in use"));
        std::vector<std::string> keys;   // in the order the buttons list them
        for (const Bind& b : k_binds)
            for (auto& k : bind_keys(b))
                if (std::none_of(keys.begin(), keys.end(), [&](const std::string& x) { return same_input(x, k); })) keys.push_back(k);
        for (const std::string& k : keys) {
            std::string what;
            for (const Bind& b : k_binds) {
                const auto bk = bind_keys(b);
                if (std::any_of(bk.begin(), bk.end(), [&](const std::string& x) { return same_input(x, k); }))
                    what += (what.empty() ? "" : ", ") + std::string(b.label);
            }
            scr.items.push_back(button(input_label(k), what, [k] { set_screen([k] { key_detail(k); }); }));
        }
    }
    scr.items.push_back(header(""));
    scr.items.push_back(button("Reset all to the defaults", "", [] {
        confirm("Reset the key bindings?", "Every button goes back to its default keys.", "Reset", [] {
            for (const Bind& b : k_binds) S->settings.remove(std::string("RACACIT_BIND_") + b.name);
            S->settings.save(); refresh();
        });
    }));
    scr.items.push_back(button("Back", "", [] { set_screen(settings_screen); }));
}

// ---- controller buttons ---------------------------------------------------------------------------
// The game's buttons on the controller (cellPad.c k_pb, the same names and defaults):
// RACACIT_PAD_<BUTTON>=<inputs> in settings.txt, SDL's names by position ("a" is the bottom
// face button on every controller), several separated by commas, "none" for none.
struct PadBind { const char* name; const char* label; const char* def; };
static const PadBind k_pad_binds[] = {
    { "CROSS", "Cross: jump", "a" }, { "CIRCLE", "Circle", "b" }, { "SQUARE", "Square: melee", "x" },
    { "TRIANGLE", "Triangle: quick select", "y" }, { "L1", "L1", "leftshoulder" }, { "R1", "R1: fire", "rightshoulder" },
    { "L2", "L2: strafe", "lefttrigger" }, { "R2", "R2", "righttrigger" }, { "L3", "L3 (left stick click)", "leftstick" },
    { "R3", "R3 (right stick click)", "rightstick" }, { "START", "Start: pause", "start" }, { "SELECT", "Select: map", "back" },
    { "UP", "D-pad up", "dpup" }, { "DOWN", "D-pad down", "dpdown" }, { "LEFT", "D-pad left", "dpleft" }, { "RIGHT", "D-pad right", "dpright" },
};
// The controller on hand: 0 PlayStation (or none), 1 Xbox and the like, 2 Nintendo Switch.
static int pad_family()
{
    if (pad_kind < 0) return 0;
    const SDL_GameControllerType t = (SDL_GameControllerType)pad_kind;
    if (t == SDL_CONTROLLER_TYPE_PS3 || t == SDL_CONTROLLER_TYPE_PS4 || t == SDL_CONTROLLER_TYPE_PS5) return 0;
    if (t == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO || t == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT ||
        t == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT || t == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR) return 2;
    return 1;
}
// An input's name on the controller on hand.
static std::string pad_input_label(const std::string& in)
{
    static const struct { const char* name; const char* ps; const char* xbox; const char* sw; } m[] = {
        { "a", "Cross", "A", "B" }, { "b", "Circle", "B", "A" }, { "x", "Square", "X", "Y" }, { "y", "Triangle", "Y", "X" },
        { "back", "Select", "View", "-" }, { "start", "Start", "Menu", "+" }, { "guide", "PS button", "Xbox button", "Home" },
        { "leftshoulder", "L1", "LB", "L" }, { "rightshoulder", "R1", "RB", "R" },
        { "lefttrigger", "L2", "LT", "ZL" }, { "righttrigger", "R2", "RT", "ZR" },
        { "leftstick", "L3", "Left stick click", "Left stick click" }, { "rightstick", "R3", "Right stick click", "Right stick click" },
        { "dpup", "D-pad up", "D-pad up", "D-pad up" }, { "dpdown", "D-pad down", "D-pad down", "D-pad down" },
        { "dpleft", "D-pad left", "D-pad left", "D-pad left" }, { "dpright", "D-pad right", "D-pad right", "D-pad right" },
        { "misc1", "Mute", "Share", "Capture" }, { "touchpad", "Touchpad", "Touchpad", "Touchpad" },
        { "paddle1", "Paddle 1", "P1", "Paddle 1" }, { "paddle2", "Paddle 2", "P2", "Paddle 2" },
        { "paddle3", "Paddle 3", "P3", "Paddle 3" }, { "paddle4", "Paddle 4", "P4", "Paddle 4" },
    };
    const int f = pad_family();
    for (auto& e : m) if (lower(in) == e.name) return f == 2 ? e.sw : f == 1 ? e.xbox : e.ps;
    return in;
}
static std::vector<std::string> pad_bind_inputs(const PadBind& b)
{
    const std::string v = S->settings.get(std::string("RACACIT_PAD_") + b.name);
    return split_keys(v.empty() ? b.def : v);   // the game: empty = the default
}
static void set_pad_bind(const PadBind& b, const std::vector<std::string>& k)
{
    const std::string key = std::string("RACACIT_PAD_") + b.name, v = join_keys(k);
    if (lower(v) == lower(b.def)) S->settings.remove(key);
    else S->settings.put(key, v.empty() ? "none" : v);
    S->settings.save();
}
static std::string pad_inputs_label(const std::vector<std::string>& k)
{
    std::string s; for (auto& x : k) s += (s.empty() ? "" : ", ") + pad_input_label(x);
    return s.empty() ? "Nothing" : s;
}
static void pad_bindings_screen()
{
    scr = Screen(); scr.title = "Controller buttons"; scr.subtitle = pad_kind >= 0 ? (pad_family() == 2 ? "Nintendo Switch controller" :
                                                                         pad_family() == 1 ? "Xbox-style controller" : "PlayStation controller")
                                                                     : "No controller connected";
    scr.back = [] { set_screen(settings_screen); };
    scr.info.push_back({ "Remapping", "Pick one of the game's buttons, then press the controller button (or pull the trigger) "
                                      "that should do it. It replaces what was there, and if that controller button did something else, "
                                      "it moves here. Escape cancels." });
    scr.info.push_back({ "When", "Changes apply the next time the game starts. Bumpers and triggers and Fire button "
                                 "(Settings) still apply on top, and the button prompts in the game name what you set here." });
    for (const PadBind& b : k_pad_binds) {
        const PadBind* bp = &b;
        scr.items.push_back(button(b.label, pad_inputs_label(pad_bind_inputs(b)), [bp] {
            if (pad_kind < 0) { message("No controller", "Connect a controller first, then pick the button again."); return; }
            capture_pad(bp->label, "Press the controller button for " + std::string(bp->label) + " (now: " +
                        pad_inputs_label(pad_bind_inputs(*bp)) + ").", [bp](const std::string& k) {
                for (const PadBind& o : k_pad_binds) {   // one game button for each input: take it off the others
                    if (&o == bp) continue;
                    auto in = pad_bind_inputs(o);
                    const auto n = in.size();
                    in.erase(std::remove_if(in.begin(), in.end(), [&](const std::string& x) { return lower(x) == lower(k); }), in.end());
                    if (in.size() != n) set_pad_bind(o, in);
                }
                set_pad_bind(*bp, { k }); refresh();
            });
        }));
    }
    scr.items.push_back(header(""));
    scr.items.push_back(button("Reset all to the defaults", "", [] {
        confirm("Reset the controller buttons?", "Every button goes back to the PS3 layout.", "Reset", [] {
            for (const PadBind& b : k_pad_binds) S->settings.remove(std::string("RACACIT_PAD_") + b.name);
            S->settings.save(); refresh();
        });
    }));
    scr.items.push_back(button("Back", "", [] { set_screen(settings_screen); }));
}

// ---- Tools of Destruction: its own settings file, data\tod.ini ----------------------------------
// The rows of its F1 page and of its own Options page (rac-tod src/ui/tod_overlay.cpp init_rows,
// src/ui/tod_settings_menu.cpp kRowTab), the same values, read and written in tod.ini by the game's
// own rules (tod_overlay.cpp write_ini, src/settings.cpp): the first "KEY = value" line that is not a
// comment counts; a change goes on that line, or uncomments "# KEY = ...", or is appended; the
// default ("" here) comments the line out. The game reads the file at start; F1 changes the same file.
// ds: a DualSense Plus row (shown with the mod on, as for the other games).
struct TodOpt { const char* section; const char* key; const char* label; int def; std::vector<std::pair<std::string, std::string>> ch; bool ds = false; };
static const std::vector<TodOpt>& tod_opts()
{
    static const std::vector<TodOpt> o = {
        { "Display", "RSX_DISPLAY", "Window mode", 0, { { "windowed", "Windowed" }, { "borderless", "Borderless" }, { "fullscreen", "Fullscreen" } } },
        { "Display", "RSX_WINDOW", "Window size", 0, { { "", "1280 x 720" }, { "1600x900", "1600 x 900" }, { "1920x1080", "1920 x 1080" }, { "2560x1440", "2560 x 1440" } } },
        { "Display", "RSX_VSYNC", "VSync", 0, { { "1", "On" }, { "0", "Off (more fps than the screen, tearing)" } } },
        { "Display", "TOD_FPS", "Frame rate", 0, { { "", "Original (30)" }, { "30", "30 fps" }, { "60", "60 fps" }, { "120", "120 fps" } } },   // no Unlimited: the game holds 120 (rac-tod main.cpp kTodFpsMax)
        { "Display", "TOD_ASPECT", "Aspect ratio (experimental)", 0, { { "", "16:9 (original)" }, { "21:9", "21:9" }, { "43:18", "3440 x 1440 (43:18)" }, { "32:9", "32:9" }, { "auto", "Auto (the window's)" } } },
        { "Display", "RSX_CROP_BARS", "Crop black bars", 0, { { "", "Off" }, { "8", "On" } } },
        { "Image", "RSX_SCALE", "Internal resolution", 0, { { "1", "720p (native)" }, { "1.5", "1080p" }, { "2", "1440p" }, { "3", "4K" } } },
        { "Image", "RSX_AA", "Anti-aliasing", 0, { { "", "Off" }, { "fxaa", "FXAA" }, { "msaa2", "MSAA x2" }, { "msaa4", "MSAA x4" }, { "msaa8", "MSAA x8" } } },
        { "Image", "RSX_ANISO", "Anisotropic filtering", 4, { { "1", "Trilinear (off)" }, { "2", "2x" }, { "4", "4x" }, { "8", "8x" }, { "16", "16x" } } },
        { "Image", "RSX_TEX_LOD_BIAS", "Texture sharpness", 0, { { "0", "Default" }, { "-0.5", "Sharper" }, { "-1", "Sharpest" } } },
        { "Image", "RSX_SHADOW_SCALE", "Shadow resolution", 1, { { "1", "Standard" }, { "2", "High" }, { "4", "Very high" } } },
        { "Image", "RSX_BLOOM_SCALE", "Bloom resolution", 1, { { "1", "Standard" }, { "2", "High" }, { "4", "Very high" } } },
        { "Image", "RT_AO", "Ray-traced ambient occlusion (experimental)", 0, { { "", "Off" }, { "1", "On (DXR 1.1 GPU)" } } },
        { "Image", "RT_AO_QUALITY", "Ray tracing quality", 1, { { "0", "Low" }, { "1", "Medium" }, { "2", "High" } } },
        { "Image", "RSX_SSR", "Screen-space reflections (experimental)", 0, { { "", "Off" }, { "1", "On" } } },
        { "Image", "TOD_FPS_COUNTER", "FPS counter", 0, { { "0", "Off" }, { "1", "FPS" }, { "2", "Detailed" } } },
        { "Performance", "TOD_SHADER_PREWARM", "Build shaders before playing", 0, { { "", "On (no stutter later)" }, { "0", "Off (starts sooner)" } } },
        { "Performance", "TOD_PCORES", "Intel P-cores only", 0, { { "", "On (hybrid Intel CPUs)" }, { "0", "Off" } } },
        { "Performance", "TOD_DECRYPT_FPS", "Decrypter at 60 fps", 0, { { "1", "On (above 60 fps)" }, { "0", "Off" } } },
        { "Controller", "TOD_DS_TRIGGERS", "Adaptive triggers", 0, { { "", "On" }, { "0", "Off" } }, true },
        { "Controller", "TOD_DS_TRIGGER_STRENGTH", "Trigger strength", 0, { { "", "Full" }, { "75", "75%" }, { "50", "50%" }, { "25", "25%" } }, true },
        { "Controller", "TOD_DS_FIRE_R2", "Fire button", 0, { { "", "R2 (R1 and R2 swapped, prompts too)" }, { "0", "R1 (PS3 layout)" } }, true },
        { "Controller", "TOD_DS_HAPTICS", "Haptic feedback", 0, { { "", "On (USB)" }, { "0", "Off (rumble motors)" } }, true },
        { "Controller", "TOD_DS_HAPTIC_STRENGTH", "Haptic strength", 0, { { "", "Full" }, { "75", "75%" }, { "50", "50%" }, { "25", "25%" } }, true },
        { "Controller", "TOD_DS_LIGHT", "Light bar", 0, { { "", "On (Ratchet orange)" }, { "0", "Off" } }, true },
        { "Controller", "TOD_DS_MOTION", "Motion sensors", 0, { { "", "On" }, { "0", "Off" } }, true },
        { "Controller", "TOD_SIXAXIS", "SIXAXIS controls at start", 0, { { "", "Off" }, { "1", "On" } }, true },
        { "Controller", "TOD_PAD_SWAP_R1R2", "Swap R1 / R2 (any controller)", 0, { { "", "Off" }, { "1", "On (fire with the trigger)" } } },
        { "Controller", "TOD_PAD_SWAP_L1L2", "Swap L1 / L2 (any controller)", 0, { { "", "Off" }, { "1", "On" } } },
        { "Controller", "TOD_XB_TRIGGERS", "Xbox impulse triggers", 0, { { "", "On" }, { "0", "Off" } } },
        { "Controller", "TOD_PROMPTS", "Button prompts", 0, { { "", "Auto" }, { "ps3", "PlayStation 3" }, { "ps4", "PlayStation 4" }, { "ps5", "PlayStation 5" },
                                                              { "xbox", "Xbox" }, { "switch", "Nintendo Switch" }, { "keyboard", "Keyboard" } } },
        { "Keyboard and mouse", "TOD_MOUSE", "Mouse camera", 1, { { "0", "Off" }, { "1", "On" } } },   // 12/20: on by default, as in A Crack in Time
        { "Keyboard and mouse", "TOD_MOUSE_SENS", "Mouse sensitivity", 2, { { "0.5", "0.5x (slow)" }, { "0.75", "0.75x" }, { "1", "1x" }, { "1.5", "1.5x" }, { "2", "2x" }, { "3", "3x (fast)" } } },
        { "Keyboard and mouse", "TOD_MOUSE_INVERT_Y", "Invert mouse Y", 0, { { "0", "Off" }, { "1", "On" } } },
        { "Game", "PS3_LANG", "Language", 0, { { "english", "English" }, { "english_gb", "English (UK)" }, { "italian", "Italiano" }, { "french", "Français" },
                                               { "german", "Deutsch" }, { "spanish", "Español" }, { "dutch", "Nederlands" }, { "portuguese", "Português" },
                                               { "finnish", "Suomi" }, { "swedish", "Svenska" }, { "danish", "Dansk" }, { "norwegian", "Norsk" },
                                               { "korean", "Korean" }, { "chinese_t", "Chinese (Traditional)" }, { "japanese", "Japanese" } } },
        { "Game", "TOD_DIFFICULTY", "Difficulty", 0, { { "", "Original (changes with your pace)" }, { "story", "Story" }, { "easy", "Easy" }, { "medium", "Medium" }, { "hard", "Hard" }, { "extreme", "Extreme" } } },
        { "Game", "PS3_NO_FMV", "Movies", 0, { { "", "Play" }, { "1", "Skip" } } },
        { "Game", "TOD_ARMOR_LOOK", "Armor look", 0, { { "", "Shown" }, { "hidden", "Hidden (normal suit)" } } },
        { "Game", "TOD_REMOVE_HELMET", "Remove helmet", 0, { { "", "Off" }, { "1", "On" } } },
        { "Game", "TOD_BAREFOOT", "Barefoot", 0, { { "", "Off" }, { "1", "On" } } },
        { "Game", "TOD_SHOP_ALL_WEAPONS", "All weapons in shops", 0, { { "", "Off" }, { "1", "On" }, { "2", "On, with the RYNO" } } },
        { "Game", "TOD_COMBAT_LOG", "Combat log (beta)", 0, { { "", "Off" }, { "2", "On" } } },
        { "Game", "TOD_SAVE_PICKER", "Save list", 0, { { "", "On" }, { "0", "Off (the game's own)" } } },
        { "Game", "TOD_SAVE_PICKER_OLD", "Save list style", 0, { { "", "New (thumbnails)" }, { "1", "Old" } } },
        { "Game", "TOD_GAME_FONT", "Game font in the port's menus", 0, { { "", "On" }, { "0", "Off" } } },
        { "Game", "TOD_DISCORD", "Discord status", 0, { { "", "On" }, { "0", "Off" } } },
        { "Game", "TOD_TELEPORT", "Teleport menu (F5, debug)", 0, { { "", "Off" }, { "1", "On" } } },
        { "Sound", "PPU_AUDIO_BOOST", "Sound boost", 0, { { "", "On" }, { "0", "Off" } } },
        { "Sound", "AUDIO_LATENCY_MS", "Audio delay", 0, { { "", "32 ms (default)" }, { "16", "16 ms" }, { "32", "32 ms" }, { "48", "48 ms" }, { "64", "64 ms" }, { "100", "100 ms" } } },
        { "Sound", "AUDIO_LOWLAT", "Low-latency output", 0, { { "0", "Off (stable)" }, { "1", "On (experimental)" } } },
        { "Sound", "AUDIO_FOLLOW_DEFAULT", "Follow the Windows output device", 0, { { "", "On" }, { "0", "Off (the device at start)" } } },
    };
    return o;
}
// tod.ini before the game ever ran: the newest build's template (as Store::launch_tod does).
static void tod_ini_ensure()
{
    std::error_code ec;
    if (fs::exists(S->tod_ini(), ec)) return;
    const auto bs = S->builds();
    if (bs.empty()) return;
    fs::create_directories(S->data(), ec);
    for (const wchar_t* n : { L"tod.default.ini", L"tod.ini" })
        if (fs::exists(bs.front().dir / n, ec) && fs::copy_file(bs.front().dir / n, S->tod_ini(), ec)) break;
}
static std::vector<std::string> tod_ini_lines(bool* crlf)
{
    std::vector<std::string> v;
    const std::string t = read_text(S->tod_ini());
    *crlf = t.find("\r\n") != std::string::npos;
    size_t p = 0;
    while (p < t.size()) {
        size_t e = t.find('\n', p); if (e == std::string::npos) e = t.size();
        std::string l = t.substr(p, e - p);
        while (!l.empty() && (l.back() == '\r' || l.back() == '\n')) l.pop_back();
        v.push_back(l);
        p = e + 1;
    }
    return v;
}
// "KEY = value" on line l: key and value as the game reads them; c = the line is a comment.
static bool tod_ini_line(const std::string& l, const std::string& key, bool* c, std::string* value)
{
    size_t i = 0;
    while (i < l.size() && (l[i] == ' ' || l[i] == '\t')) i++;
    *c = i < l.size() && (l[i] == '#' || l[i] == ';');
    if (*c) { i++; while (i < l.size() && (l[i] == ' ' || l[i] == '\t')) i++; }
    if (l.compare(i, key.size(), key) != 0) return false;
    size_t j = i + key.size();
    while (j < l.size() && (l[j] == ' ' || l[j] == '\t')) j++;
    if (j >= l.size() || l[j] != '=') return false;
    std::string v = l.substr(j + 1);
    const size_t cm = v.find_first_of("#;");
    if (cm != std::string::npos) v.resize(cm);
    *value = trim(v);
    return true;
}
static std::string tod_ini_get(const std::string& key)
{
    bool crlf; std::string v; bool c;
    for (const auto& l : tod_ini_lines(&crlf))
        if (tod_ini_line(l, key, &c, &v) && !c && !v.empty()) return v;
    return {};
}
static bool tod_ini_put(const std::string& key, const std::string& value)
{
    tod_ini_ensure();
    bool crlf; auto lines = tod_ini_lines(&crlf);
    int hit = -1, commented = -1;
    for (size_t i = 0; i < lines.size(); i++) {
        bool c; std::string v;
        if (!tod_ini_line(lines[i], key, &c, &v)) continue;
        if (!c) { hit = (int)i; break; }
        if (commented < 0) commented = (int)i;
    }
    const std::string line = key + " = " + value;
    if (hit >= 0) lines[hit] = value.empty() ? "# " + lines[hit] : line;
    else if (!value.empty()) { if (commented >= 0) lines[commented] = line; else lines.push_back(line); }
    std::string out;
    for (auto& l : lines) out += l + (crlf ? "\r\n" : "\n");
    return write_text_atomic(S->tod_ini(), out);
}
static bool tod_number(const std::string& s)
{
    if (s.empty()) return false;
    char* end = nullptr;
    strtod(s.c_str(), &end);
    return end && !*end;
}
static int tod_choice(const TodOpt& o, const std::string& v)
{
    for (size_t i = 0; i < o.ch.size(); i++) {
        const std::string& c = o.ch[i].first;
        if (lower(c) == lower(v) || (tod_number(c) && tod_number(v) && atof(c.c_str()) == atof(v.c_str()))) return (int)i;
    }
    if (v.empty()) return o.def;
    return -1;
}

static void tod_settings_screen()
{
    scr = Screen(); scr.title = "Settings"; scr.subtitle = "Tools of Destruction"; scr.back = [] { set_screen(home); };
    std::error_code ec;
    tod_ini_ensure();
    const bool have = fs::exists(S->tod_ini(), ec);
    scr.info.push_back({ "Changing a setting", "Left / Right. It applies the next time the game starts; in the game, F1 (or SELECT "
                                               "held for two seconds) opens the same settings, and its Options page has most of them too. "
                                               "They are kept in its own file, tod.ini." });
    if (!have) scr.info.push_back({ "tod.ini", "Install a Tools of Destruction build first (Updates): the file comes with it.", col::TEXT_BAD });
    const bool plus = ds_plus_on();
    std::string section;
    for (const TodOpt& o : tod_opts()) {
        if (o.ds && !plus) continue;
        if (section != o.section) {
            section = o.section; scr.items.push_back(header(section));
            if (section == "Controller") scr.items.push_back(ds_plus_item());
        }
        const std::string v = tod_ini_get(o.key);
        const int idx = tod_choice(o, v);
        Item it; it.kind = K_OPTION; it.label = o.label;
        it.sub = idx >= 0 ? o.ch[idx].second : v + " (custom)";
        it.enabled = have;
        const TodOpt* op = &o;
        auto step = [op](int d) {
            const std::string cur = tod_ini_get(op->key);
            const int n = (int)op->ch.size();
            int i = tod_choice(*op, cur);
            i = i < 0 ? 0 : ((i + d) % n + n) % n;
            if (!tod_ini_put(op->key, op->ch[i].first)) message("Settings", "Could not write " + u8(S->tod_ini()) + ".");
            refresh();
        };
        it.change = step;
        it.act = [step] { step(+1); };
        scr.items.push_back(it);
        if (!strcmp(o.key, "TOD_MOUSE_INVERT_Y"))
            scr.items.push_back(button("Key bindings", "In the game: F1 > Controls (KEY_* lines in tod.ini)", [] {
                message("Key bindings", "Tools of Destruction keeps its keyboard and mouse bindings in tod.ini (the KEY_* lines). "
                                        "Change them in the game: F1 > Controls, then pick a row and press the new key.");
            }));
    }
    scr.items.push_back(header("tod.ini"));
    scr.items.push_back(button("Open tod.ini", "Every setting, each line explained", [] { shell_open(S->tod_ini()); }, have));
    scr.items.push_back(button("Open its folder", "", [] { shell_open(S->data()); }));
    scr.items.push_back(button("Back", "", [] { set_screen(home); }));
}
static void settings_screen()
{
    if (S->prof == &kTodProfile) { tod_settings_screen(); return; }
    scr = Screen(); scr.title = "Settings"; scr.subtitle = ""; scr.back = [] { set_screen(home); };
    scr.info.push_back({ "Changing a setting", S->prof == &kQfbProfile
        ? "Left / Right. It applies the next time the game starts; in the game, F1 (or the DualSense touchpad, PS / Guide, "
          "or L3 + R3) opens the same settings."
        : "Left / Right. It applies the next time the game starts; "
          "in the game, F1 (or the DualSense touchpad, or Select held on other controllers) opens the same settings." });
    add_options({});
    scr.items.push_back(button("Back", "", [] { set_screen(home); }));
}

static void mods_screen();
static const char* const PS3_MOD_NO = "This is a LunaSDK mod (a PS3 .sprx). The installed game version cannot run it: it needs a newer build "
                                      "of the USA disc's game.";
// Turning on a mod that runs code asks first: it is a program like any other, with the game's rights.
static void mod_turn(const ModInfo& m, bool on)
{
    if (!on || m.code.empty()) { S->set_mod_enabled(m.id, on); refresh(); return; }
    if (m.ps3 && !S->runs_ps3_mods()) { message("Mods", PS3_MOD_NO); return; }
    std::string also;
    {   // What set_mod_enabled turns on with it.
        const auto all = S->mods(); const auto en = S->enabled_mods();
        std::vector<ModInfo> todo{ m };
        for (size_t i = 0; i < todo.size(); i++)
            for (auto& need : std::vector<std::string>(todo[i].needs))
                for (auto& x : all)
                    if (x.guid == need && std::none_of(todo.begin(), todo.end(), [&](const ModInfo& t) { return t.id == x.id; })) {
                        if (!x.problem.empty()) { message("Mods", m.name + " needs " + x.name + ", which has a problem: " + x.problem); return; }
                        if (std::find(en.begin(), en.end(), x.id) == en.end()) also += (also.empty() ? "" : ", ") + x.name;
                        todo.push_back(x);
                    }
    }
    const std::string id = m.id;
    confirm("Turn on " + m.name, "This mod runs its own code (" + u8(m.code.filename()) + ") inside the game, with the same access to "
            "your PC as any program you run. Only turn it on if you trust " + (m.author.empty() ? std::string("whoever made it") : m.author) +
            "." + (also.empty() ? std::string() : "\n\nIt needs, and turns on: " + also + ".") + "\n\nIf the game stops starting, \"Safe mode\" on the Mods page plays without code mods.", "Turn on",
            [id] { S->set_mod_enabled(id, true); refresh(); });
}
static void mod_detail(const std::string& id)
{
    ModInfo m; bool found = false;
    for (auto& x : S->mods()) if (x.id == id) { m = x; found = true; }
    if (!found) { set_screen(mods_screen); return; }
    const auto en = S->enabled_mods();
    const auto pos = std::find(en.begin(), en.end(), id);
    const bool on = pos != en.end();
    scr = Screen(); scr.title = m.name; scr.subtitle = "Mod"; scr.back = [] { set_screen(mods_screen); };
    scr.info.push_back({ "State", on ? "On -- priority " + std::to_string(pos - en.begin() + 1) + " of " + std::to_string(en.size()) : "Off",
                         on ? col::ORANGE : col::TEXT });
    if (!m.version.empty()) scr.info.push_back({ "Version", m.version });
    if (!m.author.empty()) scr.info.push_back({ "Author", m.author });
    if (!m.description.empty()) scr.info.push_back({ "About", m.description });
    if (!m.code.empty()) scr.info.push_back({ "Code", "Runs its own program inside the game (" + u8(m.code.filename()) +
                                              "). Only turn it on if you trust where it came from.", col::ORANGE });
    if (!m.guid.empty() && m.ps3) scr.info.push_back({ "Kind", "LunaSDK mod: the PS3 file, as on RPCS3" });
    if (!m.note.empty()) scr.info.push_back({ "Note", m.note });
    if (m.problem.empty() && m.ps3 && !S->runs_ps3_mods()) scr.info.push_back({ "Problem", PS3_MOD_NO, col::TEXT_BAD });
    if (m.problem.empty() && on)
        for (auto& need : m.needs)
            for (auto& x : S->mods())
                if (x.guid == need && std::find(en.begin(), en.end(), x.id) == en.end())
                    scr.info.push_back({ "Problem", "It needs " + x.name + ", which is off, so it is not loaded.", col::TEXT_BAD });
    if (!m.problem.empty()) scr.info.push_back({ "Problem", m.problem, col::TEXT_BAD });
    scr.info.push_back({ "Folder", u8(m.dir), col::TEXT_DIM });
    scr.items.push_back(button(on ? "Turn off" : "Turn on", on ? "" : "It goes first: it wins over mods already on", [id, on, m] { mod_turn(m, !on); }, m.problem.empty() || on));
    scr.items.push_back(button("Higher priority", "Wins over the mod above it", [id] { S->move_mod(id, -1); refresh(); }, on && pos != en.begin()));
    scr.items.push_back(button("Lower priority", "", [id] { S->move_mod(id, +1); refresh(); }, on && pos + 1 != en.end()));
    scr.items.push_back(button("Open its folder", "", [m] { shell_open(m.dir); }));
    scr.items.push_back(button("Remove", "Deletes its folder", [id, m] {
        confirm("Remove " + m.name, "Deletes " + u8(m.dir) + ".", "Remove", [id] {
            const std::string r = S->remove_mod(id);
            if (!r.empty()) message("Mods", r);
            set_screen(mods_screen);
        });
    }));
    scr.items.push_back(button("Back", "", [] { set_screen(mods_screen); }));
}

static void mods_screen()
{
    if (S->prof == &kTodProfile || S->prof == &kQfbProfile) {
        // Tools of Destruction: the launcher's mods give it their "settings" (DualSense Plus); the game itself reads
        // replaced files from one folder of its own (data\\mods, TOD_MODS_DIR) and runs no code mods.
        // Quest for Booty: settings mods only (DualSense Plus, Photo Mode); no replaced files or code mods yet.
        const bool tod = S->prof == &kTodProfile;
        const auto all = S->mods();
        const auto en = S->enabled_mods();
        scr = Screen(); scr.title = "Mods"; scr.subtitle = S->prof->name; scr.back = [] { set_screen(home); };
        scr.info.push_back({ "Mods", "Mods that change settings, like DualSense Plus. Left / Right turns one on or off." });
        if (tod) scr.info.push_back({ "Game files", "The game reads replaced files from its own folder, laid out like the game folder: "
                                           "a file at PS3_GAME\\USRDIR\\... there replaces the game's file of that name. The game also "
                                           "keeps its patched Options menu there. tod.ini TOD_MODS=0 turns them off." });
        scr.items.push_back(header(all.empty() ? "No mods" : "Installed"));
        for (auto& m : all) {
            const bool on = std::find(en.begin(), en.end(), m.id) != en.end();
            const bool fits = m.code.empty() && !m.has_files;
            Item it; it.kind = K_OPTION;
            it.label = m.name + (m.version.empty() ? "" : "  v" + m.version);
            it.sub = !fits ? (tod ? "Not for this game (files or code: use the folder below)" : "Not for this game (it takes settings mods only)")
                           : !m.problem.empty() && !on ? "Problem" : on ? "On" : "Off";
            const std::string id = m.id;
            const bool ok = m.problem.empty() && fits;
            it.change = [id, on, ok](int) { if (ok || on) { S->set_mod_enabled(id, !on); refresh(); } };
            it.act = [id] { set_screen([id] { mod_detail(id); }); };
            scr.items.push_back(it);
        }
        scr.items.push_back(button("Open the mods folder", "", [] { shell_open(S->mods_dir()); }));
        if (tod) {
            scr.items.push_back(header("Game files"));
            scr.items.push_back(button("Open the game-files folder", u8(S->tod_mods()), [] { std::error_code ec; fs::create_directories(S->tod_mods(), ec); shell_open(S->tod_mods()); }));
        }
        scr.items.push_back(button("Back", "", [] { set_screen(home); }));
        return;
    }
    const auto all = S->mods();
    const auto en = S->enabled_mods();
    scr = Screen(); scr.title = "Mods"; scr.subtitle = "Replace game files"; scr.back = [] { set_screen(home); };
    scr.info.push_back({ "How", "A mod is a folder in mods\\ (or a .zip installed here): mod.json "
                                "{\"id\", \"name\", \"version\", \"author\", \"description\"} and files\\, laid out like the game folder "
                                "(files\\PS3_GAME\\USRDIR\\packed\\...). Whole files are replaced, e.g. a patched .psarc." });
    scr.info.push_back({ "Priority", "When two mods replace the same file, the one higher in the list wins. Turning a mod on puts it first." });
    scr.info.push_back({ "Code mods", "A mod.json with \"code\": \"name.dll\" also runs a program inside the game (docs\\MODDING.md). "
                                     "Those are marked \"runs code\". LunaSDK mods for RPCS3 (mod.json and a .sprx) install here as they are." });
    scr.info.push_back({ "Folder", u8(S->mods_dir()), col::TEXT_DIM });
    scr.items.push_back(header(all.empty() ? "No mods yet" : "Installed"));
    const bool safe = S->settings.get("RACACIT_CODE_MODS_OFF") == "1";
    std::vector<ModInfo> ordered;
    for (auto& id : en) for (auto& m : all) if (m.id == id) ordered.push_back(m);
    for (auto& m : all) if (std::find(en.begin(), en.end(), m.id) == en.end()) ordered.push_back(m);
    const auto loads = S->code_mods_to_load(std::none_of(all.begin(), all.end(), [](const ModInfo& m) { return m.ps3; }) || S->runs_ps3_mods());
    for (auto& m : ordered) {
        const auto pos = std::find(en.begin(), en.end(), m.id);
        const bool on = pos != en.end();
        Item it; it.kind = K_OPTION;
        it.label = m.name + (m.version.empty() ? "" : "  v" + m.version);
        it.sub = !m.problem.empty() && !on ? "Problem" : on ? "On (" + std::to_string(pos - en.begin() + 1) + ")" : "Off";
        const bool left_out = on && !m.code.empty() && std::none_of(loads.begin(), loads.end(), [&](const ModInfo& x) { return x.id == m.id; });
        if (!m.problem.empty() && !on) {}
        else if (left_out && !safe) it.sub += " - not loaded";
        else if (!m.code.empty()) it.sub += safe ? " - runs code (safe mode: not loaded)" : " - runs code";
        const std::string id = m.id;
        const bool ok = m.problem.empty();
        it.change = [m, on, ok](int) { if (ok || on) mod_turn(m, !on); };
        it.act = [id] { set_screen([id] { mod_detail(id); }); };
        scr.items.push_back(it);
    }
    scr.items.push_back(header("Add"));
    scr.items.push_back(button("Install a mod", "From a .zip, RACiT or LunaSDK", [] {
        const fs::path z = pick_open_file(g_hwnd, L"Pick a mod (.zip)", L"Mod (.zip)", L"*.zip");
        if (z.empty()) return;
        std::string* id = new std::string();
        run_task("Installing the mod", [z, id](Progress*) { return S->install_mod_zip(z, id); },
                 [id](const std::string& r) { done_or_error("Mods", "Installed \"" + *id + "\". Turn it on in the list.", r); delete id; });
    }));
    scr.items.push_back(button("Install a mod folder", "The folder that holds its mod.json", [] {
        const fs::path d = pick_folder(g_hwnd, L"Pick the mod's folder (it holds mod.json)");
        if (d.empty()) return;
        std::string* id = new std::string();
        run_task("Installing the mod", [d, id](Progress*) { return S->install_mod_folder(d, id); },
                 [id](const std::string& r) { done_or_error("Mods", "Installed \"" + *id + "\". Turn it on in the list.", r); delete id; });
    }));
    scr.items.push_back(button("Open the mods folder", "", [] { shell_open(S->mods_dir()); }));
    scr.items.push_back(header("Code mods"));
    {
        Item it; it.kind = K_OPTION; it.label = "Safe mode";
        it.sub = safe ? "On: no mod's code runs (their files and settings still apply)" : "Off: code mods that are on run";
        auto flip = [safe](int) { if (safe) S->settings.remove("RACACIT_CODE_MODS_OFF"); else S->settings.put("RACACIT_CODE_MODS_OFF", "1");
                                  S->settings.save(); refresh(); };
        it.change = flip;
        it.act = [flip] { flip(+1); };
        scr.items.push_back(it);
    }
    scr.items.push_back(button("Back", "", [] { set_screen(home); }));
}

static void saves_screen();
static void backups_screen()
{
    auto bk = S->backup_list();
    scr = Screen(); scr.title = "Backups"; scr.subtitle = "Restore your saves"; scr.back = [] { set_screen(saves_screen); };
    scr.info.push_back({ "How", "Restoring puts that backup's saves back. Your current saves are backed up first, so it can be undone." });
    scr.info.push_back({ "Folder", u8(S->backups()), col::TEXT_DIM });
    if (bk.empty()) scr.items.push_back(header("No backups yet"));
    for (auto it = bk.rbegin(); it != bk.rend(); ++it) {
        const fs::path z = *it;
        std::error_code ec;
        scr.items.push_back(button(u8(z.stem()), file_date(z) + "  --  " +
                                   (fs::is_directory(z, ec) ? std::string("folder") : format_size(fs::file_size(z, ec))), [z] {
            confirm("Restore this backup?", u8(z.filename()) + "\n\nYour current saves are backed up first.", "Restore", [z] {
                run_task("Restoring", [z](Progress*) { return S->restore_backup(z); },
                         [](const std::string& r) { done_or_error("Saves", "The backup was restored.", r); });
            });
        }));
    }
    scr.items.push_back(button("Back", "", [] { set_screen(saves_screen); }));
}

static void saves_screen()
{
    const auto slots = S->save_slots();
    const auto bk = S->backup_list();
    scr = Screen(); scr.title = "Saves"; scr.subtitle = "Export, import, backups"; scr.back = [] { set_screen(home); };
    if (slots.empty()) scr.info.push_back({ "Slots", "No saves yet.", col::TEXT_DIM });
    for (auto& s : slots) scr.info.push_back({ u8(s.filename()), "Saved " + file_date(s / L"GAME.SAV") });
    scr.info.push_back({ "Backups", bk.empty() ? "None yet (one is made each time you press Play)" :
                                    std::to_string(bk.size()) + ", newest " + u8(bk.back().stem()), col::TEXT_DIM });
    scr.info.push_back({ "Folder", u8(S->saves()), col::TEXT_DIM });
    scr.items.push_back(button("Export saves", "To a .zip you choose", [] {
        const fs::path z = pick_save_file(g_hwnd, L"Export saves", widen("acit-saves-" + stamp_now() + ".zip").c_str(), L"Zip", L"*.zip");
        if (z.empty()) return;
        run_task("Exporting saves", [z](Progress*) { return S->export_saves(z); },
                 [z](const std::string& r) { done_or_error("Saves", "Saved to " + u8(z), r); });
    }, !slots.empty()));
    scr.items.push_back(button("Import saves", "From a .zip (your saves are backed up first)", [] {
        const fs::path z = pick_open_file(g_hwnd, L"Import saves", L"Zip", L"*.zip");
        if (z.empty()) return;
        confirm("Import saves?", "Slots in " + u8(z.filename()) + " replace the slots with the same name.\n\nYour current saves are backed up first.", "Import", [z] {
            run_task("Importing saves", [z](Progress*) { return S->import_saves(z); },
                     [](const std::string& r) { done_or_error("Saves", "Imported.", r); });
        });
    }));
    scr.items.push_back(button("Back up now", "", [] {
        fs::path* made = new fs::path();
        run_task("Backing up", [made](Progress*) { return S->backup_saves("manual", made); },
                 [made](const std::string& r) { done_or_error("Saves", made->empty() ? "No saves to back up." : "Backed up to " + u8(made->filename()), r); delete made; });
    }, !slots.empty()));
    scr.items.push_back(button("Restore a backup", bk.empty() ? "None yet" : std::to_string(bk.size()) + " to choose from",
                               [] { set_screen(backups_screen); }, !bk.empty()));
    if (S->prof == &kRacitProfile)
        scr.items.push_back(button("Bring over a 0.8 launcher", "Its saves, settings, game and shader caches", [] { pick_old_launcher(); }));
    scr.items.push_back(button(S->prof == &kRacitProfile ? "Bring over an older release" : "Bring over a test build", "Its settings and saves", [] {
        const fs::path p = pick_folder(g_hwnd, (L"Pick a release folder (it holds " + std::wstring(S->prof->discs.front().exe) + L" and settings.txt)").c_str());
        if (p.empty()) return;
        std::string* sum = new std::string();
        run_task("Bringing over " + u8(p.filename()), [p, sum](Progress* pr) { return S->migrate_from(p, pr, sum); },
                 [sum](const std::string& r) { done_or_error("Done", *sum, r); delete sum; if (r.empty()) set_screen(home); });
    }));
    scr.items.push_back(button("Open the saves folder", "", [] { std::error_code ec; fs::create_directories(S->saves(), ec); shell_open(S->saves()); }));
    scr.items.push_back(button("Back", "", [] { set_screen(home); }));
}

// ---- updates -------------------------------------------------------------------------------
// The newest release on GitHub: what is installed against what is there, its notes, the
// download, then a confirmation, then the install. A quiet check when the launcher opens only
// adds a button on the home screen; it never asks anything.
static ReleaseInfo g_rel;                       // what GitHub named last
static bool g_rel_known = false;                // ... in this session
static bool g_update_ready = false;             // a newer release than this one is out there
static std::string g_update_status;
static bool g_update_bad = false;
static bool g_restart = false;                  // a new launcher is in place: start it on the way out
static void updates_screen();

/* The Into the Nexus build that ships with this launcher version. A 1.0.0 launcher updating to
 * 1.0.1 installs the launcher and A Crack in Time but not nexus\builds (its installer did not
 * know that part), so the same release is offered once more, and this launcher installs it.
 * The 0.9 launchers' installer did not know Into the Nexus at all: a 0.9 install updated to 1.x
 * has no Into the Nexus build, and until 1.3.1 nothing offered one (players: "the updater only
 * works for A Crack in Time"). nexus_missing() offers the release again for that too. */
static const int kNexusBuild = 114;
/* What the newest published release holds. A launcher made between two releases still has that release's version
 * number but knows newer builds: that release cannot bring those, and putting its builds in again would replace
 * newer programs (2026-12-30: "Finish the update: RACiT v1.6.1" in such a folder). A later release's tag does not
 * match, so nothing here has to change for it. */
static const struct { const char* tag; int nexus, tod, qfb; } kPublished = { "1.7", 114, 12, 6 };
static int release_brings(const std::string& tag, int mine, int published)
{
    return Store::compare_versions(tag, kPublished.tag) == 0 ? std::min(mine, published) : mine;
}
#ifdef __APPLE__
static const bool kReleaseHasNexus = false;   // macOS releases have no Into the Nexus build yet
#else
static const bool kReleaseHasNexus = true;
#endif
/* The newest build folder in dir with one of the game's programs (0 = none). Read from the folder,
 * not through a Store, so it is right whichever game is on screen (Store helpers check g_prof). */
static int newest_build_in(const fs::path& dir, const GameProfile& game)
{
    std::error_code ec;
    int top = 0;
    for (auto& d : fs::directory_iterator(dir, ec)) {
        const std::string n = u8(d.path().filename());
        if (!d.is_directory(ec) || n.size() < 2 || n[0] != 'v') continue;
        for (const auto& disc : game.discs)
            if (fs::exists(d.path() / disc.exe, ec)) { top = std::max(top, atoi(n.c_str() + 1)); break; }
    }
    return top;
}
static bool nexus_behind(const std::string& tag)
{
    const int top = newest_build_in(g_games[1]->builds_dir(), kNexusProfile);
    return top > 0 && top < release_brings(tag, kNexusBuild, kPublished.nexus);
}
static bool nexus_missing()
{
    return kReleaseHasNexus && newest_build_in(g_games[1]->builds_dir(), kNexusProfile) == 0;
}
/* Tools of Destruction (tod\builds\vN, tod.exe): the build that ships with this launcher. Windows
 * releases carry it from 1.4 (Store::install_release takes tod\builds). A 1.3 launcher's installer does
 * not, so an install updated from 1.3 has the Tools of Destruction tab but no build: tod_missing()
 * offers the same release once more, as nexus_missing() does (games_missing below). */
static const int kTodBuild = 12;
#ifdef __APPLE__
static const bool kReleaseHasTod = false;
#else
static const bool kReleaseHasTod = true;
#endif
static bool tod_behind(const std::string& tag)
{
    const int top = newest_build_in(g_games[2]->builds_dir(), kTodProfile);
    return top > 0 && top < release_brings(tag, kTodBuild, kPublished.tod);
}
static bool tod_missing()
{
    return kReleaseHasTod && newest_build_in(g_games[2]->builds_dir(), kTodProfile) == 0;
}
/* Quest for Booty (qfb\builds\vN, qfb_<title id>.exe): the build this launcher came with. GitHub's 1.4 does not have
 * it and the 1.4 launcher's installer does not know it, so an install updated from 1.4 has the Quest for Booty tab but
 * no build: the same release is offered once more, as for the other two. Only for releases after 1.4 (release_has_qfb):
 * offering 1.4 again would never put it in. */
static const int kQfbBuild = 6;
static bool release_has_qfb(const std::string& tag)
{
#ifdef __APPLE__
    (void)tag; return false;   // Windows only
#else
    return Store::compare_versions(tag, "1.4") > 0;
#endif
}
static bool qfb_behind(const std::string& tag)
{
    const int top = newest_build_in(g_games[3]->builds_dir(), kQfbProfile);
    return top > 0 && top < release_brings(tag, kQfbBuild, kPublished.qfb);
}
static bool qfb_missing() { return newest_build_in(g_games[3]->builds_dir(), kQfbProfile) == 0; }
/* The other games' builds that downloading this release once more would put in: not installed, and older than
 * the one that ships with this launcher. */
static std::vector<std::string> games_missing(const std::string& tag)
{
    std::vector<std::string> v;
    if (nexus_missing()) v.push_back(kNexusProfile.name);
    if (tod_missing()) v.push_back(kTodProfile.name);
    if (release_has_qfb(tag) && qfb_missing()) v.push_back(kQfbProfile.name);
    return v;
}
static std::vector<std::string> games_behind(const std::string& tag)
{
    std::vector<std::string> v;
    if (nexus_behind(tag)) v.push_back(kNexusProfile.name);
    if (tod_behind(tag)) v.push_back(kTodProfile.name);
    if (release_has_qfb(tag) && qfb_behind(tag)) v.push_back(kQfbProfile.name);
    return v;
}
static std::string and_list(const std::vector<std::string>& v)   // "A", "A and B", "A, B and C"
{
    std::string s;
    for (size_t i = 0; i < v.size(); i++) s += (!i ? "" : i + 1 == v.size() ? " and " : ", ") + v[i];
    return s;
}
/* macOS releases ship A Crack in Time's update 1.20 build too (builds/vNN-u120, mac/package_macos.sh
 * --game120). A 1.0.1 launcher's installer drops that folder, so the same release is offered once more
 * when there is a disc build but no 1.20 build (looked up in A Crack in Time's folder whichever game
 * is on screen). */
#ifdef __APPLE__
static const bool kReleaseHasU120 = true;
#else
static const bool kReleaseHasU120 = false;
#endif
static bool racit_build_present(bool update120)
{
    std::error_code ec;
    // R->builds_dir(): beside the .app on macOS (exe_dir() is inside it).
    for (auto& d : fs::directory_iterator(R->builds_dir(), ec)) {
        const std::string n = u8(d.path().filename());
        if (!d.is_directory(ec) || n.size() < 2 || n[0] != 'v') continue;
        const size_t digits_end = n.find_first_not_of("0123456789", 1);
        if (digits_end == 1) continue;
        const bool u120 = digits_end != std::string::npos && n.compare(digits_end, std::string::npos, "-u120") == 0;
        if ((digits_end == std::string::npos || u120) && u120 == update120)
            for (const auto& disc : kRacitProfile.discs)
                if (fs::exists(d.path() / disc.exe, ec)) return true;
    }
    return false;
}
static bool u120_behind()
{
    return kReleaseHasU120 && racit_build_present(false) && !racit_build_present(true);
}
static bool release_newer(const std::string& tag)
{
    const int c = Store::compare_versions(tag, R->installed_release(kLauncherVersion));
    return c > 0 || (c == 0 && (!games_behind(tag).empty() || !games_missing(tag).empty() || u120_behind()));
}

static void remember_release(const ReleaseInfo& rel)
{
    g_rel = rel; g_rel_known = true;
    g_update_ready = release_newer(rel.tag);
    g_update_bad = false;
    g_update_status = g_update_ready ? rel.name + " is available." :
                      Store::compare_versions(rel.tag, "0") < 0 ? "The newest release (" + rel.tag + ") has no version number in its tag, so it cannot be compared." :
                      "You have the newest release.";
    ini_put("update_last_check", std::to_string((long long)time(nullptr)));
    ini_put("update_seen", rel.tag);
}

static void check_for_updates()
{
    ReleaseInfo* res = new ReleaseInfo();
    run_task("Checking for updates", [res](Progress*) { return Store::fetch_latest_release(res); }, [res](const std::string& r) {
        if (r.empty()) remember_release(*res);
        else { g_update_status = r; g_update_bad = true; }
        delete res;
        refresh();
    });
}

static void restart_launcher() { g_restart = true; PostMessageW(g_hwnd, WM_CLOSE, 0, 0); }

static void install_update(const ReleaseInfo rel)
{
    std::string* sum = new std::string(); bool* again = new bool(false);
    run_task("Installing " + rel.tag, [rel, sum, again](Progress* p) { return R->install_release(rel, p, sum, again); }, [sum, again](const std::string& r) {
        if (r == "cancelled") { refresh(); }
        else if (!r.empty()) message("Could not finish", r);
        else {
            g_update_ready = false; g_update_bad = false; g_update_status = "You have the newest release.";
            message("Updated", *sum + (*again ? "\n\nThe launcher starts again with its new version." : ""));
            if (*again) ov.on_yes = restart_launcher;
        }
        delete sum; delete again;
        refresh();
    });
}

static void download_update(const ReleaseInfo rel)
{
    if (game_proc) { message("Updates", "Close the game first."); return; }
    run_task("Downloading " + rel.tag, [rel](Progress* p) { return R->download_release(rel, p); }, [rel](const std::string& r) {
        if (r == "cancelled") { refresh(); return; }
        if (!r.empty()) { message("Could not finish", r); refresh(); return; }
        confirm("Install " + rel.tag + "?", "The download is complete and checked. Installing backs up your saves, then puts in the new game builds"
                " and launcher. Your saves, settings, shader caches, mods you added and your game stay as they are.", "Install", [rel] { install_update(rel); });
    });
}

static void updates_screen()
{
    const int b = newest_build_in(R->builds_dir(), kRacitProfile), nb = newest_build_in(g_games[1]->builds_dir(), kNexusProfile),
              tb = newest_build_in(g_games[2]->builds_dir(), kTodProfile), qb = newest_build_in(g_games[3]->builds_dir(), kQfbProfile);
    scr = Screen(); scr.title = "Updates"; scr.subtitle = "New releases on GitHub"; scr.back = [] { set_screen(home); };
    std::string inst = R->installed_release(kLauncherVersion);
    if (!inst.empty() && (inst[0] == 'v' || inst[0] == 'V')) inst.erase(0, 1);
    scr.info.push_back({ "Installed", "RACiT " + inst + (b ? ", game build v" + std::to_string(b) : std::string()) +
                         (nb ? ", Into the Nexus build v" + std::to_string(nb) : kReleaseHasNexus ? ", no Into the Nexus build" : "") +
                         (tb ? ", Tools of Destruction build v" + std::to_string(tb) : kReleaseHasTod ? ", no Tools of Destruction build" : "") +
                         (qb ? ", Quest for Booty build v" + std::to_string(qb) : release_has_qfb(inst) ? ", no Quest for Booty build" : "") });
    if (!g_update_status.empty()) scr.info.push_back({ "Last check", g_update_status, g_update_bad ? col::TEXT_BAD : col::TEXT });
    const bool can = g_rel_known && g_update_ready;
    if (can) {
        scr.info.push_back({ "Available", g_rel.name + (g_rel.size ? ", a " + format_size(g_rel.size) + " download" : std::string()), col::TEXT_GOOD });
        if (g_rel.url.empty())
            scr.info.push_back({ "Cannot install from here", "This release has no launcher .zip" + (g_rel.other_assets.empty() ? std::string() : " (it has " + g_rel.other_assets + ")") +
                                 ". Download it from its page and bring your saves over in Set up.", col::TEXT_BAD });
        if (game_proc) scr.info.push_back({ "The game is running", "Close it to install the update.", col::TEXT_BAD });
        if (!g_rel.notes.empty()) scr.info.push_back({ "What's new", g_rel.notes });
    }
    if (can && !g_rel.url.empty()) {
        Item d = button("Download " + g_rel.tag, "You confirm before anything is installed", [] { download_update(g_rel); }, !game_proc);
        d.accent = true; scr.items.push_back(d);
    }
    scr.items.push_back(button(g_rel_known ? "Check again" : "Check for updates", "", check_for_updates));
    if (g_rel_known && !g_rel.page.empty()) scr.items.push_back(button("Open the release's page", "The full notes, on GitHub", [] { shell_open(upath(g_rel.page)); }));
    const bool on = R->ini.get("check_updates", "1") != "0";
    Item it; it.kind = K_OPTION; it.label = "Look when the launcher opens"; it.sub = on ? "On" : "Off";
    auto flip = [on](int) { ini_put("check_updates", on ? "0" : "1"); refresh(); };
    it.change = flip; it.act = [flip] { flip(+1); };
    scr.items.push_back(it);
    scr.items.push_back(button("Back", "", [] { set_screen(home); }));
}

static void open_updates()
{
    set_screen(updates_screen);
    if (!g_rel_known) check_for_updates();
}

// When the launcher opens: one question to GitHub (60 an hour are allowed), and a newer release
// is offered at once (WM_APP_UPDATE asks). Off line or refused: nothing happens, nothing is shown.
static bool g_update_asked;   /* asked once per launcher session */
static void quiet_update_check()
{
    if (R->ini.get("check_updates", "1") == "0") return;
    const std::string seen = trim(R->ini.get("update_seen"));
    if (!seen.empty() && release_newer(seen)) g_update_ready = true;
    std::thread([] {
        ReleaseInfo* rel = new ReleaseInfo();
        if (!Store::fetch_latest_release(rel).empty() || !PostMessageW(g_hwnd, WM_APP_UPDATE, 0, (LPARAM)rel)) delete rel;
    }).detach();
}

static void logs_screen()
{
    std::error_code ec;
    const bool has = fs::exists(S->log(), ec);
    const auto old = S->old_logs();
    scr = Screen(); scr.title = "Logs"; scr.subtitle = "For bug reports"; scr.back = [] { set_screen(home); };
    scr.info.push_back({ "Last session", has ? u8(S->log()) + "  (" + format_size(fs::file_size(S->log(), ec)) + ", " + file_date(S->log()) + ")" : "No log yet" });
    scr.info.push_back({ "Earlier", old.empty() ? "None" : std::to_string(old.size()) + " in " + u8(S->logs()) + " (each Play keeps the last one)", col::TEXT_DIM });
    scr.info.push_back({ "Sending", "After a session with a problem, send log.txt (Copy to the Desktop makes a copy named with the date)." });
    scr.items.push_back(button("Open the last log", "", [] { shell_open(S->log()); }, has));
    scr.items.push_back(button("Copy the last log to the Desktop", "", [] {
#ifdef __APPLE__
        if (const char* home_dir = getenv("HOME")) {
            std::error_code ec;
            const fs::path to = fs::path(home_dir) / L"Desktop" / widen("acit-log-" + stamp_now() + ".txt");
            fs::copy_file(S->log(), to, fs::copy_options::overwrite_existing, ec);
            message("Logs", ec ? "Copy failed: " + ec.message() : "Copied to " + u8(to));
        }
#else
        wchar_t* desk = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desk))) {
            std::error_code ec;
            const fs::path to = fs::path(desk) / widen("acit-log-" + stamp_now() + ".txt");
            fs::copy_file(S->log(), to, fs::copy_options::overwrite_existing, ec);
            message("Logs", ec ? "Copy failed: " + ec.message() : "Copied to " + u8(to));
            CoTaskMemFree(desk);
        }
#endif
    }, has));
    scr.items.push_back(button("Open the logs folder", "", [] { shell_open(S->logs()); }));
    scr.items.push_back(button("Back", "", [] { set_screen(home); }));
}

static void help_screen()
{
    scr = Screen(); scr.title = "Help"; scr.subtitle = "Folders and controls"; scr.back = [] { set_screen(home); };
    scr.info.push_back({ "Launcher folder", u8(S->root) });
    scr.info.push_back({ "builds\\", S->prof == &kTodProfile ? "Installed builds (tod.exe per version, build " + std::to_string(kTodBuild) + " with this launcher); Play starts the newest."
                         : S->prof == &kQfbProfile ? "Installed builds (a qfb_<title id>.exe per release in each version: USA NPUA80145, Europe BCES00301; build " + std::to_string(kQfbBuild) +
                                                     " with this launcher); Play starts the newest that has your release's."
                                                             : "Installed builds (RaCACiT.exe per version, RaCACiT_compat.exe beside it for older processors); Play starts the newest." });
    scr.info.push_back({ "data\\", "settings.txt, dev_hdd0 (the PS3 hard drive with your saves), cache (shaders), log.txt and logs." });
    scr.info.push_back({ "game\\  mods\\  backups\\", "Your game (imported from the .iso); mods; save backups (one per Play, the newest kept)." });
    scr.info.push_back({ "launcher.ini", "The launcher's options: looking for updates, what the window does while you play, backups and logs kept." });
    scr.info.push_back({ "Controls", "Mouse; arrows, Enter, Esc; or a controller: Cross (A) select, Circle (B) back, START plays." });
    scr.info.push_back({ "In the game", "Any controller, any time (bottom button = Cross). Keyboard: WASD, mouse camera "
                         "(click the game), Space jump, left click fire, Esc pause, F1 settings." });
    scr.items.push_back(button("Open the launcher folder", "", [] { shell_open(S->root); }));
    scr.items.push_back(button("Back", "", [] { set_screen(home); }));
}

static void stop_game()
{
    confirm("Stop the game?", "Unsaved progress is lost.", "Stop it", [] { if (game_proc) TerminateProcess(game_proc, 1); });
}

// ---- shaders: Prepare shaders (the game's RACACIT_PREPARE start) --------------------------------
// The game builds each Vulkan pipeline in the background the first time it is needed, and a draw
// that comes up before its pipeline is ready shows briefly in the wrong colours. The prepare starts
// the game without a window and builds every pipeline recorded in data\cache\pipelinelist.bin on
// all cores, then exits (rsx_vulkan_prepare_shaders); where a new build changed the shader text, it
// makes the text again from programlist.bin first. Windows, A Crack in Time only.
static bool shaders_here()
{
#ifdef __APPLE__
    return false;
#else
    return S->prof == &kRacitProfile;
#endif
}
static const char* const k_sh_short[] = { "Ready", "None recorded yet", "Not prepared yet",
                                          "Graphics driver changed: prepare again", "New build: prepare again" };
static void shaders_screen();
static void prepare_shaders()
{
#ifndef __APPLE__
    if (prog || game_proc) return;
    void* h = nullptr;
    const std::string r = S->launch(&h, true);
    if (!r.empty()) { message("Cannot prepare shaders", r); return; }
    HANDLE proc = (HANDLE)h;
    Store* st = S;
    run_task("Preparing shaders", [proc, st](Progress* p) -> std::string {
        p->counts = true;
        p->set_line("Starting...");
        for (;;) {
            if (p->cancel) {
                TerminateProcess(proc, 1); WaitForSingleObject(proc, 5000); CloseHandle(proc);
                return "Stopped. What was built so far is kept: prepare again to finish.";
            }
            const DWORD w = WaitForSingleObject(proc, 200);
            int pr[5];
            if (st->shader_progress(pr)) {
                if (pr[0] == 5) {
                    p->set_line("Updating the shaders for this build: " + std::to_string(pr[1]) + " of " + std::to_string(pr[2]) + " programs");
                    p->total = (uint64_t)std::max(0, pr[2]); p->done = (uint64_t)std::max(0, pr[1]);
                } else if (pr[0] == 2 || pr[0] == 3) {
                    p->set_line("Building pipelines on every processor core" +
                                (pr[3] ? ", " + std::to_string(pr[3]) + " failed" : std::string()));
                    p->total = (uint64_t)std::max(0, pr[2]); p->done = (uint64_t)std::max(0, pr[1]);
                } else {
                    p->set_line("Reading the shader cache..."); p->total = 0; p->done = 0;
                }
            }
            if (w != WAIT_TIMEOUT) break;
        }
        DWORD code = 1; GetExitCodeProcess(proc, &code); CloseHandle(proc);
        if (code == 0) return {};
        if (code == 2) return "Vulkan could not start, so nothing was built. Details: data\\prepare_log.txt.";
        char hx[32]; snprintf(hx, sizeof hx, "0x%08lX", (unsigned long)code);
        return std::string(code == 1 ? std::string("Some pipelines could not be built") : std::string("The prepare ended with code ") + hx) +
               ". Details: data\\prepare_log.txt.";
    }, [](const std::string& r) {
        if (!r.empty()) { message("Prepare shaders", r); refresh(); return; }
        const auto stamp = S->shader_stamp();
        auto v = [&](const char* k) { auto it = stamp.find(k); return it == stamp.end() ? std::string("?") : it->second; };
        std::string t = v("built") + " of " + v("variants") + " pipelines built in " + v("seconds") + " s on " + v("threads") + " threads.";
        if (v("stages_changed") != "0" && v("stages_changed") != "?") t += " " + v("stages_changed") + " shaders were updated for this build first.";
        message("Shaders ready", t);
        refresh();
    });
#endif
}

static void shaders_screen()
{
    const int st = S->shader_status();
    const int n = S->shader_variants();
    scr = Screen(); scr.title = "Shaders"; scr.subtitle = ""; scr.back = [] { set_screen(home); };
    static const char* const said[] = {
        "Ready: every recorded pipeline is built for this graphics driver and this build.",
        "Nothing recorded yet. The game records each pipeline the first time it draws it: play a while, then come back.",
        "Not prepared on this PC yet. Preparing builds them now, so nothing shows in the wrong colours the first time it is drawn.",
        "The graphics driver changed since the last prepare: its pipelines have to be built again.",
        "Prepared for another build. Prepare again for this one." };
    scr.info.push_back({ "Now", said[st], st == Store::SH_READY ? col::TEXT_GOOD : st == Store::SH_NONE ? col::TEXT_DIM : col::ORANGE });
    scr.info.push_back({ "Recorded", std::to_string(n) + (n == 1 ? " pipeline" : " pipelines") });
    const auto stamp = S->shader_stamp();
    if (!stamp.empty()) {
        auto v = [&](const char* k) { auto it = stamp.find(k); return it == stamp.end() ? std::string("?") : it->second; };
        std::string t = v("built") + " of " + v("variants") + " built in " + v("seconds") + " s on " + v("threads") + " threads (" + v("build") + ")";
        if (v("absent") != "0" && v("absent") != "?") t += ", " + v("absent") + " without their shaders";
        if (v("failed") != "0" && v("failed") != "?") t += ", " + v("failed") + " failed";
        scr.info.push_back({ "Last prepare", t, col::TEXT_DIM });
    }
    scr.info.push_back({ "What it does", "Starts the game without its window and builds every recorded pipeline on all processor cores, "
                         "then closes. Without it the game builds them in the background while you play. Takes from seconds to a few minutes.", col::TEXT_DIM });
    if (n > 0) {
        Item p = button("Prepare shaders", game_proc ? "Not while the game is running" : st == Store::SH_READY ? "Build them again anyway" : "Build them now",
                        prepare_shaders, !game_proc);
        p.accent = st != Store::SH_READY; scr.items.push_back(p);
    }
    scr.items.push_back(button("Back", "", [] { set_screen(home); }));
}

// Once per build and graphics driver (launcher.ini shaders_offered): a new build, a new driver, or
// never prepared -- asked when the launcher opens and after the game ends.
static bool g_sh_checked;
static void maybe_offer_prepare()
{
    if (!shaders_here() || prog || game_proc || ov.type != Overlay::NONE || !S->game().ok) return;
    const int st = S->shader_status();
    if (st != Store::SH_NEVER && st != Store::SH_DRIVER && st != Store::SH_BUILD) return;
    const auto state = S->shader_state();
    const auto it = state.find("driver");
    const std::string key = S->shader_build_tag() + "|" + (it == state.end() ? std::string() : it->second);
    if (S->ini.get("shaders_offered") == key) return;
    ini_put("shaders_offered", key);
    const char* why = st == Store::SH_DRIVER ? "The graphics driver changed since the shaders were last prepared."
                    : st == Store::SH_BUILD ? "This is a new build of the game."
                    : "The shaders have not been prepared on this PC yet.";
    const int n = S->shader_variants();
    confirm("Prepare shaders?", std::string(why) + " Preparing builds all " + std::to_string(n) + " recorded pipelines now (seconds to a few "
            "minutes), so nothing shows in the wrong colours the first time it is drawn. You can also do it later under Shaders.",
            "Prepare", prepare_shaders);
}

static void more_screen();
// About / Credits: who made each game's port. Tools of Destruction is TeRo17's Tools of Destruction
// Recompiled (MIT), through HighDrexler's fork; its LICENSE.txt and THIRD_PARTY_NOTICES.md ship in
// its build folder (tod\builds\vN).
static const char* const kTodUpstream = "https://github.com/Re-TeRo17/ratchet-tod-recomp";
static const char* const kTodFork = "https://github.com/HighDrexler/ratchet-tod-recomp";
static fs::path tod_build_file(const wchar_t* name)
{
    const BuildInfo b = g_games[2]->builds().empty() ? BuildInfo() : g_games[2]->builds().front();
    std::error_code ec;
    return !b.dir.empty() && fs::exists(b.dir / name, ec) ? b.dir / name : fs::path();
}
static void credits_screen()
{
    scr = Screen(); scr.title = "Credits"; scr.subtitle = "RACiT Launcher " + std::string(kLauncherVersion); scr.back = [] { set_screen(home); };
    scr.info.push_back({ "Tools of Destruction", std::string("Tools of Destruction Recompiled by TeRo17: ") + kTodUpstream + "\n"
                         "From HighDrexler's fork of it: " + kTodFork + "\n"
                         "Made for the USA disc (BCUS98127) for this launcher. MIT License, Copyright (c) 2026 the Tools of "
                         "Destruction Recompiled contributors. It builds on ps3recomp (sp00nznet; soyjxck's fork) and "
                         "includes Dear ImGui and an LGPL-2.1+ ATRAC3 decoder: see its THIRD_PARTY_NOTICES.md." });
    scr.info.push_back({ "Quest for Booty", "RACiT's own original port, by HighDrexler: the USA PlayStation Store release (NPUA80145) and the European "
                         "disc (BCES00301). It uses code from TeRo17's Tools of Destruction Recompiled above (MIT) and runs on "
                         "ps3recomp. Its license and third-party notices come in its build folder (qfb\\builds\\vN)." });
    scr.info.push_back({ "A Crack in Time and Into the Nexus", "RACiT: github.com/HighDrexler/RACiT (MIT)." });
    scr.info.push_back({ "The games", "Ratchet & Clank and all of the games' assets belong to Sony Interactive Entertainment and "
                         "Insomniac Games. None are included; the ports play only from a copy of the game you own." });
    scr.items.push_back(button("TeRo17's Tools of Destruction Recompiled", "Its page on GitHub", [] { shell_open(upath(kTodUpstream)); }));
    scr.items.push_back(button("HighDrexler's fork", "Its page on GitHub", [] { shell_open(upath(kTodFork)); }));
    const fs::path lic = tod_build_file(L"LICENSE.txt"), tpn = tod_build_file(L"THIRD_PARTY_NOTICES.md");
    scr.items.push_back(button("Tools of Destruction's license", lic.empty() ? "Comes with its build" : u8(lic), [lic] { shell_open(lic); }, !lic.empty()));
    scr.items.push_back(button("Its third-party notices", tpn.empty() ? "Come with its build" : u8(tpn), [tpn] { shell_open(tpn); }, !tpn.empty()));
    scr.items.push_back(button("Back", "", [] { set_screen(home); }));
}
#ifdef _WIN32
// ---- shortcuts: one for each game ---------------------------------------------------------------
// "RaCACiT Launcher.exe" --play tod|qfb|racit|nexus (shortcut_play, below) starts the game the way Play does, with no
// launcher window. The shortcut holds no settings of its own: they are read at every start, so it always plays with
// what is set here.
//
// Its icon is made here from the player's own copy of the game (nothing of the games ships with the launcher): a square
// of the key art around the heroes, and the game's logo on the larger sizes.
struct IconCut { const GameProfile* game; float cx, cy, side; bool logo_on_top; };   // of PIC1.PNG, in fractions of its height
static const IconCut kIconCuts[] = {
    { &kTodProfile, 1.17f, 0.46f, 0.92f, false }, { &kQfbProfile, 1.36f, 0.46f, 0.74f, false },
    { &kRacitProfile, 1.46f, 0.56f, 0.76f, false }, { &kNexusProfile, 1.31f, 0.62f, 0.72f, true },   // Ratchet stands at its lower edge
};
static fs::path shortcut_icon_file() { return S->assets() / L"shortcut.ico"; }
static void draw_shortcut_icon(bool small)
{
    const float n = Gfx::kIconSide;
    IconCut c = { nullptr, 0.89f, 0.5f, 1.0f, false };
    for (auto& k : kIconCuts) if (k.game == S->prof) c = k;
    // With the logo below them, the heroes sit a little higher and the cut is wider; with the logo above, lower.
    const fs::path logo = small ? fs::path() : S->logo_art();
    const bool with_logo = !logo.empty();
    const float side = with_logo ? std::min(1.0f, c.side * (c.logo_on_top ? 1.28f : 1.12f)) : c.side;
    g.fill({ 0, 0, n, n }, col::BG_BOTTOM);
    g.image_square(S->background(), c.cx, with_logo ? c.cy + side * 0.10f : c.cy, side, { 0, 0, n, n });
    if (with_logo) {
        float w = 1, h = 1;
        if (g.image_size(logo, &w, &h)) {
            const float lw = n * 0.94f, lh = std::min(lw * h / w, n * (c.logo_on_top ? 0.42f : 0.46f)), rw = lh * w / h;
            const float top = c.logo_on_top ? n * 0.02f : n - lh - n * 0.03f;
            if (c.logo_on_top) g.vgradient({ 0, 0, n, lh + n * 0.12f }, 0xD0040B10, 0x00040B10);
            else g.vgradient({ 0, top - n * 0.14f, n, n }, 0x00040B10, 0xE6040B10);
            g.image(logo, { (n - rw) / 2, top, (n + rw) / 2, top + lh }, 1.0f, false);
        }
    }
}
// The icon file, made again each time (the title logo of Tools of Destruction comes with its first start); empty = the launcher's own.
static fs::path make_shortcut_icon()
{
    std::error_code ec;
    if (!fs::exists(S->background(), ec)) return {};
    return g.save_icon(shortcut_icon_file(), { 256, 128, 96, 72, 64, 48, 40, 32, 24, 20, 16 }, 64, draw_shortcut_icon) ? shortcut_icon_file() : fs::path();
}
static fs::path shortcut_in(const fs::path& dir) { return dir.empty() ? fs::path() : dir / (widen(S->prof->name) + L".lnk"); }
static void shortcut_screen();
static void add_shortcut(const fs::path& dir, const std::string& where)
{
    std::error_code ec;
    if (dir.empty() || !fs::is_directory(dir, ec)) { message("Add shortcut", "Windows did not name the folder for it. Use In another folder."); return; }
    const std::string r = write_shortcut(shortcut_in(dir), exe_path(), L"--play " + widen(S->prof->key), make_shortcut_icon(),
                                         widen(std::string(S->prof->full_name) + " (RACiT)"));
    set_screen(shortcut_screen);
    if (r.empty()) message("Shortcut added", std::string(S->prof->name) + " is " + where + ". It starts the game with the settings you have here.");
    else message("Add shortcut", r);
}
static void shortcut_screen()
{
    std::error_code ec;
    scr = Screen(); scr.title = "Add shortcut"; scr.subtitle = S->prof->name; scr.back = [] { set_screen(home); };
    scr.info.push_back({ "What it does", "Starts " + std::string(S->prof->name) + " without opening the launcher first." });
    scr.info.push_back({ "Settings", "The same as here. The shortcut reads your settings, mods and saves each time it starts the game, "
                         "so whatever you change in the launcher counts for it too. Saves are backed up as with Play." });
    scr.info.push_back({ "Start and taskbar", "Add it to the Start menu, then right-click it there to pin it." });
    scr.info.push_back({ "Steam", "Add a Non-Steam Game: choose " + u8(exe_path().filename()) + ", then enter --play " + S->prof->key + " as its launch options." });
    scr.info.push_back({ "If you move this folder", "Add the shortcut again: it points here." });
    const fs::path desk = known_folder(FOLDERID_Desktop), menu = known_folder(FOLDERID_Programs);
    auto there = [&](const fs::path& d) { return !d.empty() && fs::exists(shortcut_in(d), ec) ? "Added. Press to make it again" : ""; };
    scr.items.push_back(button("On the desktop", there(desk), [desk] { add_shortcut(desk, "on your desktop"); }));
    scr.items.push_back(button("In the Start menu", there(menu), [menu] { add_shortcut(menu, "in the Start menu"); }));
    scr.items.push_back(button("In another folder", "", [] {
        const fs::path d = pick_folder(g_hwnd, L"Where should the shortcut go?");
        if (!d.empty()) add_shortcut(d, "in " + u8(d));
    }));
    scr.items.push_back(button("Back", "", [] { set_screen(home); }));
}
#endif

static void home()
{
    const GameInfo gi = S->game();
    const BuildInfo b = S->current_build();
    const auto slots = S->save_slots();
    const auto en = S->enabled_mods();
    scr = Screen(); scr.title = S->prof->name; scr.subtitle = "";
    // Quest for Booty: from the updater when the release it would download has it (after 1.4), else from the package.
    const bool qfb_on_github = release_has_qfb(g_rel_known ? g_rel.tag : R->installed_release(kLauncherVersion));
    const bool no_nexus_build = (S == g_games[1] && nexus_missing()) || (S == g_games[2] && tod_missing()) ||
                                (S == g_games[3] && qfb_missing() && qfb_on_github);
    const bool no_qfb_build = S == g_games[3] && qfb_missing() && !qfb_on_github;
    if (!gi.ok) scr.info.push_back({ "Status", "Set up the game to play", col::TEXT_BAD });
    else if (!b.version) scr.info.push_back({ "Status", no_nexus_build || no_qfb_build ? std::string(S->prof->name) + " is not installed yet" : "Game files missing: reinstall the launcher", col::TEXT_BAD });
    else scr.info.push_back({ "Status", S->plays_update() ? "Ready to play (version 1.20)" : "Ready to play", col::TEXT_GOOD });
    if (gi.wrong_elf) scr.info.push_back({ "EBOOT.elf", gi.status + ". " + gi.fix, col::TEXT_BAD });
    if (no_qfb_build)
        scr.info.push_back({ S->prof->name, "Its build comes in the RACiT package with Quest for Booty (qfb\\builds\\v" + std::to_string(kQfbBuild) +
                             "): unzip that package over this launcher's folder.", col::TEXT_BAD });
    if (no_nexus_build)
        scr.info.push_back({ S->prof->name, "The launcher you updated from did not install it. " +
                             std::string(g_update_ready ? "Update available downloads this release again and puts it in."
                                                        : "Check for updates (under More) downloads the release again and puts it in."), col::TEXT_BAD });
    if (!slots.empty()) {
        fs::path newest; for (auto& sl : slots) { std::error_code ec; if (newest.empty() || fs::last_write_time(sl / L"GAME.SAV", ec) > fs::last_write_time(newest / L"GAME.SAV", ec)) newest = sl; }
        std::error_code ec;
        scr.info.push_back({ "Last saved", file_date(fs::exists(newest / L"GAME.SAV", ec) ? newest / L"GAME.SAV" : newest) });
    }
    if (!en.empty()) scr.info.push_back({ "Mods", std::to_string(en.size()) + " on" });
    if (gi.ok && compat_on_avx2())
        scr.info.push_back({ "Game build", "Older processors, set in Settings > Performance. This PC has AVX2, so the "
                             "standard build is faster here: set Game build to Automatic.", col::TEXT_BAD });
    if (!last_session.empty()) scr.info.push_back({ "Last session", last_session, col::TEXT_DIM });
    if (S->prof == &kTodProfile)
        scr.info.push_back({ "Credits", "Tools of Destruction Recompiled by TeRo17 (github.com/Re-TeRo17/ratchet-tod-recomp), "
                                        "from HighDrexler's fork, made for the USA disc here. MIT License.", col::TEXT_DIM });
    if (S->prof == &kQfbProfile)
        scr.info.push_back({ "Credits", "RACiT's own original port, by HighDrexler. Uses code from TeRo17's Tools of Destruction "
                                        "Recompiled (github.com/Re-TeRo17/ratchet-tod-recomp, MIT License).", col::TEXT_DIM });
    const bool show_update = g_update_ready && !game_proc;
    if (game_proc) {
        scr.items.push_back(button("Playing", "Started " + format_duration((GetTickCount64() - game_start) / 1000) + " ago", [] {}, false));
        scr.items.push_back(button("Stop the game", "Unsaved progress is lost", stop_game));
    } else if (!gi.ok) {
        Item p = button("Set up the game", "Import your .iso and EBOOT.elf", [] { set_screen(import_screen); });
        p.accent = true; scr.items.push_back(p);
    } else {
        Item p = button("Play", "", play, b.version != 0);
        p.accent = true; scr.items.push_back(p);
    }
    if (show_update) scr.items.push_back(button("Update available", "See what is new, then download and install it", open_updates));
    scr.items.push_back(button("Settings", "Display, graphics, controller", [] { set_screen(settings_screen); }));
    if (shaders_here() && gi.ok) scr.items.push_back(button("Shaders", k_sh_short[S->shader_status()], [] { set_screen(shaders_screen); }));
    scr.items.push_back(button("Saves", "Back up, export, restore", [] { set_screen(saves_screen); }));
#ifdef _WIN32
    scr.items.push_back(button("Add shortcut", gi.ok ? "Start this game without opening the launcher" : "Set up the game first",
                               [] { set_screen(shortcut_screen); }, gi.ok && b.version != 0));
#endif
    scr.items.push_back(button("More", "Your game, mods, logs", [] { set_screen(more_screen); }));
    if (S->prof == &kTodProfile) scr.items.push_back(button("Credits", "TeRo17's Tools of Destruction Recompiled, its license", [] { set_screen(credits_screen); }));
    if (S->prof == &kQfbProfile) scr.items.push_back(button("Credits", "RACiT's own port, and the code it uses", [] { set_screen(credits_screen); }));
    scr.items.push_back(button("Quit", "", [] { PostMessageW(g_hwnd, WM_CLOSE, 0, 0); }));
}

static void more_screen()
{
    const BuildInfo b = S->current_build();
    scr = Screen(); scr.title = "More"; scr.subtitle = ""; scr.back = [] { set_screen(home); };
    scr.items.push_back(button("Your game", "Import it again, or use another copy", [] { set_screen(import_screen); }));
    scr.items.push_back(button("Mods", "", [] { set_screen(mods_screen); }));
    scr.items.push_back(button("Logs", "For bug reports", [] { set_screen(logs_screen); }));
    if (S->prof != &kTodProfile && S->prof != &kQfbProfile)
    scr.items.push_back(button("Benchmark", game_proc ? "Not while the game is running" : "Two minutes from your latest save, then the frame rate. Your saves don't change",
                               [] { set_screen(home); benchmark(); }, b.version != 0 && S->game().ok && !game_proc));
    scr.items.push_back(button("Check for updates", g_update_ready ? "An update is available" : "", open_updates));
    scr.items.push_back(button("Credits", "Who made the games' ports, and their licenses", [] { set_screen(credits_screen); }));
    scr.items.push_back(button("Help", "", [] { set_screen(help_screen); }));
    scr.items.push_back(button("Back", "", [] { set_screen(home); }));
}

// ---- the game process -------------------------------------------------------------------------
static void pad_close();
static void pad_open();

static bool g_benchmark_run;   // the running game is a benchmark: show its result when it ends

/* Tools of Destruction starts itself again for "quit to title" and its teleport menu: the new process's id goes
 * in teleport_pid.txt beside tod.exe just before the old one ends (src/ui/tod_overlay.cpp). The game goes on in
 * that one, so the launcher follows it instead of taking the old one's end for the game's. */
static HANDLE tod_successor(const fs::path& pidfile, HANDLE old)
{
    std::error_code ec;
    const auto when = fs::last_write_time(pidfile, ec);
    if (ec || fs::file_time_type::clock::now() - when > std::chrono::seconds(30)) return nullptr;
    const DWORD pid = (DWORD)strtoul(read_text(pidfile, 32).c_str(), nullptr, 10);
    fs::remove(pidfile, ec);
    if (!pid || pid == GetProcessId(old)) return nullptr;
    HANDLE p = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pid);
    if (!p) return nullptr;
    wchar_t img[MAX_PATH]; DWORD n = MAX_PATH;
    const bool known = QueryFullProcessImageNameW(p, 0, img, &n) && (_wcsicmp(fs::path(img).filename().c_str(), L"tod.exe") == 0 ||
                                                                     _wcsicmp(fs::path(img).filename().c_str(), L"tod_compat.exe") == 0);
    if (!known) { CloseHandle(p); return nullptr; }
    return p;
}

// Waits for the game on a thread of its own; its end comes back as WM_APP_GAME_EXIT.
static void follow_game(HANDLE h, const fs::path& relaunch)
{
    game_proc = h;
    std::thread([h, relaunch] {
        HANDLE cur = h;
        for (;;) {
            WaitForSingleObject(cur, INFINITE);
            HANDLE next = relaunch.empty() ? nullptr : tod_successor(relaunch, cur);
            if (!next) break;
            PostMessageW(g_hwnd, WM_APP_GAME_NEXT, 0, (LPARAM)next);   // game_proc becomes it (the old handle is closed there)
            cur = next;
        }
        DWORD code = 0; GetExitCodeProcess(cur, &code);
        PostMessageW(g_hwnd, WM_APP_GAME_EXIT, code, 0);
    }).detach();
}

static void start_game(bool benchmark)
{
    if (game_proc) return;
    // The controller goes to the game: SDL's HID access here would compete with it.
    pad_close();
    void* h = nullptr;
    const std::string r = S->launch(&h, false, benchmark);
    g_benchmark_run = benchmark && r.empty();
    if (!r.empty()) { pad_open(); message("Cannot start", r); return; }
    game_start = GetTickCount64();
    follow_game((HANDLE)h, S->prof == &kTodProfile && !S->launched_dir.empty() ? S->launched_dir / L"teleport_pid.txt" : fs::path());
    const std::string w = S->ini.get("while_playing", "minimize");
    if (w == "hide") ShowWindow(g_hwnd, SW_HIDE);
    else if (w != "stay") ShowWindow(g_hwnd, SW_MINIMIZE);
    refresh();
}
static void play() { start_game(false); }
static void benchmark() { start_game(true); }

static std::string session_text(uint64_t secs, DWORD code)
{
    char hx[32]; snprintf(hx, sizeof hx, "0x%08lX", (unsigned long)code);
    // 0xC000001D, an illegal instruction: a CPU without AVX2 (the game's own check now says so
    // before it starts; builds before v96 died at start instead -- an i7-3770, v95).
    return format_duration(secs) + ", " + (code == 0 ? std::string("ended normally") :
                   code == 1 ? std::string("stopped") :
                   code == 0xC000001Du ? std::string("this processor lacks AVX2, which the game needs (Intel 2013+ / AMD Ryzen)") :
                   std::string("ended with code ") + hx + " (send the log)");
}

static void game_exited(DWORD code)
{
    S->collect_log();
    last_session = session_text((GetTickCount64() - game_start) / 1000, code);
    CloseHandle(game_proc); game_proc = nullptr;
    ShowWindow(g_hwnd, SW_RESTORE);
    SetForegroundWindow(g_hwnd);
    pad_open();
    g_sh_checked = false;   // the game may have found a new driver: offer the prepare (once)
    if (scr.title == S->prof->name) set_screen(home);   // back on Play
    else refresh();
    if (g_benchmark_run) {
        g_benchmark_run = false;
        std::ifstream f(S->benchmark_result(), std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        f.close();
        std::error_code rec;
        fs::remove(S->benchmark_result(), rec);   // shown once, then gone
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
        message("Benchmark", text.empty() ? std::string("No result: the run did not finish. More > Logs has the game's log.") : text);
    }
}

// ---- gamepad (SDL) ------------------------------------------------------------------------------
#ifdef _WIN32
// SDL starts and reads the controllers (HID, XInput, DirectInput, Windows.Gaming.Input, Raw
// Input) on a thread of its own, never on the window's. Until 1.3 the window's thread did it
// before the window showed, and a controller driver that hung there hung the launcher for good:
// a player (1.3) had "RACiT Launcher" in Task Manager's background processes, never on screen,
// until a restart, and every click on the icon added one more. Now a hung driver costs the
// launcher its controller, nothing else. The thread posts WM_APP_PAD to the window (wParam
// PAD_BUTTON: lParam = SDL button; PAD_TRIGGER: lParam = SDL trigger axis; PAD_DEVICE: lParam =
// SDL_GameControllerType or -1 for none) and keeps the left stick's direction in pad_stick.
enum { PAD_BUTTON, PAD_TRIGGER, PAD_DEVICE };
static std::atomic<bool> pad_want{true};   // false while the game runs: the controller is the game's then
static std::atomic<bool> pad_up{false};    // the thread has SDL's controller subsystem running
static std::atomic<bool> pad_quit{false};
static std::atomic<int> pad_stick{0};      // VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT or 0
static HANDLE pad_th = nullptr;

static DWORD WINAPI pad_thread(void*)
{
    trace("controller: SDL starting");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_PLAYER_LED, "0");
    // Face buttons by position, as the game reads them (cellPad.c): the bottom one is
    // "a" on every controller, a Nintendo one too, so Controller buttons saves what the game sees.
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
    if (SDL_Init(0) != 0) { trace(std::string("controller: SDL_Init failed: ") + SDL_GetError()); return 0; }
    SDL_GameController* gc = nullptr;
    bool up = false, failed = false, trig[2] = { false, false };
    auto device = [&](SDL_GameController* c) {
        gc = c;
        PostMessageW(g_hwnd, WM_APP_PAD, PAD_DEVICE, c ? (LPARAM)SDL_GameControllerGetType(c) : (LPARAM)-1);
        const char* n = c ? SDL_GameControllerName(c) : nullptr;
        trace(c ? std::string("controller: ") + (n ? n : "(no name)") : std::string("controller: none"));
    };
    while (!pad_quit) {
        // Raw Input and SDL's device notices come as window messages to this thread
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        const bool want = pad_want;
        if (want && !up && !failed) {
            trace("controller: starting SDL's controller support");
            up = SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) == 0;
            if (!up) { failed = true; trace(std::string("controller: failed: ") + SDL_GetError()); }
            else {
                trace("controller: running, " + std::to_string(SDL_NumJoysticks()) + " device(s)");
                for (int i = 0; i < SDL_NumJoysticks() && !gc; i++)
                    if (SDL_IsGameController(i)) { if (SDL_GameController* c = SDL_GameControllerOpen(i)) device(c); }
            }
        } else if (!want && up) {   // the game starts: let the controller go
            if (gc) { SDL_GameControllerClose(gc); device(nullptr); }
            SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
            up = false; trig[0] = trig[1] = false; pad_stick = 0;
        }
        if (!want) failed = false;   // a failed start is tried again after the game
        pad_up = up;
        if (up) {
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_CONTROLLERDEVICEADDED && !gc) {
                    if (SDL_GameController* c = SDL_GameControllerOpen(e.cdevice.which)) device(c);
                } else if (e.type == SDL_CONTROLLERDEVICEREMOVED && gc && SDL_GameControllerFromInstanceID(e.cdevice.which) == gc) {
                    SDL_GameControllerClose(gc); device(nullptr);
                } else if (e.type == SDL_CONTROLLERBUTTONDOWN) {
                    PostMessageW(g_hwnd, WM_APP_PAD, PAD_BUTTON, e.cbutton.button);
                } else if (e.type == SDL_CONTROLLERAXISMOTION &&
                           (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)) {
                    const int k = e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT;   // one message a pull
                    if (e.caxis.value > 16000 && !trig[k]) { trig[k] = true; PostMessageW(g_hwnd, WM_APP_PAD, PAD_TRIGGER, e.caxis.axis); }
                    else if (e.caxis.value < 8000) trig[k] = false;
                }
            }
            int d = 0;
            if (gc) {
                const int y = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY), x = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX);
                d = y < -20000 ? VK_UP : y > 20000 ? VK_DOWN : x < -20000 ? VK_LEFT : x > 20000 ? VK_RIGHT : 0;
            }
            pad_stick = d;
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 15, QS_ALLINPUT);
    }
    if (gc) SDL_GameControllerClose(gc);
    SDL_Quit();
    return 0;
}

static void pad_open() { pad_want = true; }   // the game is gone: the controller is the launcher's again
static void pad_close()
{
    // The controller goes to the game: SDL's HID access here would compete with it. A second
    // at most for the thread to let it go (a hung one never had it).
    pad_want = false;
    for (int i = 0; i < 100 && pad_up; i++) Sleep(10);
    pad_set_kind(-1); pad_dir = 0;
}
#else
static void pad_open()
{
    if (!sdl_ok) return;
    // Face buttons by position, as the game reads them (cellPad.c): the bottom one is
    // "a" on every controller, a Nintendo one too, so Controller buttons saves what the game sees.
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0) return;
    for (int i = 0; i < SDL_NumJoysticks() && !pad; i++)
        if (SDL_IsGameController(i)) pad = SDL_GameControllerOpen(i);
    if (pad) pad_set_kind(SDL_GameControllerGetType(pad));
}
static void pad_close()
{
    if (!sdl_ok) return;
    if (pad) { SDL_GameControllerClose(pad); pad = nullptr; }
    pad_set_kind(-1);
    SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
}
#endif

// ---- input --------------------------------------------------------------------------------------
static void move_focus(int d)
{
    if (scr.items.empty()) return;
    int f = focus;
    for (int n = 0; n < (int)scr.items.size(); n++) {
        f += d;
        if (f < 0 || f >= (int)scr.items.size()) return;
        if (focusable(scr.items[f])) { focus = f; editing = false; redraw(); return; }
    }
}

static void activate()
{
    if (focus < 0 || focus >= (int)scr.items.size()) return;
    Item& it = scr.items[focus];
    if (!it.enabled) return;
    if (it.kind == K_FIELD) {
        if (!editing) { editing = true; edit_text = it.sub; }
        else { editing = false; if (it.commit) it.commit(edit_text); }
        redraw();
        return;
    }
    if (it.act) { auto fn = it.act; fn(); }
}

static void change(int d)
{
    if (focus < 0 || focus >= (int)scr.items.size()) return;
    Item& it = scr.items[focus];
    if (it.kind == K_OPTION && it.change && it.enabled) { auto fn = it.change; fn(d); }
}

static void go_back()
{
    if (editing) { editing = false; redraw(); return; }
    if (scr.back) { auto fn = scr.back; fn(); }
}

static void overlay_key(int key)   // VK_LEFT/RIGHT/RETURN/ESCAPE
{
    // Only a controller (and the test script) reaches here while waiting for an input:
    // the keyboard and mouse go to capture_done in wndproc. Circle / B cancels.
    if (ov.type == Overlay::CAPTURE) { if (key == VK_ESCAPE) { ov.type = Overlay::NONE; redraw(); } return; }
    if (ov.type == Overlay::PROGRESS) { if (key == VK_ESCAPE || key == VK_RETURN) prog->cancel = true; return; }
    if (ov.type == Overlay::CONFIRM) {
        if (key == VK_LEFT || key == VK_RIGHT || key == VK_TAB) { ov.focus ^= 1; redraw(); return; }
        if (key == VK_ESCAPE) { ov.type = Overlay::NONE; redraw(); return; }
        if (key == VK_RETURN) {
            const bool yes = ov.focus == 0; auto fn = ov.on_yes;
            ov.type = Overlay::NONE; redraw();
            if (yes && fn) fn();
        }
        return;
    }
    if (ov.type == Overlay::MESSAGE && (key == VK_RETURN || key == VK_ESCAPE)) {
        auto fn = ov.on_yes;
        ov.type = Overlay::NONE; redraw();
        if (fn) fn();
    }
}

static Rect right_col();
static bool focus_visible();

static void key(int vk)
{
    if (ov.type != Overlay::NONE) { overlay_key(vk); return; }
    if (editing) {
        if (vk == VK_RETURN) activate();
        else if (vk == VK_ESCAPE) { editing = false; redraw(); }
        return;
    }
    if (vk == VK_UP || vk == VK_DOWN || vk == VK_PRIOR || vk == VK_NEXT) {
        // after the wheel: start from the first (or last) row on screen, not one scrolled away
        if (!follow_focus && !focus_visible()) {
            const Rect rc = right_col();
            const bool up = vk == VK_UP || vk == VK_PRIOR;
            for (int n = 0; n < (int)scr.items.size(); n++) {
                const int i = up ? (int)scr.items.size() - 1 - n : n;
                const Rect& f = scr.items[i].rc;
                if (focusable(scr.items[i]) && f.t >= rc.t - 1 && f.b <= rc.b + 1) { focus = i; editing = false; break; }
            }
            follow_focus = true; redraw();
            return;
        }
        follow_focus = true;
    }
    if (vk == VK_HOME || vk == VK_END) follow_focus = true;
    switch (vk) {
    case VK_UP: move_focus(-1); break;
    case VK_DOWN: move_focus(+1); break;
    case VK_LEFT: change(-1); break;
    case VK_RIGHT: change(+1); break;
    case VK_RETURN: case VK_SPACE: activate(); break;
    case VK_ESCAPE: case VK_BACK: go_back(); break;
    case VK_PRIOR: for (int i = 0; i < 6; i++) move_focus(-1); break;
    case VK_NEXT: for (int i = 0; i < 6; i++) move_focus(+1); break;
    case VK_HOME: focus = 0; move_focus(+1); move_focus(-1); break;
    case VK_END: focus = (int)scr.items.size() - 1; move_focus(-1); move_focus(+1); break;
    case VK_TAB: switch_game(kBarOrder[(game_slot() + 1) % kGames]); break;   // the game bar: the next game
    }
}

// A controller button (SDL_GameControllerButton) or trigger (an SDL trigger axis, button -1) went down.
static void pad_input(int button, int trigger)
{
    if (ov.type == Overlay::CAPTURE && ov.pad && GetForegroundWindow() == g_hwnd) {   // Controller buttons: this input
        if (button >= 0) capture_done(SDL_GameControllerGetStringForButton((SDL_GameControllerButton)button));
        else capture_done(trigger == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? "lefttrigger" : "righttrigger");
        return;
    }
    if (button < 0 || GetForegroundWindow() != g_hwnd) return;
    switch (button) {
    case SDL_CONTROLLER_BUTTON_DPAD_UP: key(VK_UP); break;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: key(VK_DOWN); break;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: key(VK_LEFT); break;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: key(VK_RIGHT); break;
    case SDL_CONTROLLER_BUTTON_A: key(VK_RETURN); break;
    case SDL_CONTROLLER_BUTTON_B: key(VK_ESCAPE); break;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: if (ov.type == Overlay::NONE) switch_game(kBarOrder[(game_slot() + kGames - 1) % kGames]); break;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: if (ov.type == Overlay::NONE) switch_game(kBarOrder[(game_slot() + 1) % kGames]); break;
    case SDL_CONTROLLER_BUTTON_START:
        if (ov.type == Overlay::NONE && scr.build && !game_proc && S->game().ok && S->current_build().version) play();
        break;
    }
}

#ifndef _WIN32
// macOS: the main loop reads SDL's events (the window's too) and hands the controller's here.
static void pad_event(const SDL_Event& e)
{
    if (e.type == SDL_CONTROLLERDEVICEADDED && !pad) {
        pad = SDL_GameControllerOpen(e.cdevice.which);
        if (pad) pad_set_kind(SDL_GameControllerGetType(pad));
        return;
    }
    if (e.type == SDL_CONTROLLERDEVICEREMOVED && pad && SDL_GameControllerFromInstanceID(e.cdevice.which) == pad) {
        SDL_GameControllerClose(pad); pad = nullptr; pad_set_kind(-1); return;
    }
    if (e.type == SDL_CONTROLLERBUTTONDOWN) pad_input(e.cbutton.button, -1);
    else if (e.type == SDL_CONTROLLERAXISMOTION && e.caxis.value > 16000 &&
             (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT))
        pad_input(-1, e.caxis.axis);
}
#endif

// The left stick steps like the d-pad, repeating while held (the window's timer).
static void pad_poll()
{
#ifdef _WIN32
    if (pad_kind < 0 || GetForegroundWindow() != g_hwnd) return;
    const int d = pad_stick;   // the controller thread reads the stick
#else
    if (!sdl_ok || !pad || GetForegroundWindow() != g_hwnd) return;
    const int y = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTY), x = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX);
    const int d = y < -20000 ? VK_UP : y > 20000 ? VK_DOWN : x < -20000 ? VK_LEFT : x > 20000 ? VK_RIGHT : 0;
#endif
    const ULONGLONG now = GetTickCount64();
    if (d != pad_dir) { pad_dir = d; if (d) { key(d); pad_next = now + 380; } }
    else if (d && now >= pad_next) { key(d); pad_next = now + 120; }
}

// ---- layout and drawing ---------------------------------------------------------------------------
static const float SIDE_W = 92;   // the game bar down the left edge
static const float M = SIDE_W + 40, HEADER_H = 150, FOOTER_H = 52;

static Rect right_col() { const float lw = std::max(380.0f, g.width() * 0.42f); return { M + lw + 32, HEADER_H, g.width() - M, g.height() - FOOTER_H }; }
static Rect left_col() { const float lw = std::max(380.0f, g.width() * 0.42f); return { M, HEADER_H, M + lw, g.height() - FOOTER_H }; }

static float item_h(const Item& i)
{
    if (i.kind == K_HEADER) return 34;
    if (i.kind == K_OPTION) return 50;
    if (i.kind == K_FIELD) return 64;
    return i.sub.empty() ? 52 : 66;
}

static void layout()
{
    const Rect rc = right_col();
    float y = rc.t - scroll;
    for (auto& i : scr.items) { const float h = item_h(i); i.rc = { rc.l, y, rc.r, y + h }; y += h + 8; }
    const float content = scr.items.empty() ? 0 : y - 8 + scroll - rc.t;
    // keep the focused item (and the headers right above it) in view -- where the list is
    // going, not where it is: a held key or stick moves faster than the list eases
    if (follow_focus && focus >= 0 && focus < (int)scr.items.size()) {
        int top = focus;
        while (top > 0 && !focusable(scr.items[top - 1])) top--;
        const float shift = scroll - scroll_to;   // target position = current position + shift
        const float ft = scr.items[top].rc.t + shift, fb = scr.items[focus].rc.b + shift;
        if (fb > rc.b - 4) scroll_to += fb - (rc.b - 4);
        else if (ft < rc.t + 4) scroll_to -= (rc.t + 4) - ft;
    }
    scroll_to = std::max(0.0f, std::min(scroll_to, std::max(0.0f, content - rc.h() + 4)));
}

// The focused row is on screen (keyboard/controller moves start from it, not from a row
// the wheel scrolled away).
static bool focus_visible()
{
    if (focus < 0 || focus >= (int)scr.items.size()) return false;
    const Rect rc = right_col(), &f = scr.items[focus].rc;
    return f.t >= rc.t - 1 && f.b <= rc.b + 1;
}

static void draw_glyph_hint(float x, float cy, int which, const char* text)   // 0 cross, 1 circle, 2 dpad, 3 start
{
    const float r = 9;
    if (pad_ps) {
        if (which == 0) { g.circle(x + r, cy, r, col::TEXT_DIM, 1.2f); g.line(x + r - 4, cy - 4, x + r + 4, cy + 4, 0xFF7FB2FF, 1.8f); g.line(x + r + 4, cy - 4, x + r - 4, cy + 4, 0xFF7FB2FF, 1.8f); }
        if (which == 1) { g.circle(x + r, cy, r, col::TEXT_DIM, 1.2f); g.circle(x + r, cy, 4.5f, 0xFFFF6E6E, 1.8f); }
    } else {
        if (which == 0) { g.circle(x + r, cy, r, 0xFF6CCB5F, 1.6f); g.text("A", { x, cy - r, x + 2 * r, cy + r }, F_HINT, 0xFF6CCB5F, A_CENTER); }
        if (which == 1) { g.circle(x + r, cy, r, 0xFFE0504A, 1.6f); g.text("B", { x, cy - r, x + 2 * r, cy + r }, F_HINT, 0xFFE0504A, A_CENTER); }
    }
    if (which == 2) { g.fill({ x + r - 2.5f, cy - r, x + r + 2.5f, cy + r }, col::TEXT_DIM); g.fill({ x, cy - 2.5f, x + 2 * r, cy + 2.5f }, col::TEXT_DIM); }
    const float tw = g.text_width(text, F_HINT);
    g.text(text, { x + 2 * r + 6, cy - 12, x + 2 * r + 10 + tw, cy + 12 }, F_HINT, col::TEXT_DIM);
}

static void draw_background()
{
    const float W = g.width(), H = g.height();
    g.vgradient({ 0, 0, W, H }, col::BG_TOP, col::BG_BOTTOM);
    // The game's own key art, full strength on the right; darkened only where
    // the text sits.
    if (g.image(S->background(), { 0, 0, W, H }, 1.0f, true)) {
        g.hgradient({ 0, 0, W, H }, 0xE806141A, 0x3006141A);
        g.vgradient({ 0, 0, W, 150 }, 0xA006141A, 0x0006141A);
        g.vgradient({ 0, H - 90, W, H }, 0x0006141A, 0xD006141A);
    }
}

// The time, as the Great Clock keeps it: a brass face with Zoni-teal marks,
// hour, minute and a second hand that ticks each second (the local clock).
static void draw_clock(float cx, float cy, float R)
{
    SYSTEMTIME st; GetLocalTime(&st);
    g.hexagon(cx, cy, R * 1.08f, 0xB0081519, 0xFFFFB43C, 2.0f);
    g.circle(cx, cy, R * 0.94f, 0xA0FFB43C, 1.2f);
    g.circle(cx, cy, R * 0.80f, 0x506FE6F0, 1.0f);
    for (int k = 0; k < 60; k++) {
        const float a = k * 6.2831853f / 60.0f - 1.5707963f, big = k % 5 == 0;
        const float r0 = R * (big ? 0.76f : 0.85f), r1 = R * 0.92f;
        g.line(cx + cosf(a) * r0, cy + sinf(a) * r0, cx + cosf(a) * r1, cy + sinf(a) * r1,
               big ? 0xFFFFB43C : 0x906FE6F0, big ? 2.2f : 1.0f);
    }
    const float sec = (float)st.wSecond, mn = st.wMinute + sec / 60.0f, hr = (st.wHour % 12) + mn / 60.0f;
    auto hand = [&](float turns, float len, float back, uint32_t c, float w) {
        const float a = turns * 6.2831853f - 1.5707963f;
        g.line(cx - cosf(a) * back, cy - sinf(a) * back, cx + cosf(a) * len, cy + sinf(a) * len, c, w);
    };
    hand(hr / 12.0f, R * 0.48f, R * 0.08f, 0xFFF4FBFF, 4.5f);
    hand(mn / 60.0f, R * 0.70f, R * 0.10f, 0xFFF4FBFF, 3.0f);
    hand(sec / 60.0f, R * 0.84f, R * 0.18f, 0xFF6FE6F0, 1.6f);
    g.hexagon(cx, cy, R * 0.07f, 0xFFFFB43C, 0xFFFFB43C, 1.0f);
    char t[16]; snprintf(t, sizeof t, "%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
    g.text(t, { cx - R, cy + R * 1.12f, cx + R, cy + R * 1.12f + 26 }, F_BUTTON_SUB, col::TEXT_DIM, A_CENTER);
}

static void draw_header()
{
    /* The main screen, once the game is in: the game's own logo (its
     * ICON0.PNG, copied to assets\ by refresh_art) in place of the title text.
     * The disc's PIC0.PNG is blank, so not that one. */
    if (scr.title == S->prof->name) {
        float iw = 0, ih = 0;
        const fs::path la = S->logo_art();   // none (a picture, not a logo): the title text below
        if (!la.empty() && g.image_size(la, &iw, &ih) && ih > 0) {
            const float h = 112, w = std::min(h * iw / ih, g.width() - 300 - M);
            if (g.image(la, { M - 8, 12, M - 8 + w, 12 + w * ih / iw }, 1.0f, false)) { draw_clock(g.width() - 92, 70, 46); return; }
        }
    }
    g.text(S->prof->brand, { M, 30, g.width() - 260, 52 }, F_BRAND, col::ORANGE);
    std::string t = scr.title; for (auto& c : t) c = (char)toupper((unsigned char)c);
    g.text(t, { M, 48, g.width() - 260, 100 }, F_TITLE, col::TEXT);
    if (!scr.subtitle.empty()) g.text(scr.subtitle, { M, 98, g.width() - 260, 124 }, F_SUB, col::TEXT_DIM);
    draw_clock(g.width() - 92, 70, 46);
}

static void draw_info()
{
    const Rect lc = left_col();
    float h = 26;
    const float tw = lc.w() - 48;
    for (auto& i : scr.info) h += 20 + g.text_height(i.value, F_BODY, tw) + 14;
    Rect p = { lc.l, lc.t, lc.r, std::min(lc.b, lc.t + h) };
    g.chamfer_fill(p, 18, col::PANEL_DARK);
    g.chamfer_stroke(p, 18, col::EDGE_DIM, 1.5f);
    g.clip_push(p);
    float y = p.t + 18;
    for (auto& i : scr.info) {
        std::string lab = i.label; for (auto& c : lab) c = (char)toupper((unsigned char)c);
        g.text(lab, { p.l + 24, y, p.r - 24, y + 20 }, F_LABEL, col::EDGE);
        y += 20;
        const float th = g.text_height(i.value, F_BODY, tw);
        g.text(i.value, { p.l + 24, y, p.r - 24, y + th + 2 }, F_BODY, i.color, A_LEFT, true, false);
        y += th + 14;
    }
    g.clip_pop();
}

static void draw_items()
{
    const Rect rc = right_col();
    const float pulse = 0.65f + 0.35f * (float)sin((GetTickCount64() - t0) / 260.0);
    g.clip_push({ rc.l - 20, rc.t - 6, rc.r + 20, rc.b + 4 });
    for (int idx = 0; idx < (int)scr.items.size(); idx++) {
        const Item& i = scr.items[idx];
        const Rect& r = i.rc;
        if (r.b < rc.t - 10 || r.t > rc.b + 10) continue;
        if (i.kind == K_HEADER) {
            std::string lab = i.label; for (auto& c : lab) c = (char)toupper((unsigned char)c);
            g.text(lab, { r.l + 4, r.t + 6, r.r, r.b }, F_LABEL, col::ORANGE);
            g.line(r.l + 4, r.b - 3, r.r, r.b - 3, 0x60FFB43C, 1);
            continue;
        }
        const bool f = idx == focus, en = i.enabled;
        const uint32_t edge = f ? col::ORANGE : i.accent && en ? col::ORANGE : en ? col::EDGE : col::EDGE_DIM;
        if (f) g.chamfer_glow(r, 14, (uint32_t)(0xA0 * pulse) << 24 | 0xFFB43C, 2);
        else if (i.accent && en) g.chamfer_glow(r, 14, col::ORANGE_GLOW & 0x60FFFFFF, 2);
        g.chamfer_fill(r, 14, f ? col::PANEL_HOT : col::PANEL);
        g.chamfer_stroke(r, 14, edge, f ? 2.2f : 1.5f);
        const uint32_t tc = en ? col::TEXT : col::TEXT_OFF, sc = en ? col::TEXT_DIM : col::TEXT_OFF;
        // a small hexagon bullet
        g.hexagon(r.l + 24, (r.t + r.b) / 2, 7, f ? col::ORANGE : 0x00000000, f ? col::ORANGE : edge, 1.3f);
        const float tx = r.l + 44;
        if (i.kind == K_OPTION) {
            const float vw = std::min(r.w() * 0.55f, g.text_width(i.sub, F_BUTTON_SUB) + (f ? 44 : 8));
            g.text(i.label, { tx, r.t, r.r - vw - 16, r.b }, F_BUTTON, tc);
            const std::string v = f ? "<  " + i.sub + "  >" : i.sub;
            g.text(v, { r.r - vw - 18, r.t, r.r - 18, r.b }, F_BUTTON_SUB, f ? col::ORANGE : 0xFFFFCD8C, A_RIGHT);
        } else if (i.kind == K_FIELD) {
            g.text(i.label, { tx, r.t + 6, r.r - 18, r.t + 32 }, F_BUTTON, tc);
            const std::string v = editing && f ? edit_text + ((GetTickCount64() / 500) % 2 ? "|" : " ") :
                                  i.sub.empty() ? (f ? "Enter to type an address" : "Not set") : i.sub;
            g.text(v, { tx, r.t + 34, r.r - 18, r.b - 6 }, F_BUTTON_SUB, editing && f ? col::ORANGE : col::TEXT_DIM);
        } else if (i.sub.empty()) {
            g.text(i.label, { tx, r.t, r.r - 18, r.b }, F_BUTTON, tc);
        } else {
            g.text(i.label, { tx, r.t + 6, r.r - 18, r.t + 36 }, F_BUTTON, tc);
            g.text(i.sub, { tx, r.t + 36, r.r - 18, r.b - 6 }, F_BUTTON_SUB, sc);
        }
    }
    g.clip_pop();
    // scroll marks
    if (!scr.items.empty() && scr.items.front().rc.t < rc.t - 1) g.fill({ rc.l, rc.t - 6, rc.r, rc.t - 4 }, 0x806FE6F0);
    if (!scr.items.empty() && scr.items.back().rc.b > rc.b + 1) g.fill({ rc.l, rc.b + 2, rc.r, rc.b + 4 }, 0x806FE6F0);
}

static void draw_footer()
{
    const float y = g.height() - FOOTER_H / 2;
    float x = M;
    draw_glyph_hint(x, y, 2, "Choose / change"); x += 170;
    draw_glyph_hint(x, y, 0, pad_ps ? "Select  (Enter)" : "Select  (Enter)"); x += 150;
    draw_glyph_hint(x, y, 1, "Back  (Esc)"); x += 140;
    g.text("Switch game  (Tab, L1 / R1)", { x, y - 12, x + 260, y + 12 }, F_HINT, col::TEXT_DIM);
    /* The game's version, then the installed build Play starts (builds\\vN). */
    static const Store* of = nullptr; static ULONGLONG at = 0; static int build = 0;
    if (of != S || GetTickCount64() - at > 2000) { const auto bs = S->builds(); build = bs.empty() ? 0 : bs.front().version; of = S; at = GetTickCount64(); }
    g.text(std::string(S->prof->name) + "  v" + S->prof->version + (build ? "   build " + std::to_string(build) : std::string()), { g.width() - 460, y - 12, g.width() - M, y + 12 }, F_HINT, col::TEXT_OFF, A_RIGHT);
}

static void draw_overlay()
{
    if (ov.type == Overlay::NONE) return;
    const float W = g.width(), H = g.height();
    g.fill({ 0, 0, W, H }, 0xB0050A14);
    const float pw = std::min(720.0f, W - 80);
    const float tw = pw - 64;
    std::string text = ov.text;
    if (ov.type == Overlay::PROGRESS) {
        const uint64_t d = prog->done, t = prog->total;
        text = prog->line();
        if (t) text += "\n" + (prog->counts ? std::to_string(d) + " of " + std::to_string(t) : format_size(d) + " of " + format_size(t));
    }
    if (ov.type == Overlay::CAPTURE) {
        const ULONGLONG now = GetTickCount64();
        text += "\n\nCancels in " + std::to_string(ov.deadline > now ? (int)((ov.deadline - now + 999) / 1000) : 0) +
                " s, or press Circle (B) on a controller.";
    }
    const float th = std::min(H * 0.5f, g.text_height(text, F_BODY, tw));
    const float ph = 70 + th + (ov.type == Overlay::PROGRESS ? 40 : 0) + 84;
    const Rect p = { (W - pw) / 2, (H - ph) / 2, (W + pw) / 2, (H + ph) / 2 };
    g.chamfer_glow(p, 22, col::GLOW, 2);
    g.chamfer_fill(p, 22, 0xF40A182B);
    g.chamfer_stroke(p, 22, col::EDGE, 2);
    std::string t = ov.title; for (auto& c : t) c = (char)toupper((unsigned char)c);
    g.text(t, { p.l + 32, p.t + 18, p.r - 32, p.t + 60 }, F_BIG, col::TEXT);
    g.text(text, { p.l + 32, p.t + 70, p.r - 32, p.t + 70 + th + 4 }, F_BODY, col::TEXT_DIM, A_LEFT, true, false);
    float by = p.t + 70 + th + 20;
    if (ov.type == Overlay::PROGRESS) {
        const Rect bar = { p.l + 32, by, p.r - 32, by + 16 };
        g.chamfer_stroke(bar, 6, col::EDGE_DIM, 1.2f);
        const uint64_t d = prog->done, tt = prog->total;
        if (tt) {
            const float f = std::min(1.0f, (float)((double)d / (double)tt));
            g.chamfer_fill({ bar.l + 3, bar.t + 3, bar.l + 3 + (bar.w() - 6) * f, bar.b - 3 }, 4, col::ORANGE);
        } else {   // unknown length: a sweeping block
            const float ph2 = (float)((GetTickCount64() - t0) % 1600) / 1600.0f, bw = bar.w() * 0.2f;
            const float x0 = bar.l + 3 + (bar.w() - 6 - bw) * (0.5f + 0.5f * (float)sin(ph2 * 6.2831853f));
            g.chamfer_fill({ x0, bar.t + 3, x0 + bw, bar.b - 3 }, 4, col::ORANGE);
        }
        by += 40;
    }
    const int nb = ov.type == Overlay::CONFIRM ? 2 : ov.type == Overlay::CAPTURE ? 0 : 1;
    const float bw = 200, gap = 18;
    float bx = p.r - 32 - nb * bw - (nb - 1) * gap;
    for (int k = 0; k < nb; k++) {
        const std::string lab = ov.type == Overlay::PROGRESS ? (prog->cancel ? "Cancelling..." : "Cancel") : k == 0 ? ov.yes : ov.no;
        const Rect b = { bx, by, bx + bw, by + 50 };
        ov.btn[k] = b;
        const bool f = ov.type == Overlay::CONFIRM ? ov.focus == k : true;
        if (f) g.chamfer_glow(b, 12, col::ORANGE_GLOW, 2);
        g.chamfer_fill(b, 12, f ? col::PANEL_HOT : col::PANEL);
        g.chamfer_stroke(b, 12, f ? col::ORANGE : col::EDGE, 1.8f);
        g.text(lab, b, F_BUTTON, col::TEXT, A_CENTER);
        bx += bw + gap;
    }
}

// ---- the game bar --------------------------------------------------------------------------------
// Down the left edge: one tile per game, the one on screen lit. Click a tile, or Tab /
// L1 R1 (LB RB), to switch. Each game keeps its own folder, set up, saves and settings.
static Rect side_tile(int slot) { const float t = HEADER_H - 20 + slot * 112.0f; return { 12, t, SIDE_W - 12, t + 100 }; }
static void draw_sidebar()
{
    const float H = g.height();
    g.fill({ 0, 0, SIDE_W, H }, 0xD0050C12);
    g.line(SIDE_W, 0, SIDE_W, H, 0x606FE6F0, 1.2f);
    g.text("GAMES", { 0, HEADER_H - 52, SIDE_W, HEADER_H - 30 }, F_LABEL, col::EDGE, A_CENTER);
    for (int s = 0; s < kGames; s++) {
        const int k = kBarOrder[s];
        Store* st = g_games[k];
        const Rect r = side_tile(s);
        const bool on = st == S;
        if (on) g.chamfer_glow(r, 12, col::ORANGE_GLOW & 0x80FFFFFF, 2);
        g.chamfer_fill(r, 12, on ? col::PANEL_HOT : col::PANEL);
        g.chamfer_stroke(r, 12, on ? col::ORANGE : col::EDGE_DIM, on ? 2.0f : 1.2f);
        // The game's own icon once it is set up; else its initials.
        float iw = 0, ih = 0;
        const Rect ir = { r.l + 8, r.t + 8, r.r - 8, r.t + 56 };
        bool drew = false;
        g_prof = st->prof;   // logo_art() asks whether the disc is this tab's game, not the open one's (Tools of Destruction's logo was missing)
        const fs::path la = st->logo_art();
        g_prof = S->prof;
        if (!la.empty() && g.image_size(la, &iw, &ih) && ih > 0) {
            const float h = ir.h(), w = std::min(ir.w(), h * iw / ih), cx = (ir.l + ir.r) / 2, lh = w * ih / iw;
            drew = g.image(la, { cx - w / 2, ir.t + (h - lh) / 2, cx + w / 2, ir.t + (h + lh) / 2 }, on ? 1.0f : 0.55f, false);
        }
        if (!drew) g.text(k == 0 ? "ACiT" : k == 1 ? "ItN" : k == 2 ? "ToD" : "QfB", ir, F_BIG, on ? col::TEXT : col::TEXT_DIM, A_CENTER);
        g.text(k == 0 ? "Crack in Time" : k == 1 ? "Into the Nexus" : k == 2 ? "Tools of Destruction" : "Quest for Booty", { r.l + 2, r.t + 60, r.r - 2, r.b - 4 }, F_HINT,
               on ? col::ORANGE : col::TEXT_DIM, A_CENTER, true, false);
    }
}

static void switch_game(int k)
{
    if (k < 0 || k >= kGames || g_games[k] == S) return;
    if (game_proc || prog) { message("One at a time", game_proc ? "Stop the game first, or wait for it to end." : "Wait for the job on screen to finish."); return; }
    S = g_games[k];
    g_prof = S->prof;
    ini_put("last_game", S->prof->key);
    S->reload();
    std::error_code ec;
    if (!S->art_current()) { S->refresh_art(); g.forget_images(); }   // the art of the disc it points at (a wrong pick used to stay)
    focus = 0; scroll = scroll_to = 0; hover = -1; editing = false; follow_focus = true;
#ifdef __APPLE__
    SDL_SetWindowTitle((SDL_Window*)g_hwnd, S->prof->full_name);
#else
    SetWindowTextW(g_hwnd, widen(S->prof->full_name).c_str());
#endif
    set_screen(home);
    if (!S->game().ok) set_screen(import_screen);   // not set up yet: straight to where the game comes from
}
static int hit_side(float x, float y)
{
    if (x >= SIDE_W) return -1;
    for (int s = 0; s < kGames; s++) if (side_tile(s).in(x, y)) return kBarOrder[s];
    return -1;
}

static void draw_frame()
{
    layout();
    draw_background();
    draw_sidebar();
    draw_header();
    draw_info();
    draw_items();
    draw_footer();
    draw_overlay();
}

static void paint()
{
    if (!g.begin()) return;
    // ease the scroll toward its target, by time: the same glide at any frame rate (it moved
    // 35% a frame, and the frames came from a 30 Hz timer that Windows rounds to 31-47 ms)
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::min(0.1f, std::chrono::duration<float>(now - last).count());
    last = now;
    if (scroll != scroll_to) {
        scroll += (scroll_to - scroll) * (1.0f - expf(-dt * 16.0f));
        if (fabsf(scroll_to - scroll) < 0.5f) scroll = scroll_to;
    }
    draw_frame();
    g.end();
#ifdef _WIN32
    // a moving list gets a frame every ~16 ms; the 33 ms tick is for the focus glow and the clock
    static bool fast = false;
    const bool moving = scroll != scroll_to;
    if (moving != fast) { fast = moving; SetTimer(g_hwnd, TIMER_TICK, moving ? 15 : 33, nullptr); }
#endif
}

// ---- test hook --------------------------------------------------------------------------------------
// RACACIT_LAUNCHER_SCRIPT=<file>: one command per line, consumed one at a time
// (the game's RACACIT_UI_FILE in spirit): key UP|DOWN|LEFT|RIGHT|ENTER|ESC,
// pick <path> (the next file/folder dialog answers that), shot <file.png>,
// wait <ms>, quit; scan <hex> [ext] and mouse <1-5|wheelup|wheeldown> send real
// keyboard and mouse messages (the Key bindings capture).
static void draw_frame();
static void save_shot(const std::wstring& path) { g.snapshot(path, draw_frame); }

static void script_poll()
{
    static const char* path = (const char*)1;
    if (path == (const char*)1) path = getenv("RACACIT_LAUNCHER_SCRIPT");
    if (!path || prog) return;
    static ULONGLONG next;
    if (GetTickCount64() < next) return;
    next = GetTickCount64() + 60;
    const fs::path p = upath(path);
    std::string t = read_text(p);
    if (t.empty()) return;
    const size_t nl = t.find('\n');
    std::string line = trim(t.substr(0, nl));
    write_text_atomic(p, nl == std::string::npos ? std::string() : t.substr(nl + 1));
    const size_t sp = line.find(' ');
    const std::string cmd = line.substr(0, sp), arg = sp == std::string::npos ? "" : trim(line.substr(sp + 1));
    if (cmd == "key") {
        static const std::pair<const char*, int> keys[] = { { "UP", VK_UP }, { "DOWN", VK_DOWN }, { "LEFT", VK_LEFT }, { "RIGHT", VK_RIGHT },
                                                            { "ENTER", VK_RETURN }, { "ESC", VK_ESCAPE }, { "HOME", VK_HOME }, { "END", VK_END }, { "TAB", VK_TAB } };
        for (auto& k : keys) if (arg == k.first) key(k.second);
    } else if (cmd == "pick") queue_pick(upath(arg));
    else if (cmd == "shot") save_shot(widen(arg));
    else if (cmd == "wait") next = GetTickCount64() + (ULONGLONG)atoi(arg.c_str());
    else if (cmd == "type") { edit_text += arg; redraw(); }
    else if (cmd == "scan") {   // scan <hex scan code> [ext]: a real WM_KEYDOWN, as the keyboard sends it
        const unsigned sc = (unsigned)strtoul(arg.c_str(), nullptr, 16);
#ifdef __APPLE__
        PostMessageW(g_hwnd, WM_KEYDOWN, 0, (LPARAM)(1 | sc << 16));   // macOS: an SDL scan code
#else
        PostMessageW(g_hwnd, WM_KEYDOWN, MapVirtualKeyW(sc, MAPVK_VSC_TO_VK), (LPARAM)(1 | sc << 16 | (arg.find("ext") != std::string::npos ? 1 << 24 : 0)));
#endif
    } else if (cmd == "mouse") {   // mouse 1-5 | wheelup | wheeldown
        const int b = atoi(arg.c_str());
        if (arg == "wheelup" || arg == "wheeldown") PostMessageW(g_hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, arg == "wheelup" ? 120 : -120), 0);
        else if (b == 1) { PostMessageW(g_hwnd, WM_LBUTTONDOWN, 0, 0); PostMessageW(g_hwnd, WM_LBUTTONUP, 0, 0); }
        else if (b == 2) { PostMessageW(g_hwnd, WM_MBUTTONDOWN, 0, 0); PostMessageW(g_hwnd, WM_MBUTTONUP, 0, 0); }
        else if (b == 3) { PostMessageW(g_hwnd, WM_RBUTTONDOWN, 0, 0); PostMessageW(g_hwnd, WM_RBUTTONUP, 0, 0); }
        else if (b == 4 || b == 5) { PostMessageW(g_hwnd, WM_XBUTTONDOWN, MAKEWPARAM(0, b == 4 ? XBUTTON1 : XBUTTON2), 0);
                                     PostMessageW(g_hwnd, WM_XBUTTONUP, MAKEWPARAM(0, b == 4 ? XBUTTON1 : XBUTTON2), 0); }
    }
    else if (cmd == "quit") PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
}

// ---- window ----------------------------------------------------------------------------------------
static float to_dip(int px) { return px * 96.0f / g.dpi(); }

static int hit_item(float x, float y)
{
    if (!right_col().in(x, y)) return -1;
    for (int i = 0; i < (int)scr.items.size(); i++) if (focusable(scr.items[i]) && scr.items[i].rc.in(x, y)) return i;
    return -1;
}

#ifdef _WIN32
// A shortcut was started while this launcher is open (hand_to_launcher): it plays here, so the launcher knows its game.
static UINT play_message() { static const UINT m = RegisterWindowMessageW(L"RaCACiT-Launcher-play"); return m; }
static void front_game(DWORD pid);
static void show_launcher()
{
    ShowWindow(g_hwnd, IsIconic(g_hwnd) || !IsWindowVisible(g_hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_hwnd);
}
static void play_from_shortcut(int k)
{
    if (k < 0 || k >= kGames) return;
    if (game_proc) {
        if (g_games[k] == S) { front_game(GetProcessId(game_proc)); return; }
        show_launcher();
        message("One at a time", std::string(S->prof->name) + " is running. Close it first, then start " + g_games[k]->prof->name + ".");
        return;
    }
    if (prog) { show_launcher(); return; }   // the job on screen says what it is doing
    ov.type = Overlay::NONE;
    if (g_games[k] != S) switch_game(k);
    set_screen(home);
    play();
    if (!game_proc) show_launcher();         // why it did not start
}
#endif

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
#ifdef _WIN32
    if (m == play_message()) { PostMessageW(h, WM_APP_PLAY, w, 0); return 1; }   // answered at once: a start can take a few seconds
    if (m == WM_APP_PLAY) { play_from_shortcut((int)w); return 0; }
#endif
    switch (m) {
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); paint(); EndPaint(h, &ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: g.resize(); redraw(); return 0;
    case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)l; const float s = g.dpi() / 96.0f; mm->ptMinTrackSize = { (LONG)(960 * s), (LONG)(600 * s) }; return 0; }
    case WM_DPICHANGED: {
        g.set_dpi((float)HIWORD(w));
        const RECT* r = (const RECT*)l;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0; }
    case WM_TIMER:
        if (ov.type == Overlay::CAPTURE && GetTickCount64() > ov.deadline) { ov.type = Overlay::NONE; redraw(); }
        pad_poll();
        script_poll();
        if (!g_sh_checked && GetTickCount64() - t0 > 2500 && ov.type == Overlay::NONE && !prog && !game_proc) {
            g_sh_checked = true;
            maybe_offer_prepare();
        }
        if (!IsIconic(h) && IsWindowVisible(h)) {
            // 30 Hz only while the launcher is in front and the game is not running (the
            // focus glow, scrolling, typing); otherwise once a second for the clock, so a
            // launcher left open beside the game takes no GPU time from it.
            static ULONGLONG last;
            const ULONGLONG now = GetTickCount64();
            const bool lively = (!game_proc && GetForegroundWindow() == h) || ov.type == Overlay::PROGRESS || scroll != scroll_to;
            if (lively || now - last >= 1000) {
                last = now;
                // "Playing: started ... ago" in place; rebuilding the screen read the game
                // folder, the saves and the builds from disk every second.
                if (game_proc)
                    for (auto& it : scr.items)
                        if (it.label == "Playing" && !it.enabled) it.sub = "Started " + format_duration((now - game_start) / 1000) + " ago";
                redraw();
            }
        }
        return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (ov.type == Overlay::CAPTURE && ov.pad) { if (w == VK_ESCAPE) { ov.type = Overlay::NONE; redraw(); } return 0; }   // waiting for a controller
        if (ov.type == Overlay::CAPTURE) { if (!(l & (1 << 30))) capture_done(key_name_from_scan(l)); return 0; }   // not a held key's repeat
        if (m == WM_SYSKEYDOWN) break;
        key((int)w); return 0;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN:
        if (ov.type == Overlay::CAPTURE && ov.pad) { s_swallow_up = true; return m == WM_XBUTTONDOWN ? TRUE : 0; }
        if (ov.type == Overlay::CAPTURE) {   // SDL's numbering: 1 left, 2 middle, 3 right, 4/5 the side buttons
            s_swallow_up = true;
            capture_done(m == WM_LBUTTONDOWN ? "Mouse1" : m == WM_MBUTTONDOWN ? "Mouse2" : m == WM_RBUTTONDOWN ? "Mouse3"
                         : HIWORD(w) == XBUTTON1 ? "Mouse4" : "Mouse5");
            return m == WM_XBUTTONDOWN ? TRUE : 0;
        }
        break;
    case WM_CHAR:
        if (editing && ov.type == Overlay::NONE) {
            if (w == 8) { if (!edit_text.empty()) { do edit_text.pop_back(); while (!edit_text.empty() && ((unsigned char)edit_text.back() & 0xC0) == 0x80); } }
            else if (w == 22) {   // Ctrl+V
                if (OpenClipboard(h)) {
                    if (HANDLE d = GetClipboardData(CF_UNICODETEXT)) { if (auto* t = (const wchar_t*)GlobalLock(d)) { edit_text += narrow(t); GlobalUnlock(d); } }
                    CloseClipboard();
                }
            } else if (w >= 32) { wchar_t c[2] = { (wchar_t)w, 0 }; edit_text += narrow(c); }
            redraw();
        }
        return 0;
    case WM_MOUSEMOVE: {
        const float x = to_dip(GET_X_LPARAM(l)), y = to_dip(GET_Y_LPARAM(l));
        if (ov.type == Overlay::CONFIRM) { for (int k = 0; k < 2; k++) if (ov.btn[k].in(x, y) && ov.focus != k) { ov.focus = k; redraw(); } return 0; }
        if (ov.type != Overlay::NONE) return 0;
        const int i = hit_item(x, y);
        if (i >= 0 && i != hover) { hover = i; if (focus != i) { focus = i; editing = false; follow_focus = false; } redraw(); }
        if (i < 0) hover = -1;
        return 0; }
    case WM_LBUTTONUP: {
        if (s_swallow_up) { s_swallow_up = false; return 0; }   // the press was a binding
        const float x = to_dip(GET_X_LPARAM(l)), y = to_dip(GET_Y_LPARAM(l));
        if (ov.type == Overlay::PROGRESS) { if (ov.btn[0].in(x, y)) prog->cancel = true; return 0; }
        if (ov.type == Overlay::MESSAGE) { if (ov.btn[0].in(x, y)) overlay_key(VK_RETURN); return 0; }
        if (ov.type == Overlay::CONFIRM) {
            for (int k = 0; k < 2; k++) if (ov.btn[k].in(x, y)) { ov.focus = k; overlay_key(VK_RETURN); }
            return 0;
        }
        if (const int k = hit_side(x, y); k >= 0) { switch_game(k); return 0; }
        const int i = hit_item(x, y);
        if (i < 0) return 0;
        focus = i;
        Item& it = scr.items[i];
        if (it.kind == K_OPTION && it.change) { change(+1); return 0; }   // a click steps to the next value
        activate();
        return 0; }
    case WM_RBUTTONUP: if (s_swallow_up) { s_swallow_up = false; return 0; } if (ov.type == Overlay::NONE) go_back(); return 0;
    case WM_MBUTTONUP: case WM_XBUTTONUP: s_swallow_up = false; break;
    case WM_MOUSEWHEEL:
        if (ov.type == Overlay::CAPTURE) { capture_done(GET_WHEEL_DELTA_WPARAM(w) > 0 ? "WheelUp" : "WheelDown"); return 0; }
        if (ov.type == Overlay::NONE) {   // layout() keeps it within the list
            follow_focus = false; hover = -1;
            scroll_to -= GET_WHEEL_DELTA_WPARAM(w) / 120.0f * 90.0f; if (scroll_to < 0) scroll_to = 0; redraw();
        }
        return 0;
#ifdef _WIN32
    case WM_APP_PAD:   // from the controller thread
        if (w == PAD_DEVICE) { pad_set_kind((int)l); if (pad_kind < 0) pad_dir = 0; }
        else if (w == PAD_BUTTON) pad_input((int)l, -1);
        else if (w == PAD_TRIGGER) pad_input(-1, (int)l);
        return 0;
#endif
    case WM_APP_TASK: {
        std::string* r = (std::string*)l;
        if (worker.joinable()) worker.join();
        delete prog; prog = nullptr;
        ov.type = Overlay::NONE;
        auto fn = std::move(task_done); task_done = nullptr;
        if (fn) fn(*r); else refresh();
        delete r;
        redraw();
        return 0; }
    case WM_APP_GAME_EXIT: game_exited((DWORD)w); return 0;
    case WM_APP_GAME_NEXT: if (game_proc) CloseHandle(game_proc); game_proc = (HANDLE)l; return 0;   // Tools of Destruction restarted itself
    case WM_APP_UPDATE: {
        ReleaseInfo* rel = (ReleaseInfo*)l;
        remember_release(*rel);
        delete rel;
        if (!prog && (scr.title == S->prof->name || scr.title == "Updates" || scr.title == "More")) refresh();
        /* A newer release: ask straight away whether to download it (once a session, not over a job or the game). */
        /* The 1.20 repair asks by itself once a release (a release without a 1.20 build would ask every
         * start); Updates keeps offering it. */
        const bool finish_now = g_update_ready && Store::compare_versions(g_rel.tag, R->installed_release(kLauncherVersion)) == 0;
        /* A game with no build at all (the launcher updated from did not know it, or it never had one): asked
         * once a release, like the 1.20 repair, so a player without the game is not asked every start; that
         * game's screen and Updates keep offering it. An older build is asked about every start. */
        const std::vector<std::string> none = games_missing(g_rel.tag), older = games_behind(g_rel.tag);
        const bool missing_only = finish_now && older.empty() && !none.empty();
        const bool u120_only = finish_now && older.empty() && none.empty();
        if (g_update_ready && !g_update_asked && !prog && !game_proc && !g_rel.url.empty() &&
            !(u120_only && R->ini.get("u120_finish_offered", "") == g_rel.tag) &&
            !(missing_only && R->ini.get("games_finish_offered", "") == g_rel.tag + "|" + and_list(none))) {
            g_update_asked = true;
            const ReleaseInfo r = g_rel;
            const bool finish = finish_now;
            const bool finish_u120 = u120_only;
            if (finish_u120) ini_put("u120_finish_offered", r.tag);
            if (missing_only) ini_put("games_finish_offered", r.tag + "|" + and_list(none));
            confirm(finish ? "Finish the update: " + r.name : "Update available: " + r.name,
                    (finish ? std::string(missing_only ? "The launcher you updated from did not install " : "The launcher you updated from could not install ") +
                              (finish_u120 ? "the update 1.20 build" : missing_only ? and_list(none) :
                               "the new build of " + and_list(older)) + ". Download " + r.name +
                              " once more to put it in.\n\n" : std::string()) +
                    (r.notes.empty() ? std::string() : r.notes + "\n\n") + "Download it now" + (r.size ? " (" + format_size(r.size) + ")" : std::string()) +
                    "? You confirm again before anything is installed; your saves are backed up first.",
                    "Download", [r] { download_update(r); });
        }
        return 0; }
    case WM_CLOSE:
        if (prog) { prog->cancel = true; return 0; }   // let the job stop first
        DestroyWindow(h);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

#ifdef _WIN32
// ---- one launcher at a time ---------------------------------------------------------------------
// Another launcher is running: bring its window to the front, without ever waiting on it. Until
// 1.3 this was ShowWindow on its window, which waits for that window's thread: behind a launcher
// stuck before its window showed, every later start waited forever too (a player, 1.3: ten
// "RACiT Launcher" background processes, no window, until a restart). Each window of the class
// gets half a second to answer; one still starting gets up to ten seconds in all.
static bool front_other_launcher()
{
    for (int t = 0; t < 20; t++) {
        bool any = false;
        for (HWND o = FindWindowExW(nullptr, nullptr, L"RaCACiTLauncher", nullptr); o; o = FindWindowExW(nullptr, o, L"RaCACiTLauncher", nullptr)) {
            any = true;
            DWORD_PTR r = 0;
            if (SendMessageTimeoutW(o, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 500, &r)) {
                ShowWindowAsync(o, IsIconic(o) || !IsWindowVisible(o) ? SW_RESTORE : SW_SHOW);
                SetForegroundWindow(o);
                return true;
            }
        }
        if (!any) Sleep(500);   // no window yet: still starting
    }
    return false;
}

// The other launcher processes (the same file name as this one).
static std::vector<DWORD> other_launchers()
{
    std::vector<DWORD> v;
    wchar_t me[MAX_PATH]; GetModuleFileNameW(nullptr, me, MAX_PATH);
    const std::wstring name = fs::path(me).filename().wstring();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return v;
    PROCESSENTRY32W pe{}; pe.dwSize = sizeof pe;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (pe.th32ProcessID != GetCurrentProcessId() && _wcsicmp(pe.szExeFile, name.c_str()) == 0) v.push_back(pe.th32ProcessID);
    CloseHandle(snap);
    return v;
}

// A launcher already holds the single-instance lock. True: carry on starting (the stuck ones
// were closed); false: quit (the other one is in front now, or the player said no).
static bool take_over_from_stuck_launcher(HANDLE mtx)
{
    if (front_other_launcher()) return false;
    // One start asks; starts clicked meanwhile just quit.
    HANDLE asking = CreateMutexW(nullptr, TRUE, L"RaCACiT-Launcher-asking");
    if (!asking || GetLastError() == ERROR_ALREADY_EXISTS) { if (asking) CloseHandle(asking); return false; }
    const auto pids = other_launchers();
    std::wstring text = L"RACiT Launcher is already running, but its window has not answered for ten seconds";
    text += pids.size() > 1 ? L" (" + std::to_wstring(pids.size()) + L" copies are open)." : L".";
    text += L"\n\nClose it and start the launcher again?";
    const int a = MessageBoxW(nullptr, text.c_str(), L"RACiT Launcher", MB_YESNO | MB_ICONWARNING | MB_SETFOREGROUND);
    if (a != IDYES) { CloseHandle(asking); return false; }
    for (DWORD pid : pids)
        if (HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid)) {
            TerminateProcess(h, 1);
            WaitForSingleObject(h, 3000);
            CloseHandle(h);
        }
    // The lock is this launcher's once the stuck one is gone (abandoned); one that cannot go
    // (stuck in a driver) keeps it, and this launcher runs beside it.
    WaitForSingleObject(mtx, 3000);
    CloseHandle(asking);
    return true;
}

// ---- a game's shortcut: --play <game> --------------------------------------------------------------
static const GameProfile* const kProfiles[kGames] = { &kRacitProfile, &kNexusProfile, &kTodProfile, &kQfbProfile };   // as g_games
static fs::path game_folder(int k) { return kProfiles[k]->folder[0] ? exe_dir() / kProfiles[k]->folder : exe_dir(); }

// The game named by --play on the command line (its key: racit, nexus, tod, qfb), or -1.
static int play_argument()
{
    int n = 0, k = -1;
    wchar_t** a = CommandLineToArgvW(GetCommandLineW(), &n);
    for (int i = 1; a && i + 1 < n; i++)
        if (wcscmp(a[i], L"--play") == 0)
            for (int j = 0; j < kGames; j++) if (_wcsicmp(a[i + 1], widen(kProfiles[j]->key).c_str()) == 0) k = j;
    LocalFree(a);
    return k;
}

static fs::path process_image(DWORD pid)
{
    fs::path p;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        std::wstring b(1024, L'\0'); DWORD n = (DWORD)b.size();
        if (QueryFullProcessImageNameW(h, 0, b.data(), &n)) p = b.substr(0, n);
        CloseHandle(h);
    }
    return p;
}

// This launcher folder's game that is running now, whoever started it: its index and process, or -1.
static int running_game(DWORD* pid)
{
    std::wstring dirs[kGames];
    for (int k = 0; k < kGames; k++) dirs[k] = widen(lower(u8(game_folder(k) / L"builds"))) + L"\\";
    int found = -1;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    PROCESSENTRY32W e{}; e.dwSize = sizeof e;
    for (BOOL ok = Process32FirstW(snap, &e); ok && found < 0; ok = Process32NextW(snap, &e)) {
        const std::wstring img = widen(lower(u8(process_image(e.th32ProcessID))));
        for (int k = 0; k < kGames && !img.empty(); k++) if (img.rfind(dirs[k], 0) == 0) { found = k; *pid = e.th32ProcessID; }
    }
    CloseHandle(snap);
    return found;
}

static void front_game(DWORD pid)
{
    struct Find { DWORD pid; HWND w; } f = { pid, nullptr };
    EnumWindows([](HWND w, LPARAM l) -> BOOL {
        auto* q = (Find*)l; DWORD p = 0;
        GetWindowThreadProcessId(w, &p);
        if (p != q->pid || !IsWindowVisible(w) || GetWindow(w, GW_OWNER) || GetWindowTextLengthW(w) == 0) return TRUE;
        q->w = w; return FALSE;
    }, (LPARAM)&f);
    if (!f.w) return;
    if (IsIconic(f.w)) ShowWindowAsync(f.w, SW_RESTORE);
    SetForegroundWindow(f.w);
}

// What each shortcut start did: data\shortcut_starts.txt (there is no window to see it in). Kept small.
static void shortcut_note(const std::string& what)
{
    const fs::path p = exe_dir() / L"data" / L"shortcut_starts.txt";
    std::error_code ec;
    if (fs::file_size(p, ec) > 64 * 1024 && !ec) fs::remove(p, ec);
    if (FILE* f = _wfopen(p.c_str(), L"ab")) {
        SYSTEMTIME t; GetLocalTime(&t);
        fprintf(f, "%s.%03d  %5lu  %s\r\n", stamp_now().c_str(), t.wMilliseconds, GetCurrentProcessId(), what.c_str());
        fclose(f);
    }
}

// This folder's launcher is open: it starts the game itself. False: none is, or it does not answer.
static bool hand_to_launcher(int k)
{
    for (HWND o = FindWindowExW(nullptr, nullptr, L"RaCACiTLauncher", nullptr); o; o = FindWindowExW(nullptr, o, L"RaCACiTLauncher", nullptr)) {
        DWORD pid = 0; GetWindowThreadProcessId(o, &pid);
        if (_wcsicmp(process_image(pid).c_str(), exe_path().c_str()) != 0) continue;   // another RACiT folder's
        AllowSetForegroundWindow(ASFW_ANY);
        DWORD_PTR r = 0;
        const bool taken = SendMessageTimeoutW(o, play_message(), (WPARAM)k, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 3000, &r) && r == 1;
        shortcut_note(std::string(kProfiles[k]->key) + (taken ? ": given to the open launcher" : ": the open launcher does not answer"));
        if (taken) return true;
    }
    return false;
}

// Plays game k with no launcher window, by Play's own way (Store::launch), and stays until it ends: Steam counts the
// session by this process, and the log is collected as after Play. True: done. False: the launcher opens on that game
// with *title and *text (it did not start), or with *ended as its last session (it crashed).
static bool shortcut_play(int k, std::string* title, std::string* text, std::string* ended)
{
    // One start at a time in this folder: a second double click while the first one is still backing up the saves.
    std::wstring name = widen(lower(u8(exe_dir())));
    for (auto& c : name) if (c == L'\\') c = L'/';
    HANDLE one = CreateMutexW(nullptr, TRUE, (L"RaCACiT-play " + name.substr(name.size() > 200 ? name.size() - 200 : 0)).c_str());
    const bool first = one && GetLastError() != ERROR_ALREADY_EXISTS;
    struct Close { HANDLE h; ~Close() { if (h) CloseHandle(h); } } closes{ one };
    DWORD pid = 0;
    const int running = running_game(&pid);
    if (running == k) { shortcut_note(std::string(kProfiles[k]->key) + ": runs already, process " + std::to_string(pid)); front_game(pid); return true; }
    if (running >= 0) {
        shortcut_note(std::string(kProfiles[k]->key) + ": " + kProfiles[running]->key + " is running, process " + std::to_string(pid));
        *title = "One at a time";
        *text = std::string(kProfiles[running]->name) + " is running. Close it first, then start " + kProfiles[k]->name + ".";
        MessageBoxW(nullptr, widen(*text).c_str(), widen(kProfiles[k]->name).c_str(), MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
        return true;
    }
    if (!first) { shortcut_note(std::string(kProfiles[k]->key) + ": another start is on its way"); return true; }

    Store s(game_folder(k), kProfiles[k]);
    g_prof = kProfiles[k];
    void* h = nullptr;
    const std::string r = s.launch(&h);
    shortcut_note(std::string(kProfiles[k]->key) + (r.empty() ? ": started, process " + std::to_string(GetProcessId((HANDLE)h)) : ": not started: " + r));
    if (!r.empty()) { *title = "Cannot start"; *text = r; return false; }
    AllowSetForegroundWindow(GetProcessId((HANDLE)h));
    const ULONGLONG t = GetTickCount64();
    const fs::path relaunch = k == 2 && !s.launched_dir.empty() ? s.launched_dir / L"teleport_pid.txt" : fs::path();
    HANDLE cur = (HANDLE)h;
    for (;;) {
        WaitForSingleObject(cur, INFINITE);
        HANDLE next = relaunch.empty() ? nullptr : tod_successor(relaunch, cur);
        if (!next) break;
        CloseHandle(cur); cur = next;
    }
    DWORD code = 0; GetExitCodeProcess(cur, &code); CloseHandle(cur);
    s.collect_log();
    char hx[16]; snprintf(hx, sizeof hx, "0x%08lX", (unsigned long)code);
    shortcut_note(std::string(kProfiles[k]->key) + ": ended after " + format_duration((GetTickCount64() - t) / 1000) + ", code " + hx);
    if (code < 0xC0000000u) return true;
    *ended = session_text((GetTickCount64() - t) / 1000, code);
    return false;
}

// A game is running already (a shortcut's, or one that outlived the launcher that started it): it is this launcher's too.
static bool adopt_running_game()
{
    DWORD pid = 0;
    const int k = running_game(&pid);
    HANDLE h = k < 0 ? nullptr : OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pid);
    if (!h) return false;
    S = g_games[k]; g_prof = S->prof;
    FILETIME made{}, a, b, c, now;
    GetSystemTimeAsFileTime(&now);
    game_start = GetTickCount64();
    if (GetProcessTimes(h, &made, &a, &b, &c)) {
        const ULONGLONG t1 = (ULONGLONG)now.dwHighDateTime << 32 | now.dwLowDateTime, t2 = (ULONGLONG)made.dwHighDateTime << 32 | made.dwLowDateTime;
        if (t1 > t2) game_start -= std::min(game_start, (t1 - t2) / 10000);
    }
    pad_want = false;   // the controller is the game's
    follow_game(h, k == 2 ? process_image(pid).parent_path() / L"teleport_pid.txt" : fs::path());
    return true;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show)
{
    // An update tries a new launcher this way before it replaces the running one.
    if (wcsstr(GetCommandLineW(), L" --self-test")) return 0;
    // A game's shortcut: nothing of the launcher shows, unless the game did not start.
    const int shortcut = play_argument();
    std::string said_title, said_text;
    if (shortcut >= 0 && (hand_to_launcher(shortcut) || shortcut_play(shortcut, &said_title, &said_text, &last_session))) return 0;
    // One launcher at a time.
    HANDLE mtx = getenv("RACACIT_LAUNCHER_SCRIPT") ? nullptr : CreateMutexW(nullptr, TRUE, L"RaCACiT-Launcher-single");   /* scripted test runs: any number */
    const bool took_over = mtx && GetLastError() == ERROR_ALREADY_EXISTS;
    if (took_over && !take_over_from_stuck_launcher(mtx)) return 0;
    if (!getenv("RACACIT_LAUNCHER_SCRIPT")) {   // test runs leave the player's file alone
        std::error_code ec;
        const fs::path d = exe_dir() / L"data";
        fs::create_directories(d, ec);
        if (took_over) fs::rename(d / L"launcher_start.txt", d / L"launcher_start_stuck.txt", ec);   // where the stuck one stopped
        g_trace_path = (d / L"launcher_start.txt").wstring();
        fs::remove(g_trace_path, ec);
        trace(std::string("RACiT Launcher ") + kLauncherVersion + (took_over ? " starting (closed a launcher that did not answer)" : " starting"));
    }
    typedef BOOL (WINAPI *SetCtx)(DPI_AWARENESS_CONTEXT);
    if (auto f = (SetCtx)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext")) f(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    Store store(exe_dir());
    Store nexus(exe_dir() / kNexusProfile.folder, &kNexusProfile);
    Store tod(exe_dir() / kTodProfile.folder, &kTodProfile);
    Store qfb(exe_dir() / kQfbProfile.folder, &kQfbProfile);
    R = &store;
    g_games[0] = &store; g_games[1] = &nexus; g_games[2] = &tod; g_games[3] = &qfb;
    S = &store;
    trace("game folders read");
    store.clean_update_leftovers();
    // The game last on screen.
    if (store.ini.get("last_game") == kNexusProfile.key) { S = &nexus; g_prof = &kNexusProfile; }
    else if (store.ini.get("last_game") == kTodProfile.key) { S = &tod; g_prof = &kTodProfile; }
    else if (store.ini.get("last_game") == kQfbProfile.key) { S = &qfb; g_prof = &kQfbProfile; }
    if (shortcut >= 0) { S = g_games[shortcut]; g_prof = S->prof; }

    WNDCLASSEXW wc{}; wc.cbSize = sizeof wc; wc.lpfnWndProc = wndproc; wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.lpszClassName = L"RaCACiTLauncher";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)); wc.hIconSm = wc.hIcon;
    RegisterClassExW(&wc);
    const UINT dpi = GetDpiForSystem();
    const int ww = MulDiv(1280, dpi, 96), wh = MulDiv(800, dpi, 96);
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, widen(S->prof->full_name).c_str(), WS_OVERLAPPEDWINDOW,
                             wa.left + std::max(0, (int)(wa.right - wa.left - ww) / 2), wa.top + std::max(0, (int)(wa.bottom - wa.top - wh) / 2),
                             std::min(ww, (int)(wa.right - wa.left)), std::min(wh, (int)(wa.bottom - wa.top)), nullptr, nullptr, inst, nullptr);
    trace(g_hwnd ? "window made" : "no window");
    if (!g_hwnd || !g.init(g_hwnd)) { MessageBoxW(nullptr, L"Direct2D is not available.", L"RACiT Launcher", MB_ICONERROR); return 1; }
    trace("graphics ready");
    if (adopt_running_game()) trace("a game is running");

    pad_th = CreateThread(nullptr, 0, pad_thread, nullptr, 0, nullptr);   // the controller, on its own thread

    if (!S->art_current()) { trace("art"); S->refresh_art(); }   // art from before 0.4, or left by another disc (assets/art_source.txt)
    set_screen(home);
    if (!S->game().ok) set_screen(import_screen);   // first run: where the game comes from
    if (!said_text.empty()) message(said_title, said_text);   // a shortcut's game did not start
    trace("screen built");
    ShowWindow(g_hwnd, show == SW_HIDE ? SW_SHOWNORMAL : show);
    trace("window shown");
    SetTimer(g_hwnd, TIMER_TICK, 33, nullptr);
    quiet_update_check();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }

    if (worker.joinable()) worker.join();
    pad_quit = true;   // the controller thread closes SDL; one stuck in a driver is left behind
    if (pad_th) { WaitForSingleObject(pad_th, 1500); CloseHandle(pad_th); }
    g.shutdown();
    CoUninitialize();
    if (mtx) CloseHandle(mtx);   // first: the new launcher takes it
    if (g_restart) {
        STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
        const fs::path self = exe_path();
        std::wstring cl = L"\"" + self.wstring() + L"\"";
        if (CreateProcessW(self.c_str(), cl.data(), nullptr, nullptr, FALSE, 0, nullptr, self.parent_path().c_str(), &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
        else MessageBoxW(nullptr, L"The launcher was updated. Please open it again.", L"RACiT Launcher", MB_ICONINFORMATION);
    }
    return 0;
}
#else
#include "app_mac.inc"   // macOS: main(), the SDL event loop, --snapshot
#endif
