/*
 * tod_photo.cpp -- RACiT photo mode: the state, the input, the free camera, the panel and the PNG writer.
 * See tod_photo.h. A port of RACiT's rsx_photo.c (rac-acit tools/ps3recomp/libs/video): the same options, tabs,
 * keys, buttons and limits; the panel is drawn with Dear ImGui over this port's D3D12 present instead of the
 * Vulkan overlay's quads, and the frame's border and stamp are painted into the saved picture here (GDI for the
 * stamp's text) instead of being drawn into the captured frame.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <float.h>

#include "imgui.h"
#include "rsx_d3d12_engine.h"
#include "rsx_host_mouse.h"
#include "ps3recomp/libs/codec/stb_image_write.h"   /* compiled in libs/codec/cellPngEnc.c */
#include "tod_photo.h"

extern "C" volatile int g_cellPad_input_block;          /* cellPad.c: port 0 reads idle while set */
extern "C" volatile int g_rsx_photo_hide_ui;            /* rsx_draw_engine.c: the HUD's draws left out */
extern "C" int cellPad_host_kind(uint32_t port);        /* cellPad.c: CELL_PAD_HOST_* */

namespace {

#define N_OF(a) ((int)(sizeof(a) / sizeof((a)[0])))
const float PI_F = 3.14159265f;

/* CELL_PAD_CTRL_* (cellPad.h) */
enum : uint32_t { B_SELECT = 1u << 0, B_L3 = 1u << 1, B_R3 = 1u << 2, B_START = 1u << 3, B_UP = 1u << 4, B_RIGHT = 1u << 5,
                  B_DOWN = 1u << 6, B_LEFT = 1u << 7, B_L2 = 1u << 8, B_R2 = 1u << 9, B_L1 = 1u << 10, B_R1 = 1u << 11,
                  B_TRIANGLE = 1u << 12, B_CIRCLE = 1u << 13, B_CROSS = 1u << 14, B_SQUARE = 1u << 15 };

std::recursive_mutex s_mx;
#define LOCK()   s_mx.lock()
#define UNLOCK() s_mx.unlock()

int s_enabled = -1;
std::atomic<int> s_active{ 0 };
std::atomic<int> s_cap_req{ 0 };
std::atomic<int> s_saving{ 0 };
std::atomic<int> s_look{ 0 };

ULONGLONG now_ms() { return GetTickCount64(); }
double now_s()
{
    static LARGE_INTEGER f; LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

/* What the game said about this tick (guest thread). */
struct { int allowed; char why[96]; ULONGLONG ms; } s_title;

/* The options, as the panel sets them (rsx_photo.c ph_opts). */
struct ph_opts {
    int speed;        /* 0 slow, 1 normal, 2 fast                    */
    int fov;          /* degrees; 0 = the game's, taken on opening   */
    int roll;         /* degrees                                     */
    int grid;         /* 0 off, 1 thirds, 2 centre, 3 diagonals      */
    int exposure;     /* tenths of a stop, -20..20                    */
    int dof;          /* 0 off, 1 tilt-shift, 2 radial                */
    int focus;        /* focus position, 0..100 (top to bottom)       */
    int focus_w;      /* focus width, 0..100                          */
    int blur;         /* blur strength, 0..100                        */
    int vignette, chroma, grain, sharpen;   /* 0..100                */
    int filter;       /* k_filters                                    */
    int filter_amt;   /* 0..100                                       */
    int contrast, saturation, temperature, tint;   /* -50..50 (saturation -100..100) */
    int aspect;       /* k_aspects                                    */
    int border;       /* k_borders                                    */
    int stamp;        /* 0 off, 1 RACiT, 2 date, 3 both               */
    int stamp_pos;    /* 0 bottom right, 1 bottom left, 2 top right, 3 top left */
    int time_mode;    /* 0 frozen, 1 slow motion, 2 running           */
    int hide_hero, hide_hud;
};
const ph_opts k_defaults = { 1, 0, 0, 0,  0, 0, 50, 30, 60, 0, 0, 0, 0,  0, 100, 0, 0, 0, 0,
                             0, 0, 0, 0,  0, 0, 0 };
ph_opts s_o;
bool s_opts_init;

const char* const k_filters[] = { "None", "Vivid", "Warm", "Cool", "Cinematic", "Vintage", "Sepia",
                                  "Black & white", "Noir", "Dreamy", "Retro", "Comic", "Infrared", "Neon" };
const char* const k_aspects[] = { "Screen", "2.39:1 Cinema", "1.85:1 Film", "4:3 Classic", "1:1 Square",
                                  "4:5 Portrait", "9:16 Vertical" };
const float k_aspect_val[] = { 0.0f, 2.39f, 1.85f, 4.0f / 3.0f, 1.0f, 0.8f, 9.0f / 16.0f };
const char* const k_borders[] = { "None", "Thin white", "Polaroid", "Black", "Film strip", "Gallery" };
const char* const k_speeds[] = { "Slow", "Normal", "Fast" };
const char* const k_grids[] = { "Off", "Rule of thirds", "Centre", "Diagonals" };
const char* const k_dofs[] = { "Off", "Tilt-shift", "Radial" };
const char* const k_stamps[] = { "Off", "RACiT", "Date", "RACiT and date" };
const char* const k_stamp_pos[] = { "Bottom right", "Bottom left", "Top right", "Top left" };
const char* const k_times[] = { "Frozen", "Slow motion", "Running" };
const char* const k_shown[] = { "Shown", "Hidden" };

/* The panel. */
enum { T_CAMERA, T_LENS, T_FILTERS, T_FRAME, T_SCENE, N_TABS };
const char* const k_tab_names[N_TABS] = { "Camera", "Lens", "Filters", "Frame", "Scene" };
enum { RK_SLIDER, RK_ENUM, RK_ACTION };
enum { P_TAKE = 1, P_SPEED, P_FOV, P_ROLL, P_GRID, P_RESETCAM,
       P_EXPO, P_DOF, P_FOCUS, P_FOCUSW, P_BLUR, P_VIGN, P_CHROMA, P_GRAIN, P_SHARP,
       P_FILTER, P_FAMT, P_CONTRAST, P_SAT, P_TEMP, P_TINT, P_RESETLOOK,
       P_ASPECT, P_BORDER, P_STAMP, P_STAMPPOS,
       P_TIME, P_HERO, P_HUD, P_LEAVE };
struct ph_row { int tab, id, kind; const char* label; int lo, hi, step; const char* const* names; const char* help; };
const ph_row k_prow[] = {
    { T_CAMERA, P_TAKE,     RK_ACTION, "Take photo", 0, 0, 0, NULL, "Saves the picture without this panel" },
    { T_CAMERA, P_SPEED,    RK_ENUM,   "Camera speed", 0, 2, 1, k_speeds, "How fast the camera flies" },
    { T_CAMERA, P_FOV,      RK_SLIDER, "Field of view", 10, 120, 1, NULL, "Zoom: the mouse wheel changes it too" },
    { T_CAMERA, P_ROLL,     RK_SLIDER, "Roll", -90, 90, 1, NULL, "Tilts the horizon" },
    { T_CAMERA, P_GRID,     RK_ENUM,   "Grid", 0, 3, 1, k_grids, "A composition guide (not in the photo)" },
    { T_CAMERA, P_RESETCAM, RK_ACTION, "Reset camera", 0, 0, 0, NULL, "Back to the game's view" },
    { T_LENS,   P_EXPO,     RK_SLIDER, "Exposure", -20, 20, 1, NULL, "Brighter or darker, in stops" },
    { T_LENS,   P_DOF,      RK_ENUM,   "Focus effect", 0, 2, 1, k_dofs, "Blurs what is outside the focus band" },
    { T_LENS,   P_FOCUS,    RK_SLIDER, "Focus position", 0, 100, 2, NULL, "Where the sharp band sits" },
    { T_LENS,   P_FOCUSW,   RK_SLIDER, "Focus width", 0, 100, 2, NULL, "How wide the sharp band is" },
    { T_LENS,   P_BLUR,     RK_SLIDER, "Blur strength", 0, 100, 2, NULL, "How soft the rest gets" },
    { T_LENS,   P_VIGN,     RK_SLIDER, "Vignette", 0, 100, 2, NULL, "Darkens the corners" },
    { T_LENS,   P_CHROMA,   RK_SLIDER, "Chromatic aberration", 0, 100, 2, NULL, "Colour fringes toward the edges" },
    { T_LENS,   P_GRAIN,    RK_SLIDER, "Film grain", 0, 100, 2, NULL, "Noise like film stock" },
    { T_LENS,   P_SHARP,    RK_SLIDER, "Sharpen", 0, 100, 2, NULL, "Crisper detail" },
    { T_FILTERS, P_FILTER,  RK_ENUM,   "Filter", 0, N_OF(k_filters) - 1, 1, k_filters, "A look for the whole picture" },
    { T_FILTERS, P_FAMT,    RK_SLIDER, "Filter strength", 0, 100, 2, NULL, "How much of the filter is applied" },
    { T_FILTERS, P_CONTRAST, RK_SLIDER, "Contrast", -50, 50, 1, NULL, "" },
    { T_FILTERS, P_SAT,     RK_SLIDER, "Saturation", -100, 100, 2, NULL, "-100 is black and white" },
    { T_FILTERS, P_TEMP,    RK_SLIDER, "Temperature", -50, 50, 1, NULL, "Cooler (blue) or warmer (orange)" },
    { T_FILTERS, P_TINT,    RK_SLIDER, "Tint", -50, 50, 1, NULL, "Green or magenta" },
    { T_FILTERS, P_RESETLOOK, RK_ACTION, "Reset lens and filters", 0, 0, 0, NULL, "Every Lens and Filters option back" },
    { T_FRAME,  P_ASPECT,   RK_ENUM,   "Aspect ratio", 0, N_OF(k_aspects) - 1, 1, k_aspects, "The photo is cropped to it" },
    { T_FRAME,  P_BORDER,   RK_ENUM,   "Border", 0, N_OF(k_borders) - 1, 1, k_borders, "A frame around the picture" },
    { T_FRAME,  P_STAMP,    RK_ENUM,   "Stamp", 0, 3, 1, k_stamps, "The game's name and the date" },
    { T_FRAME,  P_STAMPPOS, RK_ENUM,   "Stamp corner", 0, 3, 1, k_stamp_pos, "" },
    { T_SCENE,  P_TIME,     RK_ENUM,   "Time", 0, 2, 1, k_times, "The world stopped, slowed or running" },
    { T_SCENE,  P_HERO,     RK_ENUM,   "Ratchet", 0, 1, 1, k_shown, "Hide the player to shoot the scenery" },
    { T_SCENE,  P_LEAVE,    RK_ACTION, "Leave photo mode", 0, 0, 0, NULL, "Back to the game" },
};
const int N_PROWS = N_OF(k_prow);
int s_tab, s_sel[N_TABS], s_ui_hidden, s_last_pad, s_pad_family;   /* s_last_pad: the footer names pad buttons */
ULONGLONG s_hidden_ms;

/* Input for the free camera (window and guest threads write, the camera hook reads; under the lock). */
enum { KB_W = 1, KB_A = 2, KB_S = 4, KB_D = 8, KB_Q = 16, KB_E = 32, KB_SHIFT = 64, KB_CTRL = 128,
       KB_Z = 256, KB_X = 512 };
struct { unsigned keys; int lx, ly, rx, ry, lt, rt, l3; int mdx, mdy, wheel; } s_in;
unsigned s_script_keys; ULONGLONG s_script_keys_until;

/* The free camera (guest thread; shown values under the lock). */
struct {
    int init, fov_init;
    float pos[3], start[3], yaw, pitch;
    float game_fov;
    double last;
    ULONGLONG view_ms;   /* the game's last tod_photo_view (0: never since opening) */
    ULONGLONG open_ms;
} s_cam;

/* Toast, flash. */
ULONGLONG s_flash_ms;
char s_toast[260]; ULONGLONG s_toast_ms;
/* Layout seen by the mouse: the panel's rows and tabs (window pixels). */
struct { int x0, x1, rows_y0[16], rows_y1[16], row_idx[16], n, val_x0; int tab_x0[N_TABS], tab_x1[N_TABS], tab_y0, tab_y1; int px0, py0, px1, py1; } s_hit;
/* The view and crop from the last pass (window pixels). */
int s_view[4], s_crop[4];

void toast(const char* msg)
{
    LOCK(); snprintf(s_toast, sizeof s_toast, "%s", msg); s_toast_ms = now_ms(); UNLOCK();
    fprintf(stderr, "[photo] %s\n", msg);
}

int title_allows(char* why, size_t n)
{
    LOCK();
    const int fresh = s_title.ms && now_ms() - s_title.ms < 750;
    const int ok = fresh && s_title.allowed;
    if (why) snprintf(why, n, "%s", !s_title.ms ? "the game has not started yet"
                                    : !fresh ? "the game is loading" : s_title.why);
    UNLOCK();
    return ok;
}

float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
float stick(int v)
{
    const float f = (float)v / 32767.0f, dz = 0.16f;
    if (fabsf(f) < dz) return 0.0f;
    const float s = (fabsf(f) - dz) / (1.0f - dz);
    return (f < 0 ? -s : s) * fabsf(s);
}

void look_off()
{
    if (s_look.exchange(0)) rsx_host_mouse_capture(0);
}

void opts_reset_look()
{
    s_o.exposure = k_defaults.exposure; s_o.dof = k_defaults.dof; s_o.focus = k_defaults.focus;
    s_o.focus_w = k_defaults.focus_w; s_o.blur = k_defaults.blur; s_o.vignette = k_defaults.vignette;
    s_o.chroma = k_defaults.chroma; s_o.grain = k_defaults.grain; s_o.sharpen = k_defaults.sharpen;
    s_o.filter = k_defaults.filter; s_o.filter_amt = k_defaults.filter_amt; s_o.contrast = k_defaults.contrast;
    s_o.saturation = k_defaults.saturation; s_o.temperature = k_defaults.temperature; s_o.tint = k_defaults.tint;
}

int* opt_ptr(ph_opts* o, int id)
{
    switch (id) {
    case P_SPEED: return &o->speed;     case P_FOV: return &o->fov;        case P_ROLL: return &o->roll;
    case P_GRID: return &o->grid;       case P_EXPO: return &o->exposure;  case P_DOF: return &o->dof;
    case P_FOCUS: return &o->focus;     case P_FOCUSW: return &o->focus_w; case P_BLUR: return &o->blur;
    case P_VIGN: return &o->vignette;   case P_CHROMA: return &o->chroma;  case P_GRAIN: return &o->grain;
    case P_SHARP: return &o->sharpen;   case P_FILTER: return &o->filter;  case P_FAMT: return &o->filter_amt;
    case P_CONTRAST: return &o->contrast; case P_SAT: return &o->saturation; case P_TEMP: return &o->temperature;
    case P_TINT: return &o->tint;       case P_ASPECT: return &o->aspect;  case P_BORDER: return &o->border;
    case P_STAMP: return &o->stamp;     case P_STAMPPOS: return &o->stamp_pos; case P_TIME: return &o->time_mode;
    case P_HERO: return &o->hide_hero;  case P_HUD: return &o->hide_hud;
    default: return NULL;
    }
}
int opt_default(int id)
{
    ph_opts d = k_defaults;
    LOCK(); const float gf = s_cam.game_fov; UNLOCK();
    if (id == P_FOV) return (int)(gf + 0.5f);
    const int* p = opt_ptr(&d, id);
    return p ? *p : 0;
}

/* The rows of tab `t`: indexes into k_prow. */
int tab_rows(int t, int* idx, int cap)
{
    int n = 0;
    for (int i = 0; i < N_PROWS && n < cap; i++) if (k_prow[i].tab == t) idx[n++] = i;
    return n;
}
const ph_row* sel_row()
{
    int idx[16]; const int n = tab_rows(s_tab, idx, 16);
    if (!n) return NULL;
    if (s_sel[s_tab] < 0) s_sel[s_tab] = 0;
    if (s_sel[s_tab] >= n) s_sel[s_tab] = n - 1;
    return &k_prow[idx[s_sel[s_tab]]];
}

void request_capture()
{
    if (s_saving.load() > 2) { toast("Still saving the last photos..."); return; }
    s_cap_req.store(1);
}

void reset_camera() { LOCK(); s_cam.init = 0; s_o.roll = 0; s_o.fov = (int)(s_cam.game_fov + 0.5f); UNLOCK(); }

/* Step the selected row (dir -1 / +1); `enter`: Enter / Cross on it. */
void row_step(const ph_row* r, int dir, int enter)
{
    if (!r) return;
    if (r->kind == RK_ACTION) {
        if (!enter) return;
        switch (r->id) {
        case P_TAKE: request_capture(); break;
        case P_RESETCAM: reset_camera(); break;
        case P_RESETLOOK: LOCK(); opts_reset_look(); UNLOCK(); break;
        case P_LEAVE: tod_photo_open(0, "Leave photo mode"); break;
        default: break;
        }
        return;
    }
    if (enter && r->kind == RK_SLIDER) return;
    LOCK();
    int* p = opt_ptr(&s_o, r->id);
    if (p) {
        if (r->kind == RK_ENUM) { const int n = r->hi - r->lo + 1; *p = r->lo + (((*p - r->lo) + (dir ? dir : 1)) % n + n) % n; }
        else { *p += dir * r->step; if (*p < r->lo) *p = r->lo; if (*p > r->hi) *p = r->hi; }
    }
    UNLOCK();
}

void move_row(int d)
{
    int idx[16]; const int n = tab_rows(s_tab, idx, 16);
    if (n) s_sel[s_tab] = ((s_sel[s_tab] + d) % n + n) % n;
}
void set_tab(int t) { s_tab = ((t % N_TABS) + N_TABS) % N_TABS; }

unsigned key_bit(WPARAM k)
{
    switch (k) {
    case 'W': return KB_W; case 'A': return KB_A; case 'S': return KB_S; case 'D': return KB_D;
    case 'Q': return KB_Q; case 'E': return KB_E; case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return KB_SHIFT;
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return KB_CTRL; case 'Z': return KB_Z; case 'X': return KB_X;
    default: return 0;
    }
}

/* A row or tab under the mouse (window pixels). */
int mouse_hit(int x, int y, int* tab, int* row, int* on_value)
{
    LOCK();
    int t = -1, r = -1;
    if (y >= s_hit.tab_y0 && y < s_hit.tab_y1)
        for (int k = 0; k < N_TABS; k++) if (x >= s_hit.tab_x0[k] && x < s_hit.tab_x1[k]) t = k;
    if (x >= s_hit.x0 && x < s_hit.x1)
        for (int i = 0; i < s_hit.n; i++) if (y >= s_hit.rows_y0[i] && y < s_hit.rows_y1[i]) r = s_hit.row_idx[i];
    if (on_value) *on_value = x >= s_hit.val_x0 ? (x >= (s_hit.val_x0 + s_hit.x1) / 2 ? 1 : -1) : 0;
    const int in_panel = x >= s_hit.px0 && x < s_hit.px1 && y >= s_hit.py0 && y < s_hit.py1;
    UNLOCK();
    *tab = t; *row = r;
    return in_panel && !s_ui_hidden;
}

/* ---- the test script (TOD_PHOTO_SCRIPT, agent runs) ------------------------------------------------------------
 * "<seconds> <command>;..." -- the seconds count from the first tick photo mode is allowed. Commands: open, close,
 * shot, hide (the panel), reset, tab <n>, hold <keys> <ms> (keys of wasdqezx, as held on the keyboard),
 * look <dx> <dy> (mouse counts), set <option> <value> (the names below). */
struct ScriptStep { double t; std::string c; };
std::vector<ScriptStep> s_script;
bool s_script_init;
double s_script_t0;
void script_init()
{
    s_script_init = true;
    const char* e = getenv("TOD_PHOTO_SCRIPT");
    if (!e || !*e) return;
    std::string s = e; size_t pos = 0;
    while (pos < s.size()) {
        size_t c = s.find(';', pos); if (c == std::string::npos) c = s.size();
        const std::string item = s.substr(pos, c - pos); pos = c + 1;
        char* end = NULL; const double t = strtod(item.c_str(), &end);
        if (end == item.c_str()) continue;
        while (*end == ' ') end++;
        s_script.push_back({ t, end });
    }
    fprintf(stderr, "[photo] test script: %zu steps\n", s_script.size());
}
int opt_by_name(const char* n)
{
    static const struct { const char* n; int id; } k[] = {
        { "speed", P_SPEED }, { "fov", P_FOV }, { "roll", P_ROLL }, { "grid", P_GRID }, { "exposure", P_EXPO }, { "dof", P_DOF },
        { "focus", P_FOCUS }, { "focus_w", P_FOCUSW }, { "blur", P_BLUR }, { "vignette", P_VIGN }, { "chroma", P_CHROMA },
        { "grain", P_GRAIN }, { "sharpen", P_SHARP }, { "filter", P_FILTER }, { "filter_amt", P_FAMT }, { "contrast", P_CONTRAST },
        { "saturation", P_SAT }, { "temperature", P_TEMP }, { "tint", P_TINT }, { "aspect", P_ASPECT }, { "border", P_BORDER },
        { "stamp", P_STAMP }, { "stamp_pos", P_STAMPPOS }, { "time", P_TIME }, { "hero", P_HERO } };
    for (auto& x : k) if (!strcmp(x.n, n)) return x.id;
    return 0;
}
void script_run(const std::string& c)
{
    fprintf(stderr, "[photo] script: %s\n", c.c_str());
    char a[32] = "", b[64] = "", d[32] = "";
    sscanf(c.c_str(), "%31s %63s %31s", a, b, d);
    if (!strcmp(a, "open")) tod_photo_open(1, "test script");
    else if (!strcmp(a, "close")) tod_photo_open(0, "test script");
    else if (!strcmp(a, "shot")) request_capture();
    else if (!strcmp(a, "hide")) { s_ui_hidden = !s_ui_hidden; s_hidden_ms = now_ms(); }
    else if (!strcmp(a, "reset")) reset_camera();
    else if (!strcmp(a, "tab")) set_tab(atoi(b));
    else if (!strcmp(a, "hold")) {
        unsigned bits = 0;
        for (const char* p = b; *p; p++) bits |= key_bit((WPARAM)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p));
        LOCK(); s_script_keys = bits; s_script_keys_until = now_ms() + (ULONGLONG)atoi(d); UNLOCK();
    }
    else if (!strcmp(a, "look")) { LOCK(); s_in.mdx += atoi(b); s_in.mdy += atoi(d); UNLOCK(); }
    else if (!strcmp(a, "set")) {
        const int id = opt_by_name(b);
        LOCK(); int* p = opt_ptr(&s_o, id); if (p) *p = atoi(d); UNLOCK();
        if (!p) fprintf(stderr, "[photo] script: no option '%s'\n", b);
    }
}

/* ---- the frame's decorations (rsx_photo.c decorations): on the screen and in the saved picture ------------------ */
struct Painter {
    virtual void rect(float x0, float y0, float x1, float y1, uint32_t c) = 0;   /* c = 0xAABBGGRR */
    virtual void text(float x, float y, const char* s, uint32_t c) = 0;          /* top-left, one line of lh */
    virtual float tw(const char* s) = 0;
    float lh = 16.0f;
    virtual ~Painter() {}
};
uint32_t rgba(int r, int g, int b, int a) { return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24); }

void local_tm(struct tm* out) { const time_t t = time(NULL); localtime_s(out, &t); }

/* The decorations the photo holds: border and stamp, inside the crop c (x, y, w, h). */
void decorations(Painter& o, const ph_opts& op, const float c[4])
{
    const float x0 = c[0], y0 = c[1], x1 = c[0] + c[2], y1 = c[1] + c[3];
    const float m = fminf(c[2], c[3]);
    const uint32_t white = rgba(244, 241, 234, 255), black = rgba(8, 8, 10, 255);
    float sx0 = x0, sy0 = y0, sx1 = x1, sy1 = y1;   /* the picture's area left inside the border (the stamp goes there) */
    int stamp_dark = 0;
    switch (op.border) {
    case 1: {   /* thin white line, inset */
        const float in = m * 0.035f, th = fmaxf(2.0f, m * 0.006f);
        o.rect(x0 + in, y0 + in, x1 - in, y0 + in + th, white); o.rect(x0 + in, y1 - in - th, x1 - in, y1 - in, white);
        o.rect(x0 + in, y0 + in, x0 + in + th, y1 - in, white); o.rect(x1 - in - th, y0 + in, x1 - in, y1 - in, white);
        sx0 += in; sy0 += in; sx1 -= in; sy1 -= in;
        break; }
    case 2: {   /* polaroid: white margins, a deep one below */
        const float s = m * 0.045f, b = m * 0.16f;
        o.rect(x0, y0, x1, y0 + s, white); o.rect(x0, y1 - b, x1, y1, white);
        o.rect(x0, y0 + s, x0 + s, y1 - b, white); o.rect(x1 - s, y0 + s, x1, y1 - b, white);
        sx0 = x0; sx1 = x1; sy0 = y1 - b; sy1 = y1; stamp_dark = 1;
        break; }
    case 3: {   /* black mat */
        const float s = m * 0.04f;
        o.rect(x0, y0, x1, y0 + s, black); o.rect(x0, y1 - s, x1, y1, black);
        o.rect(x0, y0 + s, x0 + s, y1 - s, black); o.rect(x1 - s, y0 + s, x1, y1 - s, black);
        sx0 += s; sy0 += s; sx1 -= s; sy1 -= s;
        break; }
    case 4: {   /* film strip: black bands with sprocket holes, and the edge print */
        const float band = m * 0.11f, hole_h = band * 0.36f, hole_w = band * 0.26f, pitch = band * 0.52f;
        o.rect(x0, y0, x1, y0 + band, black); o.rect(x0, y1 - band, x1, y1, black);
        for (float x = x0 + pitch * 0.4f; x + hole_w < x1; x += pitch) {
            o.rect(x, y0 + band * 0.32f, x + hole_w, y0 + band * 0.32f + hole_h, rgba(214, 208, 196, 255));
            o.rect(x, y1 - band * 0.32f - hole_h, x + hole_w, y1 - band * 0.32f, rgba(214, 208, 196, 255));
        }
        o.text(x0 + m * 0.03f, y0 + band + o.lh * 0.15f, "RACiT 400   >  24", rgba(255, 150, 40, 200));
        sy0 += band; sy1 -= band;
        break; }
    case 5: {   /* gallery: wide white mat and a thin dark line */
        const float s = m * 0.07f, th = fmaxf(1.5f, m * 0.003f);
        o.rect(x0, y0, x1, y0 + s, white); o.rect(x0, y1 - s, x1, y1, white);
        o.rect(x0, y0 + s, x0 + s, y1 - s, white); o.rect(x1 - s, y0 + s, x1, y1 - s, white);
        const uint32_t ln = rgba(60, 58, 54, 255);
        o.rect(x0 + s - th, y0 + s - th, x1 - s + th, y0 + s, ln); o.rect(x0 + s - th, y1 - s, x1 - s + th, y1 - s + th, ln);
        o.rect(x0 + s - th, y0 + s, x0 + s, y1 - s, ln); o.rect(x1 - s, y0 + s, x1 - s + th, y1 - s, ln);
        sx0 += s; sy0 += s; sx1 -= s; sy1 -= s;
        break; }
    default: break;
    }
    if (!op.stamp) return;
    char date[32] = "";
    { struct tm tmv; local_tm(&tmv);
      static const char* const mon[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
      snprintf(date, sizeof date, "%d %s %d", tmv.tm_mday, mon[tmv.tm_mon], tmv.tm_year + 1900); }
    const float lh = o.lh, pad = lh * 0.6f;
    const char* name = "RACiT";
    const float nw = (op.stamp & 1) ? o.tw(name) : 0.0f, dw = (op.stamp & 2) ? o.tw(date) : 0.0f;
    const float gap = (nw > 0.0f && dw > 0.0f) ? lh * 0.6f : 0.0f;
    const float w = nw + gap + dw;
    float x, y;
    if (op.border == 2) {   /* on the polaroid's bottom margin, centred */
        x = (sx0 + sx1 - w) * 0.5f; y = (sy0 + sy1 - lh) * 0.5f;
    } else {
        const int right = op.stamp_pos == 0 || op.stamp_pos == 2, bottom = op.stamp_pos < 2;
        x = right ? sx1 - pad - w : sx0 + pad;
        y = bottom ? sy1 - pad - lh : sy0 + pad;
    }
    const uint32_t tc = stamp_dark ? rgba(46, 44, 40, 255) : rgba(255, 255, 255, 235);
    const float sh = lh > 24.0f ? 2.0f : 1.0f;
    if (op.stamp & 1) {
        if (stamp_dark) o.text(x, y, name, rgba(214, 110, 24, 255));
        else { o.text(x + sh, y + sh, name, rgba(0, 0, 0, 171)); o.text(x, y, name, rgba(255, 168, 64, 245)); }
        o.rect(x, y + lh * 0.98f, x + nw, y + lh * 0.98f + fmaxf(2.0f, lh * 0.07f), stamp_dark ? rgba(214, 110, 24, 255) : rgba(255, 168, 64, 230));
    }
    if (op.stamp & 2) {
        if (stamp_dark) o.text(x + nw + gap, y, date, tc);
        else { o.text(x + nw + gap + sh, y + sh, date, rgba(0, 0, 0, 164)); o.text(x + nw + gap, y, date, tc); }
    }
}
/* The stamp's line height for a crop of height h (the same share of the picture on the screen and in the photo). */
float stamp_lh(float h) { return fmaxf(12.0f, h * 0.034f); }

/* On the screen: Dear ImGui's draw list. */
struct ImPainter : Painter {
    ImDrawList* dl; ImFont* font;
    void rect(float x0, float y0, float x1, float y1, uint32_t c) override { dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), c); }
    void text(float x, float y, const char* s, uint32_t c) override { dl->AddText(font, lh * 0.8f, ImVec2(x, y + lh * 0.08f), c, s); }
    float tw(const char* s) override { return font->CalcTextSizeA(lh * 0.8f, FLT_MAX, 0.0f, s).x; }
};

/* In the saved picture: RGB rows, the stamp's text drawn by GDI into a mask. */
struct CpuPainter : Painter {
    unsigned char* px; int w, h;
    HDC dc = NULL; HFONT font = NULL, old = NULL;
    CpuPainter(unsigned char* p, int w_, int h_, float lh_) : px(p), w(w_), h(h_)
    {
        lh = lh_;
        dc = CreateCompatibleDC(NULL);
        font = CreateFontA(-(int)(lh * 0.8f + 0.5f), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, "Segoe UI");
        if (dc && font) old = (HFONT)SelectObject(dc, font);
    }
    ~CpuPainter() override { if (dc && old) SelectObject(dc, old); if (font) DeleteObject(font); if (dc) DeleteDC(dc); }
    void blend(int x, int y, uint32_t c, float cov)
    {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        const float a = (float)(c >> 24) / 255.0f * cov;
        if (a <= 0.0f) return;
        unsigned char* d = px + ((size_t)y * (size_t)w + (size_t)x) * 3;
        d[0] = (unsigned char)(d[0] + ((float)(c & 255) - d[0]) * a + 0.5f);
        d[1] = (unsigned char)(d[1] + ((float)((c >> 8) & 255) - d[1]) * a + 0.5f);
        d[2] = (unsigned char)(d[2] + ((float)((c >> 16) & 255) - d[2]) * a + 0.5f);
    }
    void rect(float x0, float y0, float x1, float y1, uint32_t c) override
    {
        const int ix0 = (int)fmaxf(0.0f, floorf(x0 + 0.5f)), iy0 = (int)fmaxf(0.0f, floorf(y0 + 0.5f));
        const int ix1 = (int)fminf((float)w, floorf(x1 + 0.5f)), iy1 = (int)fminf((float)h, floorf(y1 + 0.5f));
        for (int y = iy0; y < iy1; y++) for (int x = ix0; x < ix1; x++) blend(x, y, c, 1.0f);
    }
    float tw(const char* s) override
    {
        SIZE sz = { 0, 0 };
        if (dc && font) GetTextExtentPoint32A(dc, s, (int)strlen(s), &sz);
        return (float)sz.cx;
    }
    void text(float x, float y, const char* s, uint32_t c) override
    {
        if (!dc || !font || !*s) return;
        SIZE sz = { 0, 0 }; GetTextExtentPoint32A(dc, s, (int)strlen(s), &sz);
        const int tw_ = sz.cx + 4, th_ = (int)(lh + 4.0f);
        BITMAPINFO bi = {}; bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = tw_; bi.bmiHeader.biHeight = -th_;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        void* bits = NULL;
        HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (!bm || !bits) { if (bm) DeleteObject(bm); return; }
        HGDIOBJ ob = SelectObject(dc, bm);
        memset(bits, 0, (size_t)tw_ * (size_t)th_ * 4);
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(255, 255, 255));
        TextOutA(dc, 2, 2 + (int)(lh * 0.08f), s, (int)strlen(s));
        GdiFlush();
        const uint32_t* p = (const uint32_t*)bits;
        const int ox = (int)floorf(x + 0.5f) - 2, oy = (int)floorf(y + 0.5f) - 2;
        for (int yy = 0; yy < th_; yy++) for (int xx = 0; xx < tw_; xx++) {
            const uint32_t v = p[(size_t)yy * (size_t)tw_ + (size_t)xx];
            const unsigned g = (v >> 8) & 255;
            if (g) blend(ox + xx, oy + yy, c, (float)g / 255.0f);
        }
        SelectObject(dc, ob); DeleteObject(bm);
    }
};

void grid(ImPainter& o, int mode, const float c[4], float th)
{
    const float x0 = c[0], y0 = c[1], w = c[2], h = c[3];
    const uint32_t col = rgba(255, 255, 255, 110);
    auto vline = [&](float x) { o.rect(x - th * 0.5f, y0, x + th * 0.5f, y0 + h, col); };
    auto hline = [&](float y, uint32_t cc) { o.rect(x0, y - th * 0.5f, x0 + w, y + th * 0.5f, cc); };
    if (mode == 1) {
        for (int k = 1; k < 3; k++) { vline(x0 + w * k / 3.0f); hline(y0 + h * k / 3.0f, col); }
    } else if (mode == 2) {
        vline(x0 + w * 0.5f); hline(y0 + h * 0.5f, col);
        const float s = h * 0.03f;
        o.rect(x0 + w * 0.5f - s, y0 + h * 0.5f - th, x0 + w * 0.5f + s, y0 + h * 0.5f + th, rgba(255, 170, 60, 200));
    } else if (mode == 3) {
        o.dl->AddLine(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), col, th);
        o.dl->AddLine(ImVec2(x0 + w, y0), ImVec2(x0, y0 + h), col, th);
        hline(y0 + h * 0.5f, rgba(255, 255, 255, 60));
    }
}

const char* pad_name(int which)
{
    /* 0 photo, 1 hide, 2 leave, 3 select, 4 pages */
    static const char* const k[3][5] = {
        { "Square", "Triangle", "Circle", "Cross", "L1 R1" },
        { "X",      "Y",        "B",      "A",     "LB RB" },
        { "Y",      "X",        "A",      "B",     "L R" },
    };
    const int f = s_pad_family;
    return k[f == 1 ? 1 : f == 2 ? 2 : 0][which];
}

void value_str(const ph_row* r, const ph_opts* o, char* b, size_t n)
{
    switch (r->id) {
    case P_FOV: snprintf(b, n, "%d deg", o->fov); return;
    case P_ROLL: snprintf(b, n, "%+d deg", o->roll); return;
    case P_EXPO: snprintf(b, n, "%+.1f EV", (double)o->exposure / 10.0); return;
    default: break;
    }
    const int* p = opt_ptr(const_cast<ph_opts*>(o), r->id);
    if (!p) { b[0] = 0; return; }
    if (r->kind == RK_ENUM && r->names) snprintf(b, n, "%s", r->names[*p - r->lo]);
    else if (r->id == P_CONTRAST || r->id == P_SAT || r->id == P_TEMP || r->id == P_TINT) snprintf(b, n, "%+d", *p);
    else snprintf(b, n, "%d", *p);
}

/* ---- the engine's callbacks (rsx_d3d12_engine.h RsxD3D12Photo) -------------------------------------------------- */
int cb_pass(float par[24], int gw, int gh, int crop[4])
{
    if (!s_active.load() || gw <= 0 || gh <= 0) return 0;
    LOCK();
    const ph_opts o = s_o;
    UNLOCK();
    /* The crop: the frame's aspect inside the picture. */
    float cw = (float)gw, ch = (float)gh;
    const float want = o.aspect > 0 && o.aspect < N_OF(k_aspect_val) ? k_aspect_val[o.aspect] : 0.0f;
    if (want > 0.0f) {
        if ((float)gw / (float)gh > want) cw = (float)gh * want; else ch = (float)gw / want;
    }
    crop[2] = (int)(cw + 0.5f); crop[3] = (int)(ch + 0.5f);
    crop[0] = (gw - crop[2]) / 2; crop[1] = (gh - crop[3]) / 2;
    memset(par, 0, 24 * sizeof(float));
    par[0] = exp2f((float)o.exposure / 10.0f);
    par[1] = 1.0f + (float)o.contrast / 100.0f;
    par[2] = 1.0f + (float)o.saturation / 100.0f;
    par[3] = (float)o.filter;
    par[4] = (float)o.filter_amt / 100.0f;
    par[5] = (float)o.temperature / 50.0f;
    par[6] = (float)o.tint / 50.0f;
    par[7] = (float)o.vignette / 100.0f;
    par[8] = (float)o.grain / 100.0f;
    par[9] = (float)o.chroma / 100.0f;
    par[10] = (float)o.dof;
    par[11] = (float)o.blur / 100.0f;
    par[12] = (float)o.focus / 100.0f;
    par[13] = 0.04f + (float)o.focus_w / 100.0f * 0.8f;
    par[14] = (float)crop[0] / (float)gw;
    par[15] = (float)crop[1] / (float)gh;
    par[16] = (float)(crop[0] + crop[2]) / (float)gw;
    par[17] = (float)(crop[1] + crop[3]) / (float)gh;
    par[18] = (float)fmod(now_s(), 1000.0);
    par[19] = (float)o.sharpen / 100.0f;
    par[20] = (float)crop[2] / (float)crop[3];
    par[21] = (float)gw; par[22] = (float)gh;
    return 1;
}

void cb_view(const int view[4], const int crop[4])
{
    LOCK();
    for (int i = 0; i < 4; i++) { s_view[i] = view[i]; s_crop[i] = crop[i]; }
    UNLOCK();
}

int cb_take()
{
    if (!s_active.load()) { s_cap_req.store(0); return 0; }
    if (!s_cap_req.exchange(0)) return 0;
    LOCK(); s_flash_ms = now_ms(); UNLOCK();
    return 1;
}

void photo_dir(char* out, size_t n)
{
    const char* e = getenv("RACACIT_PHOTO_DIR");
    if (e && *e) { snprintf(out, n, "%s", e); return; }
    /* Beside the launcher's data folder (<game>\data\tod.ini -> <game>\photos), else beside the settings file,
     * else in the working folder. */
    const char* s = getenv("RACACIT_SETTINGS_FILE");
    if (!s || !*s) s = getenv("TOD_INI");
    if (s && *s) {
        snprintf(out, n, "%s", s);
        char* cut = NULL;
        for (char* p = out; *p; p++) if (*p == '/' || *p == '\\') cut = p;
        if (cut) {
            *cut = 0;
            char* up = NULL;
            for (char* p = out; *p; p++) if (*p == '/' || *p == '\\') up = p;
            if (up && !_stricmp(up + 1, "data")) cut = up;
            snprintf(cut, n - (size_t)(cut - out), "\\photos");
            return;
        }
    }
    snprintf(out, n, "photos");
}

FILE* fopen_utf8(const char* path, const char* mode)
{
    wchar_t wp[1024], wm[8];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 1024) > 0 && MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, 8) > 0)
        return _wfopen(wp, wm);
    return fopen(path, mode);
}
void make_dir(const char* path)
{
    wchar_t wp[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 1024) > 0) CreateDirectoryW(wp, NULL);
}

void png_out(void* ctx, void* data, int size) { fwrite(data, 1, (size_t)size, (FILE*)ctx); }

void cb_save(const unsigned char* rgba_, int w, int h, int stride, const int crop[4])
{
    int x0 = crop[0], y0 = crop[1], cw = crop[2], ch = crop[3];
    if (x0 < 0) { cw += x0; x0 = 0; }
    if (y0 < 0) { ch += y0; y0 = 0; }
    if (x0 + cw > w) cw = w - x0;
    if (y0 + ch > h) ch = h - y0;
    if (cw <= 0 || ch <= 0) { toast("Could not save the photo (empty frame)"); return; }
    std::vector<unsigned char> rgb((size_t)cw * (size_t)ch * 3);
    for (int y = 0; y < ch; y++) {
        const unsigned char* s = rgba_ + (size_t)(y0 + y) * (size_t)stride + (size_t)x0 * 4;
        unsigned char* d = rgb.data() + (size_t)y * (size_t)cw * 3;
        for (int x = 0; x < cw; x++) { d[x * 3] = s[x * 4]; d[x * 3 + 1] = s[x * 4 + 1]; d[x * 3 + 2] = s[x * 4 + 2]; }
    }
    {   /* the border and the stamp, as on the screen */
        LOCK(); const ph_opts op = s_o; UNLOCK();
        if (op.border || op.stamp) {
            CpuPainter cp(rgb.data(), cw, ch, stamp_lh((float)ch));
            const float c[4] = { 0.0f, 0.0f, (float)cw, (float)ch };
            decorations(cp, op, c);
        }
    }
    char dir[480]; photo_dir(dir, sizeof dir);
    make_dir(dir);
    struct tm tmv; local_tm(&tmv);
    char name[64];
    snprintf(name, sizeof name, "RACiT_ToD_%04d%02d%02d_%02d%02d%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    static char last[64]; static int seq;
    if (!strcmp(last, name)) seq++; else { seq = 0; snprintf(last, sizeof last, "%s", name); }
    char file[96];
    if (seq) snprintf(file, sizeof file, "%s_%d.png", name, seq + 1); else snprintf(file, sizeof file, "%s.png", name);
    std::string path = std::string(dir) + "\\" + file;
    char shown[200];
    {   /* the folder's own name, as it really is (RACACIT_PHOTO_DIR may move it) */
        const char* leaf = dir;
        for (const char* p = dir; *p; p++) if ((*p == '/' || *p == '\\') && p[1]) leaf = p + 1;
        int ln = (int)strlen(leaf);
        while (ln > 0 && (leaf[ln - 1] == '/' || leaf[ln - 1] == '\\')) ln--;
        snprintf(shown, sizeof shown, "%.*s/%s (%dx%d)", ln, leaf, file, cw, ch);
    }
    s_saving.fetch_add(1);
    std::thread([rgb = std::move(rgb), path, sh = std::string(shown), cw, ch]() {
        FILE* f = fopen_utf8(path.c_str(), "wb");
        int ok = 0;
        if (f) {
            ok = stbi_write_png_to_func(png_out, f, cw, ch, 3, rgb.data(), cw * 3) != 0;
            ok = fclose(f) == 0 && ok;
        }
        char m[400];
        if (ok) snprintf(m, sizeof m, "Photo saved: %s", sh.c_str());
        else snprintf(m, sizeof m, "Could not save the photo (%s)", path.c_str());
        toast(m);
        if (ok) fprintf(stderr, "[photo] file %s\n", path.c_str());
        s_saving.fetch_sub(1);
    }).detach();
}

/* The pad's repeat on the panel (D-pad left / right held): after 0.35 s, 16 steps a second, 40 after 1.5 s. */
int s_rep_dir; ULONGLONG s_rep_next, s_rep_t0;

}  // namespace

/* ---- entry points ----------------------------------------------------------------------------------------------- */

extern "C" int tod_photo_enabled(void)
{
    if (s_enabled < 0) { const char* e = getenv("RACACIT_PHOTO_MODE"); s_enabled = e && *e == '1'; }
    return s_enabled;
}

extern "C" int tod_photo_active(void) { return s_active.load(); }
extern "C" int tod_photo_looking(void) { return s_look.load(); }

extern "C" void tod_photo_open(int open, const char* src)
{
    if (!tod_photo_enabled()) return;
    open = open ? 1 : 0;
    if (open == s_active.load()) return;
    if (open) {
        char why[96];
        if (!title_allows(why, sizeof why)) {
            char m[200]; snprintf(m, sizeof m, "Photo mode is not available now%s%s", why[0] ? ": " : "", why);
            toast(m); return;
        }
    }
    LOCK();
    if (!s_opts_init) { s_o = k_defaults; s_opts_init = true; }
    if (open) {
        s_o.fov = 0; s_o.roll = 0;        /* the camera starts as the game's; the look stays from last time */
        s_o.time_mode = 0; s_o.hide_hero = 0; s_o.hide_hud = 0;   /* the scene as the game left it, paused */
        s_tab = T_CAMERA; s_sel[T_CAMERA] = 0;
        s_cam.init = 0; s_cam.fov_init = 0; s_cam.view_ms = 0; s_cam.open_ms = now_ms();
        memset(&s_in, 0, sizeof s_in);
        s_ui_hidden = 0; s_rep_dir = 0;
        s_toast[0] = 0;
        memset(s_crop, 0, sizeof s_crop);
    }
    UNLOCK();
    if (!open) look_off();
    s_cap_req.store(0);   /* a photo asked for is this session's */
    s_active.store(open);
    g_cellPad_input_block = open;          /* the game reads an idle pad meanwhile (as with the F1 page) */
    g_rsx_photo_hide_ui = open;            /* and draws no HUD */
    fprintf(stderr, "[photo] photo mode %s (%s)\n", open ? "opened" : "closed", src ? src : "?");
}

extern "C" void tod_photo_title_allow(int allowed, const char* why_not)
{
    LOCK();
    s_title.allowed = allowed;
    snprintf(s_title.why, sizeof s_title.why, "%s", why_not ? why_not : "");
    s_title.ms = now_ms();
    UNLOCK();
    if (!allowed && s_active.load()) {
        char m[160]; snprintf(m, sizeof m, "Photo mode closed: %s", why_not ? why_not : "the game left play");
        tod_photo_open(0, why_not ? why_not : "the game left play");
        toast(m);
    }
}

extern "C" int tod_photo_title_scene(int* time_mode, int* hide_hero)
{
    if (!s_active.load()) { *time_mode = 2; *hide_hero = 0; return 0; }
    LOCK(); *time_mode = s_o.time_mode; *hide_hero = s_o.hide_hero; UNLOCK();
    return 1;
}

extern "C" int tod_photo_fov(float* fov)
{
    if (!s_active.load()) { s_cam.fov_init = 0; return 0; }
    LOCK();
    if (!s_cam.fov_init) {
        s_cam.fov_init = 1; s_cam.game_fov = *fov;
        if (s_o.fov <= 0) s_o.fov = (int)(*fov + 0.5f);
    }
    if (s_in.wheel) { s_o.fov = s_o.fov - 2 * s_in.wheel; s_in.wheel = 0; }
    if (s_o.fov < 10) s_o.fov = 10;
    if (s_o.fov > 120) s_o.fov = 120;
    *fov = (float)s_o.fov;
    UNLOCK();
    return 1;
}

#define PH_RANGE 40.0f   /* how far from where it started the camera may go (world units, about metres) */
extern "C" int tod_photo_view(float right[3], float up[3], float fwd[3], float pos[3], float hd)
{
    if (!s_active.load()) { s_cam.init = 0; return 0; }
    const double t = now_s();
    LOCK();
    s_cam.view_ms = now_ms();
    if (!s_cam.init) {
        s_cam.init = 1;
        s_cam.yaw = atan2f(fwd[0], fwd[2]);
        s_cam.pitch = asinf(clampf(fwd[1], -1.0f, 1.0f));
        for (int k = 0; k < 3; k++) s_cam.pos[k] = s_cam.start[k] = pos[k];
        s_cam.last = t;
        s_in.mdx = s_in.mdy = 0;
        int dx, dy; rsx_host_mouse_take_motion(&dx, &dy);
    }
    float dt = (float)(t - s_cam.last);
    s_cam.last = t;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;
    if (s_look.load()) { int dx = 0, dy = 0; rsx_host_mouse_take_motion(&dx, &dy); s_in.mdx += dx; s_in.mdy += dy; }
    /* Look: right stick (rad/s) and the mouse while its right button is held. hd: turning right turns toward the
     * screen's right in a world of either handedness. */
    unsigned k = s_in.keys;
    if (s_script_keys && now_ms() < s_script_keys_until) k |= s_script_keys;
    s_cam.yaw += hd * (stick(s_in.rx) * 2.2f * dt + (float)s_in.mdx * 0.0022f);
    s_cam.pitch += -stick(s_in.ry) * 1.8f * dt - (float)s_in.mdy * 0.0022f;
    s_in.mdx = s_in.mdy = 0;
    s_cam.pitch = clampf(s_cam.pitch, -1.53f, 1.53f);
    {   int step = (int)(60.0f * dt + 0.5f);   /* Z / X: 60 degrees a second */
        if (step < 1) step = 1;
        if (k & KB_Z) s_o.roll -= step;
        if (k & KB_X) s_o.roll += step; }
    if (s_o.roll < -90) s_o.roll = -90;
    if (s_o.roll > 90) s_o.roll = 90;
    const float cy = cosf(s_cam.yaw), sy = sinf(s_cam.yaw), cp = cosf(s_cam.pitch), sp = sinf(s_cam.pitch);
    const float f[3] = { cp * sy, sp, cp * cy };
    const float ra[3] = { cy, 0.0f, -sy };                   /* (0,1,0) x f, normalised */
    const float u[3] = { f[1] * ra[2] - f[2] * ra[1], f[2] * ra[0] - f[0] * ra[2], f[0] * ra[1] - f[1] * ra[0] };   /* f x ra: up */
    const float r[3] = { hd * ra[0], hd * ra[1], hd * ra[2] };   /* the screen's right */
    /* Move: left stick or WASD in the view's plane, triggers or Q/E up and down. */
    float mf = -stick(s_in.ly), mr = stick(s_in.lx), mu = ((float)s_in.rt - (float)s_in.lt) / 32767.0f;
    if (k & KB_W) mf += 1.0f;
    if (k & KB_S) mf -= 1.0f;
    if (k & KB_D) mr += 1.0f;
    if (k & KB_A) mr -= 1.0f;
    if (k & KB_E) mu += 1.0f;
    if (k & KB_Q) mu -= 1.0f;
    static const float base[3] = { 1.5f, 4.0f, 10.0f };
    float speed = base[s_o.speed < 0 ? 0 : s_o.speed > 2 ? 2 : s_o.speed];
    if ((k & KB_SHIFT) || s_in.l3) speed *= 3.0f;
    if (k & KB_CTRL) speed *= 0.25f;
    for (int i = 0; i < 3; i++) s_cam.pos[i] += (f[i] * mf + r[i] * mr) * speed * dt;
    s_cam.pos[1] += mu * speed * dt;
    {   /* stay near the start: the game draws and streams around the player */
        float d[3] = { s_cam.pos[0] - s_cam.start[0], s_cam.pos[1] - s_cam.start[1], s_cam.pos[2] - s_cam.start[2] };
        const float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (len > PH_RANGE) for (int i = 0; i < 3; i++) s_cam.pos[i] = s_cam.start[i] + d[i] * (PH_RANGE / len);
    }
    const float rr = (float)s_o.roll * (PI_F / 180.0f), cr = cosf(rr), sr = sinf(rr);
    for (int i = 0; i < 3; i++) {
        right[i] = r[i] * cr + u[i] * sr;
        up[i] = u[i] * cr - r[i] * sr;
        fwd[i] = f[i];
        pos[i] = s_cam.pos[i];
    }
    UNLOCK();
    return 1;
}

extern "C" int tod_photo_message(void* hw, unsigned msg, uintptr_t wp, intptr_t lp, intptr_t* result)
{
    (void)hw;
    if (!tod_photo_enabled()) return 0;
    if (!s_active.load()) {
        if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && wp == VK_F2) { if (!(lp & (1 << 30))) tod_photo_open(1, "F2"); *result = 0; return 1; }
        return 0;
    }
    switch (msg) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN: {
        if (wp == VK_F4 && (lp & (1 << 29))) return 0;                 /* Alt+F4 still closes the game */
        if (wp == VK_F11 || (wp == VK_RETURN && (lp & (1 << 29)))) return 0;   /* full screen: the engine's */
        s_last_pad = 0;
        const unsigned b = key_bit(wp);
        if (b) { LOCK(); s_in.keys |= b; UNLOCK(); *result = 0; return 1; }
        const bool rep = (lp & (1 << 30)) != 0;
        if (rep && wp != VK_UP && wp != VK_DOWN && wp != VK_LEFT && wp != VK_RIGHT) { *result = 0; return 1; }
        switch (wp) {
        case VK_ESCAPE: case VK_F2: tod_photo_open(0, wp == VK_F2 ? "F2" : "Esc"); break;
        case 'H': s_ui_hidden = !s_ui_hidden; s_hidden_ms = now_ms(); break;
        case 'P': case VK_F12: request_capture(); break;
        case 'R': reset_camera(); break;
        case VK_TAB: set_tab(s_tab + ((GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1)); break;
        case VK_PRIOR: case VK_OEM_4: set_tab(s_tab - 1); break;
        case VK_NEXT: case VK_OEM_6: set_tab(s_tab + 1); break;
        case '1': case '2': case '3': case '4': case '5': set_tab((int)(wp - '1')); break;
        case VK_UP: move_row(-1); break;
        case VK_DOWN: move_row(+1); break;
        case VK_LEFT: case VK_RIGHT: {
            const ph_row* r = sel_row();
            if (!rep || (r && r->kind == RK_SLIDER)) row_step(r, wp == VK_LEFT ? -1 : 1, 0);   /* held: sliders only */
            break; }
        case VK_RETURN: case VK_SPACE: row_step(sel_row(), +1, 1); break;
        case VK_BACK: case VK_DELETE: {
            const ph_row* r = sel_row();
            if (r && r->kind != RK_ACTION) { const int d = opt_default(r->id); LOCK(); int* p = opt_ptr(&s_o, r->id); if (p) *p = d; UNLOCK(); }
            break; }
        default: break;
        }
        *result = 0;
        return 1; }
    case WM_KEYUP: case WM_SYSKEYUP: {
        const unsigned b = key_bit(wp);
        if (b) { LOCK(); s_in.keys &= ~b; UNLOCK(); }
        if (wp == VK_SHIFT) { LOCK(); s_in.keys &= ~(unsigned)KB_SHIFT; UNLOCK(); }
        *result = 0;
        return 1; }
    case WM_CHAR: case WM_SYSCHAR: case WM_DEADCHAR:
        *result = 0;
        return 1;
    case WM_MOUSEMOVE:
        if (!s_look.load()) {
            int t, r;
            if (mouse_hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), &t, &r, NULL) && r >= 0) {
                int idx[16]; const int n = tab_rows(s_tab, idx, 16);
                for (int i = 0; i < n; i++) if (idx[i] == r) s_sel[s_tab] = i;
            }
        }
        *result = 0;
        return 1;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        s_last_pad = 0;
        int t, r, v;
        if (mouse_hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), &t, &r, &v)) {
            if (t >= 0) set_tab(t);
            else if (r >= 0) {
                int idx[16]; const int n = tab_rows(s_tab, idx, 16);
                for (int i = 0; i < n; i++) if (idx[i] == r) s_sel[s_tab] = i;
                const ph_row* row = &k_prow[r];
                if (row->kind == RK_ACTION) row_step(row, +1, 1);
                else if (v) row_step(row, v, 0);
                else if (row->kind == RK_ENUM) row_step(row, +1, 0);
            }
        }
        *result = 0;
        return 1; }
    case WM_LBUTTONUP: case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
        *result = 0;
        return 1;
    case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
        *result = TRUE;
        return 1;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK:
        s_last_pad = 0;
        if (!s_look.exchange(1)) { int dx, dy; rsx_host_mouse_capture(1); rsx_host_mouse_take_motion(&dx, &dy); }
        *result = 0;
        return 1;
    case WM_RBUTTONUP:
        look_off();
        *result = 0;
        return 1;
    case WM_MOUSEWHEEL: {
        const int notches = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };   /* screen coordinates */
        ScreenToClient((HWND)hw, &pt);
        int t, r, v;
        if (!s_look.load() && mouse_hit(pt.x, pt.y, &t, &r, &v) && r >= 0) {
            const ph_row* row = &k_prow[r];
            if (row->kind != RK_ACTION && notches) row_step(row, notches > 0 ? 1 : -1, 0);
        } else { LOCK(); s_in.wheel += notches; UNLOCK(); }
        *result = 0;
        return 1; }
    case WM_SETCURSOR:
        if (LOWORD(lp) != HTCLIENT) return 0;
        SetCursor(s_look.load() ? NULL : LoadCursor(NULL, IDC_ARROW));
        *result = TRUE;
        return 1;
    case WM_KILLFOCUS:
        LOCK(); s_in.keys = 0; s_in.wheel = 0; UNLOCK();
        look_off();
        return 0;   /* the engine sees focus changes too */
    default:
        return 0;
    }
}

extern "C" void tod_photo_pad(uint32_t buttons, const uint8_t an[6], int connected)
{
    if (!tod_photo_enabled()) return;
    static uint32_t prev;
    const uint32_t edge = buttons & ~prev;
    prev = buttons;
    {   const int kind = cellPad_host_kind(0);   /* 1 Xbox, 5 Switch (CELL_PAD_HOST_*); NONE while the keyboard was last */
        if (kind) s_pad_family = kind == 1 ? 1 : kind == 5 ? 2 : 0; }
    /* the test script */
    if (!s_script_init) script_init();
    if (!s_script.empty()) {
        const double t = now_s();
        static bool ran;   /* until its first step runs, the clock starts again whenever photo mode is not allowed
                              (a level's opening cut scene can start a moment after Ratchet appears) */
        if (!ran && !title_allows(NULL, 0)) s_script_t0 = 0;
        if (!s_script_t0 && title_allows(NULL, 0)) s_script_t0 = t;
        if (s_script_t0 && !s_script.empty() && t - s_script_t0 >= s_script.front().t) ran = true;
        if (s_script_t0) while (!s_script.empty() && t - s_script_t0 >= s_script.front().t) {
            const std::string c = s_script.front().c; s_script.erase(s_script.begin()); script_run(c);
        }
    }
    if (!s_active.load()) {
        if ((buttons & (B_SELECT | B_R3)) == (B_SELECT | B_R3) && (edge & (B_SELECT | B_R3))) {
            g_cellPad_input_block = 1;   /* this poll already: the game never sees the pair */
            tod_photo_open(1, "Select + R3");
            if (!s_active.load()) g_cellPad_input_block = 0;
        }
        return;
    }
    {   const int ax = connected ? 1 : 0;
        LOCK();
        s_in.lx = ax ? ((int)an[0] - 128) * 258 : 0; s_in.ly = ax ? ((int)an[1] - 128) * 258 : 0;
        s_in.rx = ax ? ((int)an[2] - 128) * 258 : 0; s_in.ry = ax ? ((int)an[3] - 128) * 258 : 0;
        s_in.lt = ax ? (int)an[4] * 128 : 0;         s_in.rt = ax ? (int)an[5] * 128 : 0;
        s_in.l3 = (buttons & B_L3) ? 1 : 0;
        UNLOCK();
        if (ax && (abs((int)an[0] - 128) > 47 || abs((int)an[1] - 128) > 47 || abs((int)an[2] - 128) > 47 || abs((int)an[3] - 128) > 47))
            s_last_pad = 1;
    }
    if (edge) s_last_pad = 1;
    if (edge & (B_CIRCLE | B_START)) { tod_photo_open(0, "controller"); return; }
    if (edge & B_SQUARE) request_capture();
    if (edge & B_TRIANGLE) { s_ui_hidden = !s_ui_hidden; s_hidden_ms = now_ms(); }
    if (edge & B_CROSS) row_step(sel_row(), +1, 1);
    if (edge & B_L1) set_tab(s_tab - 1);
    if (edge & B_R1) set_tab(s_tab + 1);
    if (edge & B_UP) move_row(-1);
    if (edge & B_DOWN) move_row(+1);
    if (edge & B_R3) reset_camera();
    const ULONGLONG t = now_ms();
    if (edge & (B_LEFT | B_RIGHT)) {
        s_rep_dir = (edge & B_LEFT) ? -1 : 1;
        row_step(sel_row(), s_rep_dir, 0);
        s_rep_t0 = t; s_rep_next = t + 350;
    } else if (s_rep_dir) {
        if (!(buttons & (s_rep_dir < 0 ? B_LEFT : B_RIGHT))) s_rep_dir = 0;
        else if (t >= s_rep_next) {
            const ph_row* r = sel_row();
            if (r && r->kind == RK_SLIDER) row_step(r, s_rep_dir, 0);
            s_rep_next = t + (t - s_rep_t0 > 1500 ? 25 : 60);   /* faster the longer it is held */
        }
    }
    {   /* the free camera needs the game's hook: say so when it never comes */
        LOCK();
        const ULONGLONG vm = s_cam.view_ms, om = s_cam.open_ms;
        UNLOCK();
        static ULONGLONG said;
        if (!vm && om && t - om > 1500 && said != om) {
            said = om;
            toast("The free camera is not available here");
        }
    }
}

extern "C" int tod_photo_visible(void)
{
    if (s_active.load()) return 1;
    LOCK(); const int t = s_toast[0] && now_ms() - s_toast_ms < 4000; UNLOCK();
    return t;
}

extern "C" void tod_photo_draw(float sw, float sh, float k)
{
    ImPainter o; o.dl = ImGui::GetForegroundDrawList(); o.font = ImGui::GetFont();
    const ULONGLONG t = now_ms();
    const float px = 21.0f * k, lh = px * 1.3f, pad = px * 0.9f;
    auto text_w = [&](const char* s) { return o.font->CalcTextSizeA(px, FLT_MAX, 0.0f, s).x; };
    auto text = [&](float x, float y, const char* s, uint32_t c) { o.dl->AddText(o.font, px, ImVec2(x, y + (lh - px) * 0.5f), c, s); };
    auto rect = [&](float x0, float y0, float x1, float y1, uint32_t c) { o.dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), c); };
    auto toast_draw = [&]() {
        LOCK();
        char msg[260]; snprintf(msg, sizeof msg, "%s", s_toast);
        const ULONGLONG age = t - s_toast_ms;
        UNLOCK();
        if (!msg[0] || age > 4000) return;
        const float a = age > 3400 ? (float)(4000 - age) / 600.0f : 1.0f;
        const float p2 = lh * 0.55f, w = text_w(msg) + p2 * 2.0f;
        const float x0 = (sw - w) * 0.5f, y0 = sh * 0.06f;
        rect(x0, y0, x0 + w, y0 + lh + p2 * 1.4f, rgba(16, 18, 26, (int)(225 * a)));
        rect(x0, y0, x0 + fmaxf(3.0f, lh * 0.12f), y0 + lh + p2 * 1.4f, rgba(242, 140, 40, (int)(255 * a)));
        text(x0 + p2, y0 + p2 * 0.7f, msg, rgba(235, 235, 240, (int)(255 * a)));
    };
    if (!s_active.load()) { toast_draw(); return; }
    LOCK();
    const ph_opts op = s_o;
    float crop[4] = { (float)s_crop[0], (float)s_crop[1], (float)s_crop[2], (float)s_crop[3] };
    const ULONGLONG flash = s_flash_ms;
    UNLOCK();
    if (crop[2] <= 0 || crop[3] <= 0) { crop[0] = 0; crop[1] = 0; crop[2] = sw; crop[3] = sh; }
    o.lh = stamp_lh(crop[3]);
    decorations(o, op, crop);
    if (op.grid && !s_ui_hidden) grid(o, op.grid, crop, fmaxf(1.0f, crop[3] / 720.0f));
    if (flash && t - flash < 300) {   /* the shutter */
        const float a = 1.0f - (float)(t - flash) / 300.0f;
        rect(0, 0, sw, sh, rgba(255, 255, 255, (int)(230 * a * a)));
    }
    toast_draw();

    if (s_ui_hidden) {
        if (t - s_hidden_ms < 2500) {
            char hint[96];
            snprintf(hint, sizeof hint, "%s  show the panel", s_last_pad ? pad_name(1) : "H");
            const float a = t - s_hidden_ms > 1800 ? (float)(2500 - (t - s_hidden_ms)) / 700.0f : 1.0f;
            text(pad + 1.0f, sh - lh - pad + 1.0f, hint, rgba(0, 0, 0, (int)(150 * a)));
            text(pad, sh - lh - pad, hint, rgba(235, 235, 240, (int)(220 * a)));
        }
        LOCK(); s_hit.n = 0; s_hit.px0 = s_hit.px1 = 0; s_hit.tab_y0 = s_hit.tab_y1 = 0; UNLOCK();
        return;
    }

    /* The panel: left side, tabs on top, rows, the selected row's help, controls. */
    int idx[16]; const int nrows = tab_rows(s_tab, idx, 16);
    if (s_sel[s_tab] >= nrows) s_sel[s_tab] = nrows - 1;
    int maxrows = 0;
    for (int tb = 0; tb < N_TABS; tb++) { int ii[16]; const int n = tab_rows(tb, ii, 16); if (n > maxrows) maxrows = n; }
    const float row_h = lh * 1.42f;
    enum { N_FOOT = 4 };
    char foot[N_FOOT][128];
    if (s_last_pad) {
        snprintf(foot[0], sizeof foot[0], "Left stick  fly     Right stick  look");
        snprintf(foot[1], sizeof foot[1], "%s  down / up     L3  fast     %s  page", s_pad_family == 1 ? "LT RT" : s_pad_family == 2 ? "ZL ZR" : "L2 R2", pad_name(4));
        snprintf(foot[2], sizeof foot[2], "%s  photo     %s  hide panel", pad_name(0), pad_name(1));
        snprintf(foot[3], sizeof foot[3], "R3  reset camera     %s  leave", pad_name(2));
    } else {
        snprintf(foot[0], sizeof foot[0], "WASD  fly     Q E  down / up     Shift  fast");
        snprintf(foot[1], sizeof foot[1], "Right mouse  look     Wheel  zoom     Z X  roll");
        snprintf(foot[2], sizeof foot[2], "Arrows  change     Tab  page     P  photo");
        snprintf(foot[3], sizeof foot[3], "H  hide panel     R  reset     Esc  leave");
    }
    float pw = px * 22.0f;
    { float tw = pad * 2.0f; for (int i = 0; i < N_TABS; i++) tw += text_w(k_tab_names[i]) + px * 1.2f;
      if (pw < tw) pw = tw; }
    for (int i = 0; i < N_FOOT; i++) { const float fw = text_w(foot[i]) + pad * 2.0f; if (pw < fw) pw = fw; }
    if (pw > sw * 0.46f) pw = sw * 0.46f;
    const float title_h = lh * 1.7f, tabs_h = lh * 1.6f, help_h = lh * 1.5f, foot_h = lh * (1.1f * N_FOOT + 0.3f);
    const float ph = pad * 0.6f + title_h + tabs_h + row_h * (float)maxrows + help_h + foot_h + pad * 0.4f;
    const float x0 = sw * 0.025f, y0 = (sh - ph) * 0.5f, x1 = x0 + pw;
    rect(x0, y0, x1, y0 + ph, rgba(14, 16, 24, 214));
    rect(x0, y0, x1, y0 + fmaxf(3.0f, px * 0.16f), rgba(242, 140, 40, 255));
    float y = y0 + pad * 0.6f;
    text(x0 + pad, y + lh * 0.25f, "PHOTO MODE", rgba(255, 178, 80, 255));
    {   const char* sub = op.time_mode == 0 ? "World paused" : op.time_mode == 1 ? "Slow motion" : "World running";
        text(x1 - pad - text_w(sub), y + lh * 0.25f, sub, rgba(150, 152, 165, 255)); }
    y += title_h;
    {   /* tabs */
        float tx = x0 + pad;
        LOCK(); s_hit.tab_y0 = (int)(y - px * 0.15f); s_hit.tab_y1 = (int)(y + lh + px * 0.2f); UNLOCK();
        for (int i = 0; i < N_TABS; i++) {
            const float tw = text_w(k_tab_names[i]);
            if (i == s_tab) {
                rect(tx - px * 0.35f, y - px * 0.12f, tx + tw + px * 0.35f, y + lh + px * 0.08f, rgba(242, 140, 40, 235));
                text(tx, y, k_tab_names[i], rgba(20, 16, 10, 255));
            } else text(tx, y, k_tab_names[i], rgba(196, 198, 210, 255));
            LOCK(); s_hit.tab_x0[i] = (int)(tx - px * 0.35f); s_hit.tab_x1[i] = (int)(tx + tw + px * 0.35f); UNLOCK();
            tx += tw + px * 1.2f;
        }
        y += tabs_h;
        rect(x0 + pad, y - lh * 0.35f, x1 - pad, y - lh * 0.35f + fmaxf(1.0f, px * 0.05f), rgba(255, 255, 255, 40));
    }
    const float val_x0 = x0 + pw * 0.56f, val_x1 = x1 - pad;
    LOCK(); s_hit.x0 = (int)x0; s_hit.x1 = (int)x1; s_hit.val_x0 = (int)val_x0; s_hit.n = 0; UNLOCK();
    for (int i = 0; i < nrows; i++) {
        const ph_row* r = &k_prow[idx[i]];
        const int sel = i == s_sel[s_tab];
        const float ry = y + row_h * (float)i, ty = ry + (row_h - lh) * 0.5f;
        if (sel) {
            rect(x0 + pad * 0.4f, ry, x1 - pad * 0.4f, ry + row_h, rgba(255, 255, 255, 30));
            rect(x0 + pad * 0.4f, ry, x0 + pad * 0.4f + fmaxf(3.0f, px * 0.15f), ry + row_h, rgba(242, 140, 40, 255));
        }
        LOCK(); if (s_hit.n < 16) { s_hit.rows_y0[s_hit.n] = (int)ry; s_hit.rows_y1[s_hit.n] = (int)(ry + row_h); s_hit.row_idx[s_hit.n] = idx[i]; s_hit.n++; } UNLOCK();
        if (r->kind == RK_ACTION) {
            text(x0 + pad, ty, r->label, sel ? rgba(255, 190, 110, 255) : rgba(225, 226, 235, 255));
            if (r->id == P_TAKE) {
                const char* kk = s_last_pad ? pad_name(0) : "P";
                text(val_x1 - text_w(kk), ty, kk, rgba(150, 152, 165, 255));
            }
            continue;
        }
        text(x0 + pad, ty, r->label, sel ? rgba(255, 255, 255, 255) : rgba(205, 206, 216, 255));
        char v[64]; value_str(r, &op, v, sizeof v);
        if (r->kind == RK_SLIDER) {
            const int* p = opt_ptr(const_cast<ph_opts*>(&op), r->id);
            const float vw = text_w("-100 deg");
            const float bx0 = val_x0, bx1 = val_x1 - vw - px * 0.5f, by = ry + row_h * 0.5f;
            const float th = fmaxf(2.0f, px * 0.14f);
            rect(bx0, by - th * 0.5f, bx1, by + th * 0.5f, rgba(255, 255, 255, 50));
            float t01 = (float)(*p - r->lo) / (float)(r->hi - r->lo);
            if (t01 < 0) t01 = 0;
            if (t01 > 1) t01 = 1;
            const float zero = r->lo < 0 ? bx0 + (bx1 - bx0) * (float)(-r->lo) / (float)(r->hi - r->lo) : bx0;
            const float kx = bx0 + (bx1 - bx0) * t01;
            rect(fminf(zero, kx), by - th * 0.5f, fmaxf(zero, kx), by + th * 0.5f, rgba(242, 140, 40, sel ? 255 : 200));
            const float kr = px * 0.32f;
            rect(kx - kr * 0.5f, by - kr, kx + kr * 0.5f, by + kr, sel ? rgba(255, 255, 255, 255) : rgba(210, 210, 220, 255));
            text(val_x1 - text_w(v), ty, v, sel ? rgba(255, 255, 255, 255) : rgba(190, 192, 204, 255));
        } else {
            const uint32_t c = sel ? rgba(255, 255, 255, 255) : rgba(190, 192, 204, 255);
            const float vw = text_w(v);
            const float cx = (val_x0 + val_x1) * 0.5f;
            text(cx - vw * 0.5f, ty, v, c);
            if (sel) {
                text(val_x0, ty, "<", rgba(242, 140, 40, 255));
                text(val_x1 - text_w(">"), ty, ">", rgba(242, 140, 40, 255));
            }
        }
    }
    y += row_h * (float)maxrows;
    {   const ph_row* r = nrows ? &k_prow[idx[s_sel[s_tab] < 0 ? 0 : s_sel[s_tab]]] : NULL;
        if (r && r->help && r->help[0]) text(x0 + pad, y + lh * 0.2f, r->help, rgba(150, 152, 165, 255)); }
    y += help_h;
    rect(x0 + pad, y - lh * 0.2f, x1 - pad, y - lh * 0.2f + fmaxf(1.0f, px * 0.05f), rgba(255, 255, 255, 40));
    for (int i = 0; i < N_FOOT; i++) {   /* the controls; cut to fit on a very narrow window */
        char a[128]; snprintf(a, sizeof a, "%s", foot[i]);
        const float maxw = pw - pad * 2.0f;
        while (text_w(a) > maxw && strlen(a) > 4) a[strlen(a) - 1] = 0;
        text(x0 + pad, y + lh * 1.1f * (float)i, a, rgba(170, 172, 184, 255));
    }
    LOCK(); s_hit.px0 = (int)x0; s_hit.py0 = (int)y0; s_hit.px1 = (int)x1; s_hit.py1 = (int)(y0 + ph); UNLOCK();
}

extern "C" void tod_photo_install(void)
{
    if (!tod_photo_enabled()) return;
    RsxD3D12Photo p = {};
    p.pass = cb_pass; p.view = cb_view; p.take = cb_take; p.save = cb_save;
    rsx_d3d12_set_photo(&p);
    fprintf(stderr, "[photo] photo mode on (RACACIT_PHOTO_MODE=1): F2, Select + R3, or Photo mode on the F1 page\n");
}
