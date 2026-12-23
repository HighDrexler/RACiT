/*
 * ps3recomp - photo mode (RaCACiT). See rsx_photo.h.
 */
#include "rsx_photo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#if defined(__has_include)
#  if __has_include(<SDL2/SDL.h>)
#    define RSX_PHOTO_HAVE_SDL 1
#  endif
#endif

static int s_enabled = -1;
int rsx_photo_enabled(void)
{
    if (s_enabled < 0) { const char* e = getenv("RACACIT_PHOTO_MODE"); s_enabled = e && *e == '1'; }
    return s_enabled;
}

#ifdef RSX_PHOTO_HAVE_SDL
#include <SDL2/SDL.h>
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <direct.h>
#else
#  include <sys/stat.h>
#  include <sys/types.h>
#endif
#include "stb_image_write.h"   /* QfB: ps3recomp/libs/codec (compiled in cellPngEnc.c) */

/* QfB: the game's window is the D3D12 engine's Win32 window, not an SDL one, so SDL's keyboard, mouse and relative
 * mode know nothing of it: src/ui/qfb_ui.cpp keeps that state from the window's messages and the pad thread. */
int qfb_ui_rel_mouse(int set);                     /* -1 query; 0 / 1 set (holds and hides the cursor). The current mode */
const unsigned char* qfb_ui_key_state(int* n);     /* held keys by SDL scancode */
void qfb_ui_mouse_pos(int* x, int* y);             /* the cursor in the window's client pixels */
int qfb_ui_pad_held(int sdl_button);               /* a SDL_GameControllerButton held on the pad */
#define SDL_GetRelativeMouseMode() (qfb_ui_rel_mouse(-1) ? SDL_TRUE : SDL_FALSE)
#define SDL_SetRelativeMouseMode(on) qfb_ui_rel_mouse((on) ? 1 : 0)
#define SDL_GetKeyboardState(n) qfb_ui_key_state(n)
#define SDL_GetMouseState(x, y) qfb_ui_mouse_pos((x), (y))

#define N_OF(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define PI_F 3.14159265f

/* rsx_host_ui.c: the overlay's mouse capture and cursor follow photo mode. */
void rsx_host_ui_photo_opened(int open);
extern volatile int g_racacit_pad_family;   /* cellPad.c: 0 PlayStation or none, 1 Xbox-style, 2 Switch */

/* ---------------------------------------------------------------------------
 * State
 * -------------------------------------------------------------------------*/
static SDL_SpinLock s_lk;
#define LOCK()   SDL_AtomicLock(&s_lk)
#define UNLOCK() SDL_AtomicUnlock(&s_lk)

static int s_active;                 /* open: atomics (read on every thread)      */
static int s_req_open;               /* Select + R3: open at the next pump        */
static unsigned long long now_ms(void) { return (unsigned long long)SDL_GetTicks64(); }
static double now_s(void) { return (double)SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency(); }

/* What the title said about this frame (game thread, under the lock). */
static struct { int allowed; char why[64]; unsigned long long ms; } s_title;
static volatile unsigned s_caps;   /* RSX_PHOTO_CAP_*: the Scene rows the game can carry out */
void rsx_photo_title_caps(unsigned caps) { __atomic_store_n(&s_caps, caps, __ATOMIC_RELEASE); }

/* The options, as the panel sets them. */
typedef struct {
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
} ph_opts;
static const ph_opts k_defaults = { 1, 0, 0, 0,  0, 0, 50, 30, 60, 0, 0, 0, 0,  0, 100, 0, 0, 0, 0,
                                    0, 0, 0, 0,  0, 0, 0 };
static ph_opts s_o;
static int s_opts_init;

static const char* const k_filters[] = { "None", "Vivid", "Warm", "Cool", "Cinematic", "Vintage", "Sepia",
                                         "Black & white", "Noir", "Dreamy", "Retro", "Comic", "Infrared", "Neon" };
static const char* const k_aspects[] = { "Screen", "2.39:1 Cinema", "1.85:1 Film", "4:3 Classic", "1:1 Square",
                                         "4:5 Portrait", "9:16 Vertical" };
static const float k_aspect_val[] = { 0.0f, 2.39f, 1.85f, 4.0f / 3.0f, 1.0f, 0.8f, 9.0f / 16.0f };
static const char* const k_borders[] = { "None", "Thin white", "Polaroid", "Black", "Film strip", "Gallery" };
static const char* const k_speeds[] = { "Slow", "Normal", "Fast" };
static const char* const k_grids[] = { "Off", "Rule of thirds", "Centre", "Diagonals" };
static const char* const k_dofs[] = { "Off", "Tilt-shift", "Radial" };
static const char* const k_stamps[] = { "Off", "RACiT", "Date", "RACiT and date" };
static const char* const k_stamp_pos[] = { "Bottom right", "Bottom left", "Top right", "Top left" };
static const char* const k_times[] = { "Frozen", "Slow motion", "Running" };
static const char* const k_shown[] = { "Shown", "Hidden" };

/* The panel. */
enum { T_CAMERA, T_LENS, T_FILTERS, T_FRAME, T_SCENE, N_TABS };
static const char* const k_tab_names[N_TABS] = { "Camera", "Lens", "Filters", "Frame", "Scene" };
enum { RK_SLIDER, RK_ENUM, RK_ACTION };
enum { P_TAKE = 1, P_SPEED, P_FOV, P_ROLL, P_GRID, P_RESETCAM,
       P_EXPO, P_DOF, P_FOCUS, P_FOCUSW, P_BLUR, P_VIGN, P_CHROMA, P_GRAIN, P_SHARP,
       P_FILTER, P_FAMT, P_CONTRAST, P_SAT, P_TEMP, P_TINT, P_RESETLOOK,
       P_ASPECT, P_BORDER, P_STAMP, P_STAMPPOS,
       P_TIME, P_HERO, P_HUD, P_LEAVE };
typedef struct { int tab, id, kind; const char* label; int lo, hi, step; const char* const* names; const char* help; } ph_row;
static const ph_row k_prow[] = {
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
#define N_PROWS N_OF(k_prow)
static int s_tab, s_sel[N_TABS], s_ui_hidden, s_last_pad;   /* s_last_pad: footer names pad buttons */
static unsigned long long s_hidden_ms;                       /* when the panel was hidden (its hint fades) */

/* Input for the free camera (event thread writes, game thread reads; under the lock). */
enum { KB_W = 1, KB_A = 2, KB_S = 4, KB_D = 8, KB_Q = 16, KB_E = 32, KB_SHIFT = 64, KB_CTRL = 128,
       KB_Z = 256, KB_X = 512, KB_RMB = 1024 };
static struct { unsigned keys; int lx, ly, rx, ry, lt, rt, l3; int mdx, mdy, wheel; } s_in;
/* Held left / right on the panel repeats: what holds it (a key's scancode, or a
 * controller's instance and button), checked each pump -- a lost key-up
 * never leaves it running. */
static int s_rep_dir, s_rep_src, s_rep_code, s_rep_pad; static unsigned long long s_rep_next, s_rep_t0;
static void start_repeat(int dir, int src, int code, int pad)
{
    s_rep_dir = dir; s_rep_src = src; s_rep_code = code; s_rep_pad = pad;
    s_rep_t0 = now_ms(); s_rep_next = s_rep_t0 + 350;
}

/* The free camera (game thread; shown values under the lock). */
static struct {
    int init, fov_init;
    float pos[3], start[3], yaw, pitch;
    float game_fov;
    double last;
    unsigned long long view_ms;   /* the title's last rsx_photo_view (0: never since opening) */
    unsigned long long open_ms;
} s_cam;

/* Capture, toast, flash. */
static int s_cap_req;                      /* atomic */
static unsigned long long s_flash_ms;
static char s_toast[200]; static unsigned long long s_toast_ms;
static int s_saving;                       /* atomic: PNG threads at work */
/* Layout seen by the mouse: the panel's rows and tabs (window pixels). */
static struct { int x0, x1, rows_y0[16], rows_y1[16], row_idx[16], n, val_x0; int tab_x0[N_TABS], tab_x1[N_TABS], tab_y0, tab_y1; int px0, py0, px1, py1; float sx, sy; } s_hit;
/* The view and crop from the last pass (window pixels). */
static int s_view[4], s_crop[4];

static void toast(const char* msg)
{
    LOCK(); snprintf(s_toast, sizeof s_toast, "%s", msg); s_toast_ms = now_ms(); UNLOCK();
    fprintf(stderr, "[photo] %s%c", msg, 10);
}

int rsx_photo_active(void) { return __atomic_load_n(&s_active, __ATOMIC_ACQUIRE); }

/* ---------------------------------------------------------------------------
 * The title
 * -------------------------------------------------------------------------*/
void rsx_photo_title_allow(int allowed, const char* why_not)
{
    LOCK();
    s_title.allowed = allowed;
    snprintf(s_title.why, sizeof s_title.why, "%s", why_not ? why_not : "");
    s_title.ms = now_ms();
    UNLOCK();
}

static int title_allows(char* why, size_t n)
{
    LOCK();
    const int fresh = s_title.ms && now_ms() - s_title.ms < 750;
    const int ok = fresh && s_title.allowed;
    if (why) snprintf(why, n, "%s", !s_title.ms ? "this version of the game does not have it yet"
                                    : !fresh ? "the game is loading" : s_title.why);
    UNLOCK();
    return ok;
}

void rsx_photo_title_scene(rsx_photo_scene* out)
{
    memset(out, 0, sizeof *out);
    if (!rsx_photo_active()) return;
    LOCK();
    out->active = 1;
    out->time_mode = s_o.time_mode;
    out->hide_hero = s_o.hide_hero;
    out->hide_hud = s_o.hide_hud;
    UNLOCK();
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static float stick(int v) { const float f = (float)v / 32767.0f, dz = 0.16f;
                            if (fabsf(f) < dz) return 0.0f;
                            const float s = (fabsf(f) - dz) / (1.0f - dz); return (f < 0 ? -s : s) * fabsf(s); }

int rsx_photo_fov(float* fov)
{
    if (!rsx_photo_active()) { s_cam.fov_init = 0; return 0; }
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
int rsx_photo_view(float right[3], float up[3], float fwd[3], float pos[3])
{
    if (!rsx_photo_active()) { s_cam.init = 0; return 0; }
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
    }
    float dt = (float)(t - s_cam.last);
    s_cam.last = t;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;
    /* Look: right stick (rad/s) and the mouse while its right button is held. */
    const unsigned k = s_in.keys;
    s_cam.yaw += stick(s_in.rx) * 2.2f * dt + (float)s_in.mdx * 0.0022f;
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
    float r[3] = { cy, 0.0f, -sy };                   /* (0,1,0) x f, normalised */
    float u[3] = { f[1] * r[2] - f[2] * r[1], f[2] * r[0] - f[0] * r[2], f[0] * r[1] - f[1] * r[0] };   /* f x r */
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
    const float ra = (float)s_o.roll * (PI_F / 180.0f), cr = cosf(ra), sr = sinf(ra);
    for (int i = 0; i < 3; i++) {
        right[i] = r[i] * cr + u[i] * sr;
        up[i] = u[i] * cr - r[i] * sr;
        fwd[i] = f[i];
        pos[i] = s_cam.pos[i];
    }
    UNLOCK();
    return 1;
}

/* ---------------------------------------------------------------------------
 * Open, close, options
 * -------------------------------------------------------------------------*/
static void relative_mouse(int on);
static void opts_reset_look(void)
{
    s_o.exposure = k_defaults.exposure; s_o.dof = k_defaults.dof; s_o.focus = k_defaults.focus;
    s_o.focus_w = k_defaults.focus_w; s_o.blur = k_defaults.blur; s_o.vignette = k_defaults.vignette;
    s_o.chroma = k_defaults.chroma; s_o.grain = k_defaults.grain; s_o.sharpen = k_defaults.sharpen;
    s_o.filter = k_defaults.filter; s_o.filter_amt = k_defaults.filter_amt; s_o.contrast = k_defaults.contrast;
    s_o.saturation = k_defaults.saturation; s_o.temperature = k_defaults.temperature; s_o.tint = k_defaults.tint;
}

void rsx_photo_open(int open, const char* src)
{
    if (!rsx_photo_enabled()) return;
    open = open ? 1 : 0;
    if (open == rsx_photo_active()) return;
    if (open) {
        char why[64];
        if (!title_allows(why, sizeof why)) {
            char m[160]; snprintf(m, sizeof m, "Photo mode is not available now%s%s", why[0] ? ": " : "", why);
            toast(m); return;
        }
    }
    LOCK();
    if (!s_opts_init) { s_o = k_defaults; s_opts_init = 1; }
    if (open) {
        s_o.fov = 0; s_o.roll = 0;        /* the camera starts as the game's; the look stays from last time */
        s_o.time_mode = 0; s_o.hide_hero = 0; s_o.hide_hud = 0;   /* the scene as the game left it, paused */
        s_tab = T_CAMERA; s_sel[T_CAMERA] = 0;
        s_cam.init = 0; s_cam.fov_init = 0; s_cam.view_ms = 0; s_cam.open_ms = now_ms();
        memset(&s_in, 0, sizeof s_in);
        s_ui_hidden = 0; s_rep_dir = 0;
        s_toast[0] = 0;
    }
    UNLOCK();
    if (!open) relative_mouse(0);
    __atomic_store_n(&s_cap_req, 0, __ATOMIC_RELEASE);   /* a photo asked for is this session's */
    __atomic_store_n(&s_active, open, __ATOMIC_RELEASE);
    __atomic_store_n(&s_req_open, 0, __ATOMIC_RELEASE);
    fprintf(stderr, "[photo] photo mode %s (%s)%c", open ? "opened" : "closed", src ? src : "?", 10);
    rsx_host_ui_photo_opened(open);
}

void rsx_photo_request_open(void)
{
    if (!rsx_photo_enabled() || rsx_photo_active()) return;
    __atomic_store_n(&s_req_open, 1, __ATOMIC_RELEASE);
}
int rsx_photo_open_pending(void) { return __atomic_load_n(&s_req_open, __ATOMIC_ACQUIRE); }

static int* opt_ptr(int id)
{
    switch (id) {
    case P_SPEED: return &s_o.speed;     case P_FOV: return &s_o.fov;        case P_ROLL: return &s_o.roll;
    case P_GRID: return &s_o.grid;       case P_EXPO: return &s_o.exposure;  case P_DOF: return &s_o.dof;
    case P_FOCUS: return &s_o.focus;     case P_FOCUSW: return &s_o.focus_w; case P_BLUR: return &s_o.blur;
    case P_VIGN: return &s_o.vignette;   case P_CHROMA: return &s_o.chroma;  case P_GRAIN: return &s_o.grain;
    case P_SHARP: return &s_o.sharpen;   case P_FILTER: return &s_o.filter;  case P_FAMT: return &s_o.filter_amt;
    case P_CONTRAST: return &s_o.contrast; case P_SAT: return &s_o.saturation; case P_TEMP: return &s_o.temperature;
    case P_TINT: return &s_o.tint;       case P_ASPECT: return &s_o.aspect;  case P_BORDER: return &s_o.border;
    case P_STAMP: return &s_o.stamp;     case P_STAMPPOS: return &s_o.stamp_pos; case P_TIME: return &s_o.time_mode;
    case P_HERO: return &s_o.hide_hero;  case P_HUD: return &s_o.hide_hud;
    default: return NULL;
    }
}
static int opt_default(int id)
{
    ph_opts d = k_defaults;
    LOCK(); const float gf = s_cam.game_fov; UNLOCK();
    if (id == P_FOV) return (int)(gf + 0.5f);
    int* p = opt_ptr(id);
    if (!p) return 0;
    return *(int*)((char*)&d + ((char*)p - (char*)&s_o));
}

/* The rows of tab `t`: indexes into k_prow. */
static int tab_rows(int t, int* idx, int cap)
{
    const unsigned caps = __atomic_load_n(&s_caps, __ATOMIC_ACQUIRE);
    int n = 0;
    for (int i = 0; i < N_PROWS && n < cap; i++) {
        if (k_prow[i].tab != t) continue;
        if (k_prow[i].id == P_TIME && !(caps & RSX_PHOTO_CAP_TIME)) continue;
        if (k_prow[i].id == P_HERO && !(caps & RSX_PHOTO_CAP_HERO)) continue;
        idx[n++] = i;
    }
    return n;
}
static const ph_row* sel_row(void)
{
    int idx[16]; const int n = tab_rows(s_tab, idx, 16);
    if (!n) return NULL;
    if (s_sel[s_tab] < 0) s_sel[s_tab] = 0;
    if (s_sel[s_tab] >= n) s_sel[s_tab] = n - 1;
    return &k_prow[idx[s_sel[s_tab]]];
}

static void request_capture(void)
{
    if (__atomic_load_n(&s_saving, __ATOMIC_ACQUIRE) > 2) { toast("Still saving the last photos..."); return; }
    __atomic_store_n(&s_cap_req, 1, __ATOMIC_RELEASE);
}

static void reset_camera(void) { LOCK(); s_cam.init = 0; s_o.roll = 0; s_o.fov = (int)(s_cam.game_fov + 0.5f); UNLOCK(); }

/* Step the selected row (dir -1 / +1); `enter`: Enter / Cross on it. */
static void row_step(const ph_row* r, int dir, int enter)
{
    if (!r) return;
    if (r->kind == RK_ACTION) {
        if (!enter) return;
        switch (r->id) {
        case P_TAKE: request_capture(); break;
        case P_RESETCAM: reset_camera(); break;
        case P_RESETLOOK: LOCK(); opts_reset_look(); UNLOCK(); break;
        case P_LEAVE: rsx_photo_open(0, "Leave photo mode"); break;
        default: break;
        }
        return;
    }
    if (enter && r->kind == RK_SLIDER) return;
    LOCK();
    int* p = opt_ptr(r->id);
    if (p) {
        if (r->kind == RK_ENUM) { const int n = r->hi - r->lo + 1; *p = r->lo + (((*p - r->lo) + (dir ? dir : 1)) % n + n) % n; }
        else { *p += dir * r->step; if (*p < r->lo) *p = r->lo; if (*p > r->hi) *p = r->hi; }
    }
    UNLOCK();
}

static void move_row(int d)
{
    int idx[16]; const int n = tab_rows(s_tab, idx, 16);
    if (n) s_sel[s_tab] = ((s_sel[s_tab] + d) % n + n) % n;
}
static void set_tab(int t) { s_tab = ((t % N_TABS) + N_TABS) % N_TABS; s_rep_dir = 0; }

/* ---------------------------------------------------------------------------
 * Input
 * -------------------------------------------------------------------------*/
static unsigned key_bit(SDL_Keycode k)
{
    switch (k) {
    case SDLK_w: return KB_W; case SDLK_a: return KB_A; case SDLK_s: return KB_S; case SDLK_d: return KB_D;
    case SDLK_q: return KB_Q; case SDLK_e: return KB_E; case SDLK_LSHIFT: case SDLK_RSHIFT: return KB_SHIFT;
    case SDLK_LCTRL: case SDLK_RCTRL: return KB_CTRL; case SDLK_z: return KB_Z; case SDLK_x: return KB_X;
    default: return 0;
    }
}

static void relative_mouse(int on)
{
    const SDL_bool want = on ? SDL_TRUE : SDL_FALSE;
    if (SDL_GetRelativeMouseMode() != want) SDL_SetRelativeMouseMode(want);
}

/* A row or tab under the mouse (window points). */
static int mouse_hit(int wx, int wy, int* tab, int* row, int* on_value)
{
    LOCK();
    const float x = (float)wx * s_hit.sx, y = (float)wy * s_hit.sy;
    int t = -1, r = -1;
    if (y >= (float)s_hit.tab_y0 && y < (float)s_hit.tab_y1)
        for (int k = 0; k < N_TABS; k++) if (x >= (float)s_hit.tab_x0[k] && x < (float)s_hit.tab_x1[k]) t = k;
    if (x >= (float)s_hit.x0 && x < (float)s_hit.x1)
        for (int i = 0; i < s_hit.n; i++) if (y >= (float)s_hit.rows_y0[i] && y < (float)s_hit.rows_y1[i]) r = s_hit.row_idx[i];
    if (on_value) *on_value = x >= (float)s_hit.val_x0 ? (x >= (float)(s_hit.val_x0 + s_hit.x1) * 0.5f ? 1 : -1) : 0;
    const int in_panel = x >= (float)s_hit.px0 && x < (float)s_hit.px1 && y >= (float)s_hit.py0 && y < (float)s_hit.py1;
    UNLOCK();
    *tab = t; *row = r;
    return in_panel && !s_ui_hidden;
}

int rsx_photo_event(const SDL_Event* e)
{
    if (!rsx_photo_enabled()) return 0;
    if (!rsx_photo_active()) {
        if (e->type == SDL_KEYDOWN && !e->key.repeat && e->key.keysym.sym == SDLK_F2) { rsx_photo_open(1, "F2"); return 1; }
        return 0;
    }
    switch (e->type) {
    case SDL_KEYDOWN: {
        const SDL_Keycode k = e->key.keysym.sym;
        if (k == SDLK_F11 || (k == SDLK_RETURN && (e->key.keysym.mod & KMOD_ALT))) return 0;   /* fullscreen: the overlay's */
        s_last_pad = 0;
        const unsigned b = key_bit(k);
        if (b) { LOCK(); s_in.keys |= b; UNLOCK(); return 1; }
        if (e->key.repeat && k != SDLK_UP && k != SDLK_DOWN) return 1;
        switch (k) {
        case SDLK_ESCAPE: case SDLK_F2: rsx_photo_open(0, k == SDLK_F2 ? "F2" : "Esc"); break;
        case SDLK_h: s_ui_hidden = !s_ui_hidden; s_hidden_ms = now_ms(); break;
        case SDLK_p: case SDLK_F12: request_capture(); break;
        case SDLK_r: reset_camera(); break;
        case SDLK_TAB: set_tab(s_tab + ((e->key.keysym.mod & KMOD_SHIFT) ? -1 : 1)); break;
        case SDLK_PAGEUP: case SDLK_LEFTBRACKET: set_tab(s_tab - 1); break;
        case SDLK_PAGEDOWN: case SDLK_RIGHTBRACKET: set_tab(s_tab + 1); break;
        case SDLK_1: case SDLK_2: case SDLK_3: case SDLK_4: case SDLK_5: set_tab((int)(k - SDLK_1)); break;
        case SDLK_UP: move_row(-1); break;
        case SDLK_DOWN: move_row(+1); break;
        case SDLK_LEFT: case SDLK_RIGHT: {
            const int d = k == SDLK_LEFT ? -1 : 1;
            row_step(sel_row(), d, 0); start_repeat(d, 1, (int)e->key.keysym.scancode, 0);
            break; }
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: row_step(sel_row(), +1, 1); break;
        case SDLK_BACKSPACE: case SDLK_DELETE: {
            const ph_row* r = sel_row();
            if (r && r->kind != RK_ACTION) { const int d = opt_default(r->id); LOCK(); int* p = opt_ptr(r->id); if (p) *p = d; UNLOCK(); }
            break; }
        default: break;
        }
        return 1; }
    case SDL_KEYUP: {
        const unsigned b = key_bit(e->key.keysym.sym);
        if (b) { LOCK(); s_in.keys &= ~b; UNLOCK(); }
        if (e->key.keysym.sym == SDLK_LEFT || e->key.keysym.sym == SDLK_RIGHT) s_rep_dir = 0;
        return 1; }
    case SDL_CONTROLLERBUTTONDOWN: {
        s_last_pad = 1;
        switch (e->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_B: case SDL_CONTROLLER_BUTTON_GUIDE: case SDL_CONTROLLER_BUTTON_TOUCHPAD:
        case SDL_CONTROLLER_BUTTON_START:
            rsx_photo_open(0, "controller"); break;
        case SDL_CONTROLLER_BUTTON_X: request_capture(); break;
        case SDL_CONTROLLER_BUTTON_Y: s_ui_hidden = !s_ui_hidden; s_hidden_ms = now_ms(); break;
        case SDL_CONTROLLER_BUTTON_A: row_step(sel_row(), +1, 1); break;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: set_tab(s_tab - 1); break;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: set_tab(s_tab + 1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP: move_row(-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: move_row(+1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: {
            const int d = e->cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_LEFT ? -1 : 1;
            row_step(sel_row(), d, 0); start_repeat(d, 2, e->cbutton.button, (int)e->cbutton.which);
            break; }
        case SDL_CONTROLLER_BUTTON_LEFTSTICK: LOCK(); s_in.l3 = 1; UNLOCK(); break;
        case SDL_CONTROLLER_BUTTON_RIGHTSTICK: reset_camera(); break;
        default: break;
        }
        return 1; }
    case SDL_CONTROLLERBUTTONUP:
        if (e->cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSTICK) { LOCK(); s_in.l3 = 0; UNLOCK(); }
        if (e->cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_LEFT || e->cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT) s_rep_dir = 0;
        return 1;
    case SDL_CONTROLLERAXISMOTION: {
        const int v = e->caxis.value;
        LOCK();
        switch (e->caxis.axis) {
        case SDL_CONTROLLER_AXIS_LEFTX: s_in.lx = v; break;
        case SDL_CONTROLLER_AXIS_LEFTY: s_in.ly = v; break;
        case SDL_CONTROLLER_AXIS_RIGHTX: s_in.rx = v; break;
        case SDL_CONTROLLER_AXIS_RIGHTY: s_in.ry = v; break;
        case SDL_CONTROLLER_AXIS_TRIGGERLEFT: s_in.lt = v; break;
        case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: s_in.rt = v; break;
        default: break;
        }
        UNLOCK();
        if (abs(v) > 12000) s_last_pad = 1;
        return 1; }
    case SDL_MOUSEMOTION:
        if (e->motion.which == SDL_TOUCH_MOUSEID) return 1;
        if (SDL_GetRelativeMouseMode()) { LOCK(); s_in.mdx += e->motion.xrel; s_in.mdy += e->motion.yrel; UNLOCK(); return 1; }
        {   int t, r;
            if (mouse_hit(e->motion.x, e->motion.y, &t, &r, NULL) && r >= 0) {
                int idx[16]; const int n = tab_rows(s_tab, idx, 16);
                for (int i = 0; i < n; i++) if (idx[i] == r) s_sel[s_tab] = i;
            } }
        return 1;
    case SDL_MOUSEBUTTONDOWN:
        if (e->button.which == SDL_TOUCH_MOUSEID) return 1;
        s_last_pad = 0;
        if (e->button.button == SDL_BUTTON_RIGHT) { LOCK(); s_in.keys |= KB_RMB; s_in.mdx = s_in.mdy = 0; UNLOCK(); relative_mouse(1); return 1; }
        if (e->button.button == SDL_BUTTON_LEFT) {
            int t, r, v;
            if (!mouse_hit(e->button.x, e->button.y, &t, &r, &v)) return 1;
            if (t >= 0) { set_tab(t); return 1; }
            if (r >= 0) {
                int idx[16]; const int n = tab_rows(s_tab, idx, 16);
                for (int i = 0; i < n; i++) if (idx[i] == r) s_sel[s_tab] = i;
                const ph_row* row = &k_prow[r];
                if (row->kind == RK_ACTION) row_step(row, +1, 1);
                else if (v) row_step(row, v, 0);
                else if (row->kind == RK_ENUM) row_step(row, +1, 0);
            }
        }
        return 1;
    case SDL_MOUSEBUTTONUP:
        if (e->button.button == SDL_BUTTON_RIGHT) { LOCK(); s_in.keys &= ~KB_RMB; UNLOCK(); relative_mouse(0); }
        return 1;
    case SDL_MOUSEWHEEL: {
        int x = 0, y = 0, t, r, v;
        SDL_GetMouseState(&x, &y);
        if (!SDL_GetRelativeMouseMode() && mouse_hit(x, y, &t, &r, &v) && r >= 0) {
            const ph_row* row = &k_prow[r];
            if (row->kind != RK_ACTION && e->wheel.y) row_step(row, e->wheel.y > 0 ? 1 : -1, 0);
            return 1;
        }
        LOCK(); s_in.wheel += e->wheel.y; UNLOCK();
        return 1; }
    case SDL_WINDOWEVENT:
        if (e->window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            LOCK(); memset(&s_in, 0, sizeof s_in); UNLOCK();
            relative_mouse(0); s_rep_dir = 0;
        }
        return 0;   /* the overlay sees window events too */
    default:
        return 0;
    }
}

/* rsx_host_ui.c's test hook ("hold <ms> <key>") holds keys for the camera too. */
int rsx_host_ui_test_key(int key);

void rsx_photo_pump(void)
{
    if (!rsx_photo_enabled()) return;
    /* Opened with the controller (qfb_ui.cpp's Select + R3): the footer names the pad's buttons from the start, not
     * WASD / P / H until the first pad press (run photo2, 2026-12-15). */
    if (__atomic_load_n(&s_req_open, __ATOMIC_ACQUIRE)) { s_last_pad = 1; rsx_photo_open(1, "Select + R3"); }
    if (!rsx_photo_active()) return;
    /* Hold to repeat on the panel: after 0.35 s, 16 steps a second, 40 after 1.5 s. */
    if (s_rep_dir) {
        int held = 0;
        if (s_rep_src == 1) { int nk = 0; const Uint8* ks = SDL_GetKeyboardState(&nk); held = ks && s_rep_code < nk && ks[s_rep_code]; }
        else if (s_rep_src == 2) held = qfb_ui_pad_held(s_rep_code);   /* QfB: the pad's state from qfb_ui.cpp */
        const unsigned long long t = now_ms();
        if (!held) s_rep_dir = 0;
        else if (t >= s_rep_next) {
            const ph_row* r = sel_row();
            if (r && r->kind == RK_SLIDER) row_step(r, s_rep_dir, 0);
            s_rep_next = t + (t - s_rep_t0 > 1500 ? 25 : 60);   /* faster the longer it is held */
        }
    }
    {   /* test keys (agent runs): the camera's keys, held for a while */
        static const struct { int sc; unsigned bit; } tk[] = {
            { SDL_SCANCODE_W, KB_W }, { SDL_SCANCODE_A, KB_A }, { SDL_SCANCODE_S, KB_S }, { SDL_SCANCODE_D, KB_D },
            { SDL_SCANCODE_Q, KB_Q }, { SDL_SCANCODE_E, KB_E } };
        static unsigned held;
        unsigned now_held = 0;
        if (rsx_host_ui_test_key(-1))
            for (int i = 0; i < N_OF(tk); i++) if (rsx_host_ui_test_key(tk[i].sc)) now_held |= tk[i].bit;
        if (now_held != held) {
            LOCK(); s_in.keys = (s_in.keys & ~held) | now_held; UNLOCK();
            held = now_held;
        }
    }
    {   /* the free camera needs the title's hook: say so when it never comes */
        LOCK();
        const unsigned long long t = now_ms(), vm = s_cam.view_ms, om = s_cam.open_ms;
        UNLOCK();
        static unsigned long long said;
        if (!vm && om && t - om > 1500 && said != om) {
            said = om;
            toast("The free camera is not available in this version of the game");
        }
    }
    /* Photo mode closes when the game leaves play (a load, a movie). */
    if (!title_allows(NULL, 0)) rsx_photo_open(0, "the game left play");
}

/* ---------------------------------------------------------------------------
 * The photo pass and the capture
 * -------------------------------------------------------------------------*/
int rsx_photo_pass(float par[24], int gw, int gh, int crop[4])
{
    if (!rsx_photo_active() || gw <= 0 || gh <= 0) return 0;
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

/* The pass reports the view (where the game's picture is in the window) so
 * the panel and the decorations can find the frame. */
void rsx_photo_set_view(const int view[4], const int crop[4])
{
    LOCK();
    for (int i = 0; i < 4; i++) s_view[i] = view[i];
    s_crop[0] = view[0] + crop[0]; s_crop[1] = view[1] + crop[1]; s_crop[2] = crop[2]; s_crop[3] = crop[3];
    UNLOCK();
}

/* QfB: the frame's crop in the window as rsx_photo_set_view last placed it (src/ui/qfb_ui.cpp draws the decorations
 * into the photo from it). 0 while photo mode is closed. */
int rsx_photo_capture_crop(int crop[4])
{
    if (!rsx_photo_active()) return 0;
    LOCK();
    for (int i = 0; i < 4; i++) crop[i] = s_crop[i];
    UNLOCK();
    return 1;
}

int rsx_photo_take_request(void)
{
    if (!rsx_photo_active()) { __atomic_store_n(&s_cap_req, 0, __ATOMIC_RELEASE); return 0; }
    if (!__atomic_exchange_n(&s_cap_req, 0, __ATOMIC_ACQ_REL)) return 0;
    LOCK(); s_flash_ms = now_ms(); UNLOCK();
    return 1;
}

static void photo_dir(char* out, size_t n)
{
    const char* e = getenv("RACACIT_PHOTO_DIR");
    if (e && *e) { snprintf(out, n, "%s", e); return; }
    /* Beside the launcher's data folder (<game>\data\settings.txt -> <game>\photos),
     * else beside the settings file, else in the working folder. */
    const char* s = getenv("RACACIT_SETTINGS_FILE");
    if (s && *s) {
        snprintf(out, n, "%s", s);
        char* cut = NULL;
        for (char* p = out; *p; p++) if (*p == '/' || *p == '\\') cut = p;
        if (cut) {
            *cut = 0;
            char* up = NULL;
            for (char* p = out; *p; p++) if (*p == '/' || *p == '\\') up = p;
            if (up) {
                char last[8] = { 0 };
                for (int i = 0; i < 7 && up[1 + i]; i++) last[i] = (char)(up[1 + i] | 0x20);
                if (!strcmp(last, "data")) cut = up;
            }
            snprintf(cut, n - (size_t)(cut - out), "/photos");
            return;
        }
    }
    snprintf(out, n, "photos");
}

static void local_tm(struct tm* out)
{
    const time_t t = time(NULL);
#if defined(_MSC_VER)
    localtime_s(out, &t);
#elif defined(_WIN32)
    const struct tm* p = localtime(&t);   /* per thread in the Windows C runtime */
    if (p) *out = *p; else memset(out, 0, sizeof *out);
#else
    localtime_r(&t, out);
#endif
}

static FILE* fopen_utf8(const char* path, const char* mode)
{
#ifdef _WIN32
    wchar_t wp[1024], wm[8];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 1024) > 0 && MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, 8) > 0)
        return _wfopen(wp, wm);
#endif
    return fopen(path, mode);
}
static void make_dir(const char* path)
{
#ifdef _WIN32
    wchar_t wp[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 1024) > 0) CreateDirectoryW(wp, NULL);
#else
    mkdir(path, 0755);
#endif
}

typedef struct { unsigned char* rgb; int w, h; char path[600], shown[200]; } ph_job;
static void png_out(void* ctx, void* data, int size) { fwrite(data, 1, (size_t)size, (FILE*)ctx); }
static int SDLCALL save_thread(void* p)
{
    ph_job* j = (ph_job*)p;
    FILE* f = fopen_utf8(j->path, "wb");
    int ok = 0;
    if (f) {
        ok = stbi_write_png_to_func(png_out, f, j->w, j->h, 3, j->rgb, j->w * 3) != 0;
        ok = fclose(f) == 0 && ok;
    }
    char m[260];
    if (ok) snprintf(m, sizeof m, "Photo saved: %s", j->shown);
    else snprintf(m, sizeof m, "Could not save the photo (%s)", j->path);
    toast(m);
    free(j->rgb); free(j);
    __atomic_fetch_sub(&s_saving, 1, __ATOMIC_ACQ_REL);
    return 0;
}

void rsx_photo_save(const unsigned char* rgba, int w, int h, int stride, const int crop[4])
{
    int x0 = crop[0], y0 = crop[1], cw = crop[2], ch = crop[3];
    if (x0 < 0) { cw += x0; x0 = 0; }
    if (y0 < 0) { ch += y0; y0 = 0; }
    if (x0 + cw > w) cw = w - x0;
    if (y0 + ch > h) ch = h - y0;
    if (cw <= 0 || ch <= 0) { toast("Could not save the photo (empty frame)"); return; }
    ph_job* j = (ph_job*)calloc(1, sizeof *j);
    if (!j) return;
    j->rgb = (unsigned char*)malloc((size_t)cw * (size_t)ch * 3);
    if (!j->rgb) { free(j); return; }
    for (int y = 0; y < ch; y++) {
        const unsigned char* s = rgba + (size_t)(y0 + y) * (size_t)stride + (size_t)x0 * 4;
        unsigned char* d = j->rgb + (size_t)y * (size_t)cw * 3;
        for (int x = 0; x < cw; x++) { d[x * 3] = s[x * 4]; d[x * 3 + 1] = s[x * 4 + 1]; d[x * 3 + 2] = s[x * 4 + 2]; }
    }
    j->w = cw; j->h = ch;
    char dir[480]; photo_dir(dir, sizeof dir);
    make_dir(dir);
    struct tm tmv; local_tm(&tmv);
    char name[64];
    snprintf(name, sizeof name, "RACiT_%04d%02d%02d_%02d%02d%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    static char last[64]; static int seq;
    if (!strcmp(last, name)) seq++; else { seq = 0; snprintf(last, sizeof last, "%s", name); }
    char file[96];
    if (seq) snprintf(file, sizeof file, "%s_%d.png", name, seq + 1); else snprintf(file, sizeof file, "%s.png", name);
    snprintf(j->path, sizeof j->path, "%s/%s", dir, file);
    {   /* the folder's own name, as it really is (RACACIT_PHOTO_DIR may move it) */
        const char* leaf = dir;
        for (const char* p = dir; *p; p++) if ((*p == '/' || *p == '\\') && p[1]) leaf = p + 1;
        int ln = (int)strlen(leaf);
        while (ln > 0 && (leaf[ln - 1] == '/' || leaf[ln - 1] == '\\')) ln--;
        snprintf(j->shown, sizeof j->shown, "%.*s/%s (%dx%d)", ln, leaf, file, cw, ch);
    }
    __atomic_fetch_add(&s_saving, 1, __ATOMIC_ACQ_REL);
    SDL_Thread* th = SDL_CreateThread(save_thread, "photo save", j);
    if (th) SDL_DetachThread(th);
    else save_thread(j);
}

/* ---------------------------------------------------------------------------
 * The overlay
 * -------------------------------------------------------------------------*/
typedef struct { rsx_ui_vtx* v; int n, cap; const rsx_ui_font* f; float aw, ah; } po;
static uint32_t rgba(int r, int g, int b, int a) { return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24); }
static void pq(po* o, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t c)
{
    if (o->n + 6 > o->cap) return;
    rsx_ui_vtx* v = o->v + o->n;
    v[0] = (rsx_ui_vtx){ x0, y0, u0, v0, c }; v[1] = (rsx_ui_vtx){ x1, y0, u1, v0, c };
    v[2] = (rsx_ui_vtx){ x1, y1, u1, v1, c }; v[3] = v[0]; v[4] = v[2];
    v[5] = (rsx_ui_vtx){ x0, y1, u0, v1, c };
    o->n += 6;
}
static void prect(po* o, float x0, float y0, float x1, float y1, uint32_t c)
{
    const float u = 2.0f / o->aw, v = 2.0f / o->ah;
    pq(o, x0, y0, x1, y1, u, v, u, v, c);
}
static float ptw(const rsx_ui_font* f, const char* s)
{
    float w = 0.0f;
    for (; *s; s++) { const unsigned c = (unsigned char)*s; if (c >= 32 && c < 127) w += (float)f->g[c - 32].adv; }
    return w;
}
static void ptext(po* o, float x, float y, const char* s, uint32_t c)
{
    const rsx_ui_font* f = o->f;
    const float iw = 1.0f / o->aw, ih = 1.0f / o->ah;
    for (; *s; s++) {
        const unsigned ch = (unsigned char)*s;
        if (ch < 32 || ch >= 127) continue;
        const rsx_ui_glyph* g = &f->g[ch - 32];
        if (ch != ' ')
            pq(o, x + g->xoff, y, x + g->xoff + g->w, y + g->h, g->x * iw, g->y * ih, (g->x + g->w) * iw, (g->y + g->h) * ih, c);
        x += (float)g->adv;
    }
}
static void ptext_shadow(po* o, float x, float y, const char* s, uint32_t c)
{
    const float d = o->f->px > 24 ? 2.0f : 1.0f;
    ptext(o, x + d, y + d, s, rgba(0, 0, 0, (int)((c >> 24) * 0.7f)));
    ptext(o, x, y, s, c);
}
static void pline(po* o, float x0, float y0, float x1, float y1, float th, uint32_t c)
{
    if (fabsf(x1 - x0) < 0.5f || fabsf(y1 - y0) < 0.5f) { prect(o, fminf(x0, x1) - th * 0.5f, fminf(y0, y1) - th * 0.5f,
                                                              fmaxf(x0, x1) + th * 0.5f, fmaxf(y0, y1) + th * 0.5f, c); return; }
    /* a diagonal: short steps */
    const int n = (int)(fmaxf(fabsf(x1 - x0), fabsf(y1 - y0)) / (th * 1.5f)) + 1;
    for (int i = 0; i < n; i++) {
        const float t0 = (float)i / (float)n, t1 = (float)(i + 1) / (float)n;
        const float ax = x0 + (x1 - x0) * t0, ay = y0 + (y1 - y0) * t0, bx = x0 + (x1 - x0) * t1, by = y0 + (y1 - y0) * t1;
        prect(o, fminf(ax, bx) - th * 0.5f, fminf(ay, by) - th * 0.5f, fmaxf(ax, bx) + th * 0.5f, fmaxf(ay, by) + th * 0.5f, c);
    }
}

static const char* pad_name(int which)
{
    /* 0 photo, 1 hide, 2 leave, 3 select, 4 pages */
    static const char* const k[3][5] = {
        { "Square", "Triangle", "Circle", "Cross", "L1 R1" },
        { "X",      "Y",        "B",      "A",     "LB RB" },
        { "Y",      "X",        "A",      "B",     "L R" },
    };
    const int f = g_racacit_pad_family;
    return k[f == 1 ? 1 : f == 2 ? 2 : 0][which];
}

static void value_str(const ph_row* r, const ph_opts* o, char* b, size_t n)
{
    const int* p;
    switch (r->id) {
    case P_FOV: snprintf(b, n, "%d deg", o->fov); return;
    case P_ROLL: snprintf(b, n, "%+d deg", o->roll); return;
    case P_EXPO: snprintf(b, n, "%+.1f EV", (double)o->exposure / 10.0); return;
    default: break;
    }
    p = (const int*)((const char*)o + ((char*)opt_ptr(r->id) - (char*)&s_o));
    if (r->kind == RK_ENUM && r->names) snprintf(b, n, "%s", r->names[*p - r->lo]);
    else if (r->id == P_CONTRAST || r->id == P_SAT || r->id == P_TEMP || r->id == P_TINT) snprintf(b, n, "%+d", *p);
    else snprintf(b, n, "%d", *p);
}

/* The decorations the photo holds: border and stamp, inside the crop. */
static void decorations(po* o, const ph_opts* op, const int c[4])
{
    const float x0 = (float)c[0], y0 = (float)c[1], x1 = (float)(c[0] + c[2]), y1 = (float)(c[1] + c[3]);
    const float m = fminf((float)c[2], (float)c[3]);
    const uint32_t white = rgba(244, 241, 234, 255), black = rgba(8, 8, 10, 255);
    float sx0 = x0, sy0 = y0, sx1 = x1, sy1 = y1;   /* the picture's area left inside the border (the stamp goes there) */
    int stamp_dark = 0;
    switch (op->border) {
    case 1: {   /* thin white line, inset */
        const float in = m * 0.035f, th = fmaxf(2.0f, m * 0.006f);
        prect(o, x0 + in, y0 + in, x1 - in, y0 + in + th, white); prect(o, x0 + in, y1 - in - th, x1 - in, y1 - in, white);
        prect(o, x0 + in, y0 + in, x0 + in + th, y1 - in, white); prect(o, x1 - in - th, y0 + in, x1 - in, y1 - in, white);
        sx0 += in; sy0 += in; sx1 -= in; sy1 -= in;
        break; }
    case 2: {   /* polaroid: white margins, a deep one below */
        const float s = m * 0.045f, b = m * 0.16f;
        prect(o, x0, y0, x1, y0 + s, white); prect(o, x0, y1 - b, x1, y1, white);
        prect(o, x0, y0 + s, x0 + s, y1 - b, white); prect(o, x1 - s, y0 + s, x1, y1 - b, white);
        sx0 = x0; sx1 = x1; sy0 = y1 - b; sy1 = y1; stamp_dark = 1;
        break; }
    case 3: {   /* black mat */
        const float s = m * 0.04f;
        prect(o, x0, y0, x1, y0 + s, black); prect(o, x0, y1 - s, x1, y1, black);
        prect(o, x0, y0 + s, x0 + s, y1 - s, black); prect(o, x1 - s, y0 + s, x1, y1 - s, black);
        sx0 += s; sy0 += s; sx1 -= s; sy1 -= s;
        break; }
    case 4: {   /* film strip: black bands with sprocket holes, and the edge print */
        const float band = m * 0.11f, hole_h = band * 0.36f, hole_w = band * 0.26f, pitch = band * 0.52f;
        prect(o, x0, y0, x1, y0 + band, black); prect(o, x0, y1 - band, x1, y1, black);
        for (float x = x0 + pitch * 0.4f; x + hole_w < x1; x += pitch) {
            prect(o, x, y0 + band * 0.32f, x + hole_w, y0 + band * 0.32f + hole_h, rgba(214, 208, 196, 255));
            prect(o, x, y1 - band * 0.32f - hole_h, x + hole_w, y1 - band * 0.32f, rgba(214, 208, 196, 255));
        }
        const char* print = "RACiT 400   >  24";
        ptext(o, x0 + m * 0.03f, y0 + band + (float)o->f->line_h * 0.15f, print, rgba(255, 150, 40, 200));
        sy0 += band; sy1 -= band;
        break; }
    case 5: {   /* gallery: wide white mat and a thin dark line */
        const float s = m * 0.07f, th = fmaxf(1.5f, m * 0.003f);
        prect(o, x0, y0, x1, y0 + s, white); prect(o, x0, y1 - s, x1, y1, white);
        prect(o, x0, y0 + s, x0 + s, y1 - s, white); prect(o, x1 - s, y0 + s, x1, y1 - s, white);
        const uint32_t ln = rgba(60, 58, 54, 255);
        prect(o, x0 + s - th, y0 + s - th, x1 - s + th, y0 + s, ln); prect(o, x0 + s - th, y1 - s, x1 - s + th, y1 - s + th, ln);
        prect(o, x0 + s - th, y0 + s, x0 + s, y1 - s, ln); prect(o, x1 - s, y0 + s, x1 - s + th, y1 - s, ln);
        sx0 += s; sy0 += s; sx1 -= s; sy1 -= s;
        break; }
    default: break;
    }
    if (!op->stamp) return;
    char date[32] = "";
    { struct tm tmv; local_tm(&tmv);
      static const char* const mon[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
      snprintf(date, sizeof date, "%d %s %d", tmv.tm_mday, mon[tmv.tm_mon], tmv.tm_year + 1900); }
    const rsx_ui_font* f = o->f;
    const float lh = (float)f->line_h, pad = lh * 0.6f;
    const char* name = "RACiT";
    const float nw = (op->stamp & 1) ? ptw(f, name) : 0.0f, dw = (op->stamp & 2) ? ptw(f, date) : 0.0f;
    const float gap = (nw > 0.0f && dw > 0.0f) ? lh * 0.6f : 0.0f;
    const float w = nw + gap + dw;
    float x, y;
    if (op->border == 2) {   /* on the polaroid's bottom margin, centred */
        x = (sx0 + sx1 - w) * 0.5f; y = (sy0 + sy1 - lh) * 0.5f;
    } else {
        const int right = op->stamp_pos == 0 || op->stamp_pos == 2, bottom = op->stamp_pos < 2;
        x = right ? sx1 - pad - w : sx0 + pad;
        y = bottom ? sy1 - pad - lh : sy0 + pad;
    }
    const uint32_t tc = stamp_dark ? rgba(46, 44, 40, 255) : rgba(255, 255, 255, 235);
    if (op->stamp & 1) {
        if (stamp_dark) ptext(o, x, y, name, rgba(214, 110, 24, 255));
        else ptext_shadow(o, x, y, name, rgba(255, 168, 64, 245));
        prect(o, x, y + lh * 0.98f, x + nw, y + lh * 0.98f + fmaxf(2.0f, lh * 0.07f), stamp_dark ? rgba(214, 110, 24, 255) : rgba(255, 168, 64, 230));
    }
    if (op->stamp & 2) {
        if (stamp_dark) ptext(o, x + nw + gap, y, date, tc); else ptext_shadow(o, x + nw + gap, y, date, tc);
    }
}

static void grid(po* o, int mode, const int c[4])
{
    const float x0 = (float)c[0], y0 = (float)c[1], w = (float)c[2], h = (float)c[3];
    const uint32_t col = rgba(255, 255, 255, 110);
    const float th = fmaxf(1.0f, h / 720.0f);
    if (mode == 1) {
        for (int k = 1; k < 3; k++) {
            pline(o, x0 + w * k / 3.0f, y0, x0 + w * k / 3.0f, y0 + h, th, col);
            pline(o, x0, y0 + h * k / 3.0f, x0 + w, y0 + h * k / 3.0f, th, col);
        }
    } else if (mode == 2) {
        pline(o, x0 + w * 0.5f, y0, x0 + w * 0.5f, y0 + h, th, col);
        pline(o, x0, y0 + h * 0.5f, x0 + w, y0 + h * 0.5f, th, col);
        const float s = h * 0.03f;
        prect(o, x0 + w * 0.5f - s, y0 + h * 0.5f - th, x0 + w * 0.5f + s, y0 + h * 0.5f + th, rgba(255, 170, 60, 200));
    } else if (mode == 3) {
        pline(o, x0, y0, x0 + w, y0 + h, th, col);
        pline(o, x0 + w, y0, x0, y0 + h, th, col);
        pline(o, x0, y0 + h * 0.5f, x0 + w, y0 + h * 0.5f, th, rgba(255, 255, 255, 60));
    }
}

int rsx_photo_visible(void)
{
    if (rsx_photo_active()) return 1;
    LOCK(); const int t = s_toast[0] && now_ms() - s_toast_ms < 4000; UNLOCK();
    return t;
}

static void toast_build(po* o, int sw, int sh)
{
    LOCK();
    char msg[200]; snprintf(msg, sizeof msg, "%s", s_toast);
    const unsigned long long age = now_ms() - s_toast_ms;
    UNLOCK();
    if (!msg[0] || age > 4000) return;
    const rsx_ui_font* f = o->f;
    const float lh = (float)f->line_h, pad = lh * 0.55f;
    const float a = age > 3400 ? (float)(4000 - age) / 600.0f : 1.0f;
    const float w = ptw(f, msg) + pad * 2.0f;
    const float x0 = ((float)sw - w) * 0.5f, y0 = (float)sh * 0.06f;
    prect(o, x0, y0, x0 + w, y0 + lh + pad * 1.4f, rgba(16, 18, 26, (int)(225 * a)));
    prect(o, x0, y0, x0 + fmaxf(3.0f, lh * 0.12f), y0 + lh + pad * 1.4f, rgba(242, 140, 40, (int)(255 * a)));
    ptext(o, x0 + pad, y0 + pad * 0.7f, msg, rgba(235, 235, 240, (int)(255 * a)));
}

int rsx_photo_build(const rsx_ui_font* f, float atlas_w, float atlas_h, int sw, int sh,
                    rsx_ui_vtx* out, int cap, int for_capture)
{
    po o = { out, 0, cap, f, atlas_w, atlas_h };
    if (!f || !f->pixels) return 0;
    if (!rsx_photo_active()) { if (!for_capture) toast_build(&o, sw, sh); return o.n; }
    LOCK();
    const ph_opts op = s_o;
    int crop[4]; for (int i = 0; i < 4; i++) crop[i] = s_crop[i];
    const unsigned long long flash = s_flash_ms;
    UNLOCK();
    if (crop[2] <= 0 || crop[3] <= 0) { crop[0] = 0; crop[1] = 0; crop[2] = sw; crop[3] = sh; }
    decorations(&o, &op, crop);
    if (for_capture) return o.n;

    const unsigned long long t = now_ms();
    if (op.grid && !s_ui_hidden) grid(&o, op.grid, crop);
    if (flash && t - flash < 300) {   /* the shutter */
        const float a = 1.0f - (float)(t - flash) / 300.0f;
        prect(&o, 0, 0, (float)sw, (float)sh, rgba(255, 255, 255, (int)(230 * a * a)));
    }
    toast_build(&o, sw, sh);

    const float px = (float)f->px, lh = (float)f->line_h;
    const float pad = px * 0.9f;
    if (s_ui_hidden) {
        if (t - s_hidden_ms < 2500) {
            char hint[96];
            snprintf(hint, sizeof hint, "%s  show the panel", s_last_pad ? pad_name(1) : "H");
            const float a = t - s_hidden_ms > 1800 ? (float)(2500 - (t - s_hidden_ms)) / 700.0f : 1.0f;
            ptext_shadow(&o, pad, (float)sh - lh - pad, hint, rgba(235, 235, 240, (int)(220 * a)));
        }
        LOCK(); s_hit.n = 0; s_hit.px0 = s_hit.px1 = 0; UNLOCK();
        return o.n;
    }

    /* The panel: left side, tabs on top, rows, the selected row's help, controls. */
    int idx[16]; const int nrows = tab_rows(s_tab, idx, 16);
    if (s_sel[s_tab] >= nrows) s_sel[s_tab] = nrows - 1;
    int maxrows = 0;
    for (int tb = 0; tb < N_TABS; tb++) { int ii[16]; const int k = tab_rows(tb, ii, 16); if (k > maxrows) maxrows = k; }
    const float row_h = lh * 1.42f;
    enum { N_FOOT = 4 };
    char foot[N_FOOT][128];
    if (s_last_pad) {
        snprintf(foot[0], sizeof foot[0], "Left stick  fly     Right stick  look");
        snprintf(foot[1], sizeof foot[1], "LT RT  down / up     L3  fast     %s  page", pad_name(4));
        snprintf(foot[2], sizeof foot[2], "%s  photo     %s  hide panel", pad_name(0), pad_name(1));
        snprintf(foot[3], sizeof foot[3], "R3  reset camera     %s  leave", pad_name(2));
    } else {
        snprintf(foot[0], sizeof foot[0], "WASD  fly     Q E  down / up     Shift  fast");
        snprintf(foot[1], sizeof foot[1], "Right mouse  look     Wheel  zoom     Z X  roll");
        snprintf(foot[2], sizeof foot[2], "Arrows  change     Tab  page     P  photo");
        snprintf(foot[3], sizeof foot[3], "H  hide panel     R  reset     Esc  leave");
    }
    float pw = px * 22.0f;
    { float tw = pad * 2.0f; for (int k = 0; k < N_TABS; k++) tw += ptw(f, k_tab_names[k]) + px * 1.2f;
      if (pw < tw) pw = tw; }
    for (int k = 0; k < N_FOOT; k++) { const float fw = ptw(f, foot[k]) + pad * 2.0f; if (pw < fw) pw = fw; }
    if (pw > (float)sw * 0.46f) pw = (float)sw * 0.46f;
    const float title_h = lh * 1.7f, tabs_h = lh * 1.6f, help_h = lh * 1.5f, foot_h = lh * (1.1f * N_FOOT + 0.3f);
    const float ph = pad * 0.6f + title_h + tabs_h + row_h * (float)maxrows + help_h + foot_h + pad * 0.4f;
    const float x0 = (float)sw * 0.025f, y0 = ((float)sh - ph) * 0.5f, x1 = x0 + pw;
    prect(&o, x0, y0, x1, y0 + ph, rgba(14, 16, 24, 214));
    prect(&o, x0, y0, x1, y0 + fmaxf(3.0f, px * 0.16f), rgba(242, 140, 40, 255));
    float y = y0 + pad * 0.6f;
    ptext(&o, x0 + pad, y + lh * 0.25f, "PHOTO MODE", rgba(255, 178, 80, 255));
    {   const char* sub = !(__atomic_load_n(&s_caps, __ATOMIC_ACQUIRE) & RSX_PHOTO_CAP_TIME) ? ""
                        : op.time_mode == 0 ? "World paused" : op.time_mode == 1 ? "Slow motion" : "World running";
        ptext(&o, x1 - pad - ptw(f, sub), y + lh * 0.25f, sub, rgba(150, 152, 165, 255)); }
    y += title_h;
    {   /* tabs */
        float tx = x0 + pad;
        LOCK(); s_hit.tab_y0 = (int)(y - px * 0.15f); s_hit.tab_y1 = (int)(y + lh + px * 0.2f); UNLOCK();
        for (int k = 0; k < N_TABS; k++) {
            const float tw = ptw(f, k_tab_names[k]);
            if (k == s_tab) {
                prect(&o, tx - px * 0.35f, y - px * 0.12f, tx + tw + px * 0.35f, y + lh + px * 0.08f, rgba(242, 140, 40, 235));
                ptext(&o, tx, y, k_tab_names[k], rgba(20, 16, 10, 255));
            } else ptext(&o, tx, y, k_tab_names[k], rgba(196, 198, 210, 255));
            LOCK(); s_hit.tab_x0[k] = (int)(tx - px * 0.35f); s_hit.tab_x1[k] = (int)(tx + tw + px * 0.35f); UNLOCK();
            tx += tw + px * 1.2f;
        }
        y += tabs_h;
        prect(&o, x0 + pad, y - lh * 0.35f, x1 - pad, y - lh * 0.35f + fmaxf(1.0f, px * 0.05f), rgba(255, 255, 255, 40));
    }
    const float val_x0 = x0 + pw * 0.56f, val_x1 = x1 - pad;
    LOCK(); s_hit.x0 = (int)x0; s_hit.x1 = (int)x1; s_hit.val_x0 = (int)val_x0; s_hit.n = 0; UNLOCK();
    for (int i = 0; i < nrows; i++) {
        const ph_row* r = &k_prow[idx[i]];
        const int sel = i == s_sel[s_tab];
        const float ry = y + row_h * (float)i, ty = ry + (row_h - lh) * 0.5f;
        if (sel) {
            prect(&o, x0 + pad * 0.4f, ry, x1 - pad * 0.4f, ry + row_h, rgba(255, 255, 255, 30));
            prect(&o, x0 + pad * 0.4f, ry, x0 + pad * 0.4f + fmaxf(3.0f, px * 0.15f), ry + row_h, rgba(242, 140, 40, 255));
        }
        LOCK(); if (s_hit.n < 16) { s_hit.rows_y0[s_hit.n] = (int)ry; s_hit.rows_y1[s_hit.n] = (int)(ry + row_h); s_hit.row_idx[s_hit.n] = idx[i]; s_hit.n++; } UNLOCK();
        if (r->kind == RK_ACTION) {
            ptext(&o, x0 + pad, ty, r->label, sel ? rgba(255, 190, 110, 255) : rgba(225, 226, 235, 255));
            if (r->id == P_TAKE) {
                const char* k = s_last_pad ? pad_name(0) : "P";
                ptext(&o, val_x1 - ptw(f, k), ty, k, rgba(150, 152, 165, 255));
            }
            continue;
        }
        ptext(&o, x0 + pad, ty, r->label, sel ? rgba(255, 255, 255, 255) : rgba(205, 206, 216, 255));
        char v[64]; value_str(r, &op, v, sizeof v);
        if (r->kind == RK_SLIDER) {
            const int* p = (const int*)((const char*)&op + ((char*)opt_ptr(r->id) - (char*)&s_o));
            const float vw = ptw(f, "-100 deg");
            const float bx0 = val_x0, bx1 = val_x1 - vw - px * 0.5f, by = ry + row_h * 0.5f;
            const float th = fmaxf(2.0f, px * 0.14f);
            prect(&o, bx0, by - th * 0.5f, bx1, by + th * 0.5f, rgba(255, 255, 255, 50));
            float t01 = (float)(*p - r->lo) / (float)(r->hi - r->lo);
            if (t01 < 0) t01 = 0;
            if (t01 > 1) t01 = 1;
            const float zero = r->lo < 0 ? bx0 + (bx1 - bx0) * (float)(-r->lo) / (float)(r->hi - r->lo) : bx0;
            const float kx = bx0 + (bx1 - bx0) * t01;
            prect(&o, fminf(zero, kx), by - th * 0.5f, fmaxf(zero, kx), by + th * 0.5f, rgba(242, 140, 40, sel ? 255 : 200));
            const float kr = px * 0.32f;
            prect(&o, kx - kr * 0.5f, by - kr, kx + kr * 0.5f, by + kr, sel ? rgba(255, 255, 255, 255) : rgba(210, 210, 220, 255));
            ptext(&o, val_x1 - ptw(f, v), ty, v, sel ? rgba(255, 255, 255, 255) : rgba(190, 192, 204, 255));
        } else {
            const uint32_t c = sel ? rgba(255, 255, 255, 255) : rgba(190, 192, 204, 255);
            const float vw = ptw(f, v);
            const float cx = (val_x0 + val_x1) * 0.5f;
            ptext(&o, cx - vw * 0.5f, ty, v, c);
            if (sel) {
                ptext(&o, val_x0, ty, "<", rgba(242, 140, 40, 255));
                ptext(&o, val_x1 - ptw(f, ">"), ty, ">", rgba(242, 140, 40, 255));
            }
        }
    }
    y += row_h * (float)maxrows;
    {   const ph_row* r = nrows ? &k_prow[idx[s_sel[s_tab] < 0 ? 0 : s_sel[s_tab]]] : NULL;
        if (r && r->help && r->help[0]) ptext(&o, x0 + pad, y + lh * 0.2f, r->help, rgba(150, 152, 165, 255)); }
    y += help_h;
    prect(&o, x0 + pad, y - lh * 0.2f, x1 - pad, y - lh * 0.2f + fmaxf(1.0f, px * 0.05f), rgba(255, 255, 255, 40));
    for (int k = 0; k < N_FOOT; k++) {   /* the controls; cut to fit on a very narrow window */
        char a[128]; snprintf(a, sizeof a, "%s", foot[k]);
        const float maxw = pw - pad * 2.0f;
        while (ptw(f, a) > maxw && strlen(a) > 4) a[strlen(a) - 1] = 0;
        ptext(&o, x0 + pad, y + lh * 1.1f * (float)k, a, rgba(170, 172, 184, 255));
    }
    LOCK(); s_hit.px0 = (int)x0; s_hit.py0 = (int)y0; s_hit.px1 = (int)x1; s_hit.py1 = (int)(y0 + ph); UNLOCK();
    return o.n;
}

/* Mouse points to pixels (the overlay's scale). */
void rsx_photo_set_hit_scale(float sx, float sy) { LOCK(); s_hit.sx = sx; s_hit.sy = sy; UNLOCK(); }

#else   /* no SDL: photo mode is off */
int rsx_photo_active(void) { return 0; }
void rsx_photo_title_allow(int allowed, const char* why_not) { (void)allowed; (void)why_not; }
void rsx_photo_title_caps(unsigned caps) { (void)caps; }
void rsx_photo_title_scene(rsx_photo_scene* out) { memset(out, 0, sizeof *out); }
int rsx_photo_view(float right[3], float up[3], float fwd[3], float pos[3]) { (void)right; (void)up; (void)fwd; (void)pos; return 0; }
int rsx_photo_fov(float* fov) { (void)fov; return 0; }
int rsx_photo_event(const union SDL_Event* e) { (void)e; return 0; }
void rsx_photo_open(int open, const char* src) { (void)open; (void)src; }
void rsx_photo_request_open(void) {}
int rsx_photo_open_pending(void) { return 0; }
void rsx_photo_pump(void) {}
int rsx_photo_build(const rsx_ui_font* f, float aw, float ah, int sw, int sh, rsx_ui_vtx* out, int cap, int for_capture)
{ (void)f; (void)aw; (void)ah; (void)sw; (void)sh; (void)out; (void)cap; (void)for_capture; return 0; }
int rsx_photo_pass(float par[24], int gw, int gh, int crop[4]) { (void)par; (void)gw; (void)gh; (void)crop; return 0; }
void rsx_photo_set_view(const int view[4], const int crop[4]) { (void)view; (void)crop; }
int rsx_photo_take_request(void) { return 0; }
void rsx_photo_save(const unsigned char* rgba, int w, int h, int stride, const int crop[4]) { (void)rgba; (void)w; (void)h; (void)stride; (void)crop; }
int rsx_photo_visible(void) { return 0; }
void rsx_photo_set_hit_scale(float sx, float sy) { (void)sx; (void)sy; }
#endif
