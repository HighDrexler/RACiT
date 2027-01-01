/*
 * ps3recomp - host settings menu and on-screen display. See rsx_host_ui.h.
 */
#include "rsx_host_ui.h"
#include "rsx_photo.h"

/* Quest for Booty (rac-qfb): RACiT's Settings menu from A Crack in Time (rac-acit
 * tools/ps3recomp/libs/video/rsx_host_ui.c), QfB's own copy. There is no SDL window here: the D3D12 engine owns
 * a Win32 window, and src/ui/qfb_ui.cpp turns its messages and the pad into SDL events, draws this file's quads
 * and applies the options to the engine. Changes from ACiT's file are marked "QfB:". */
int qfb_ui_desktop_size(int* w, int* h);   /* qfb_ui.cpp: the screen the game window is on; 0 = done */
int qfb_ui_window_size(int* w, int* h);    /* qfb_ui.cpp: the game window's client area; 0 = done */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#if defined(__has_include)
#  if __has_include(<SDL2/SDL.h>)
#    define RSX_UI_HAVE_SDL 1
#  endif
#endif

/* Frame pacing's default when RACACIT_PRESENT_PACE is unset: on for Windows, off
 * elsewhere -- why, in rsx_be_proxy.c at PX_PACE_DEFAULT (same rule). */
#if defined(_WIN32)
#  define RSX_UI_PACE_DEFAULT 1
#else
#  define RSX_UI_PACE_DEFAULT 0
#endif

/* The overlay's font is ASCII: accents folded, typographic marks to plain ones
 * (the trophies' names and the message dialog's text). */
void rsx_host_ui_fold_ascii(const char* in, char* out, size_t n, int keep_newlines)
{
    static const char* const latin1[64] = {
        "A","A","A","A","A","A","AE","C","E","E","E","E","I","I","I","I",
        "D","N","O","O","O","O","O","x","O","U","U","U","U","Y","Th","ss",
        "a","a","a","a","a","a","ae","c","e","e","e","e","i","i","i","i",
        "d","n","o","o","o","o","o","/","o","u","u","u","u","y","th","y" };
    const unsigned char* s = (const unsigned char*)in;
    size_t k = 0;
    if (!n) return;
    while (*s && k + 4 < n) {
        unsigned cp = *s; int len = 1;
        if (cp >= 0xF0 && s[1] && s[2] && s[3]) { cp = ((cp & 7) << 18) | ((s[1] & 63) << 12) | ((s[2] & 63) << 6) | (s[3] & 63); len = 4; }
        else if (cp >= 0xE0 && s[1] && s[2]) { cp = ((cp & 15) << 12) | ((s[1] & 63) << 6) | (s[2] & 63); len = 3; }
        else if (cp >= 0xC0 && s[1]) { cp = ((cp & 31) << 6) | (s[1] & 63); len = 2; }
        s += len;
        char one[2] = { 0, 0 };
        const char* r = "?";
        if (cp >= 32 && cp < 127) { one[0] = (char)cp; r = one; }
        else if (keep_newlines && cp == '\n') r = "\n";
        else if (keep_newlines && cp == '\r') r = "";
        else if (cp < 32 || cp == 0xA0) r = " ";
        else if (cp >= 0xC0 && cp <= 0xFF) r = latin1[cp - 0xC0];
        else if (cp == 0x2018 || cp == 0x2019 || cp == 0x201A || cp == 0x2032 || cp == 0xB4) r = "'";
        else if (cp == 0x201C || cp == 0x201D || cp == 0x201E || cp == 0xAB || cp == 0xBB) r = "\"";
        else if (cp == 0x2013 || cp == 0x2014 || cp == 0x2212) r = "-";
        else if (cp == 0x2026) r = "...";
        else if (cp == 0x152) r = "OE";
        else if (cp == 0x153) r = "oe";
        else if (cp == 0xA1 || cp == 0xBF || cp == 0xAD) r = "";
        else if (cp == 0x2122) r = "(TM)";
        else if (cp == 0xAE) r = "(R)";
        else if (cp == 0xA9) r = "(C)";
        else if (cp == 0xBA || cp == 0xB0) r = "o";
        else if (cp == 0xAA) r = "a";
        for (; *r && k + 1 < n; r++) out[k++] = *r;
    }
    out[k] = 0;
}

#ifdef RSX_UI_HAVE_SDL
#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

/* ---------------------------------------------------------------------------
 * State
 * -------------------------------------------------------------------------*/
static SDL_SpinLock s_lock;
#define LOCK()   SDL_AtomicLock(&s_lock)
#define UNLOCK() SDL_AtomicUnlock(&s_lock)

static rsx_host_options s_opt;
static int   s_loaded;
static SDL_Window* s_win;
static float s_max_aniso = 16.0f;
static float s_rs_active = 1.0f;
static int   s_texq_active = -1;      /* texture quality the engine started with */
/* The game options as the game started with them (it reads them once): a
 * row whose value differs says "after restart". s_game_start.gen = 1 once set. */
static rsx_host_options s_game_start;
static const char* const k_lang_codes[] = { "", "fr", "es", "de", "it", "nl" };
static const char* const k_lang_names[] = { "English", "French", "Spanish", "German", "Italian", "Dutch" };
static int   s_page;                  /* 0 General, 1 Graphics, 2 Controls, 3 Game, TR_PAGE Trophies */
/* Read live by the SPU lanes (spu_channels.c) and the present pacing
 * (rsx_be_proxy.c); set from the options here. */
extern volatile int g_racacit_spu_spin_us;
extern volatile int g_racacit_present_pace;
extern int g_racacit_bloom;   /* rsx_draw_engine.c */
extern int g_racacit_msaa;    /* rsx_draw_engine.c */
extern volatile int g_racacit_pad_family;   /* cellPad.c: 0 PlayStation or none, 1 Xbox-style, 2 Switch, 3 PlayStation remapped */
/* The footers' names for the controller's buttons. These menus read SDL's
 * positions (USE_BUTTON_LABELS 0: A is the bottom face button), never the
 * game's remap, so any PlayStation pad keeps the PS3 names and a Switch pad
 * names its bottom button B. */
enum { UB_OK, UB_BACK, UB_DEL, UB_PAGE, UB_STICKS };
static const char* ui_btn(int which)
{
    static const char* const k[3][5] = {
        { "Cross", "Circle", "Triangle", "L1 R1", "L3+R3" },
        { "A",     "B",      "Y",        "LB RB", "LS+RS" },
        { "B",     "A",      "X",        "L R",   "LS+RS" },
    };
    const int f = g_racacit_pad_family;
    return k[f == 1 ? 1 : f == 2 ? 2 : 0][which];
}
static int   s_last_full = RSX_UI_DISPLAY_BORDERLESS;   /* what F11 returns to */

static volatile int s_open;          /* menu showing */
static int   s_sel;                  /* selected row */
static int   s_quit_armed;           /* "Quit game" pressed once */
static unsigned long long s_dirty_ms;   /* unsaved changes since (0 = none) */

/* Rows of the last layout, in target pixels, for the mouse. */
static struct { int x0, x1, y0[32], y1[32], n; float sx, sy; int tx0[8], tx1[8], ty0, ty1; } s_hit;   /* tx: one per page (N_PAGES) */

/* Trophies (rsx_host_ui_trophy_*): the set, the Trophies page's list and
 * the notices waiting to be shown. Under the lock. */
static struct {
    char title[128];
    int n;
    rsx_trophy t[RSX_UI_TROPHY_MAX];
    int has_icon[RSX_UI_TROPHY_MAX];
    int sel, top, vis;               /* the page's selected row, first row shown, rows that fit */
    int show_hidden;
    int pop[16];                     /* notices, oldest first */
    volatile int pop_n;
    unsigned long long pop_t0;       /* the first one's start; 0 = not shown yet */
} s_tr;
#define TR_PAGE 4

/* The display's refresh rate (display_check): the last one logged, and the
 * notice about a rate 60 fps cannot divide. s_hint_hz is settings.txt's
 * RACACIT_REFRESH_HINT_HZ, the rate the notice was last shown for (-1: never). */
static int s_hint_hz;
static int s_disp_idx = -2, s_disp_hz = -1, s_disp_w, s_disp_h;
static struct { char head[96], l1[160], l2[160]; unsigned long long t0; volatile int on; } s_note;

/* FPS counter */
static double s_ft[128];             /* recent frame intervals, ms */
static unsigned s_ft_n;
static unsigned long long s_last_present;
static char  s_fps_text[64];
static unsigned long long s_fps_next;
/* The frame pacing hint (rsx_host_ui_on_present): pacing is off by default,
 * so when the frame rate stays uneven or low for a while with it off, the
 * notice (s_note) says once per run where to turn it on. s_pace_score counts
 * the uneven half seconds, less the even ones. Only the present thread uses
 * these. */
static int s_pace_score, s_pace_hinted;
static unsigned long long s_first_present_ms;
static float s_ftl[4096];            /* frame intervals, ms, for the lows (34 s at 120 FPS) */
static unsigned s_ftl_n;
static float s_lows[120][3];         /* every 0.5 s: average, 1% low, 0.1% low FPS over 10 s */
static unsigned s_lows_n;

static unsigned long long now_ms(void) { return (unsigned long long)SDL_GetTicks64(); }

/* ---------------------------------------------------------------------------
 * Options: environment in, settings file out
 * -------------------------------------------------------------------------*/
static const int k_aniso[] = { 0, 2, 4, 8, 16 };
static const float k_res[] = { 0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f };
static const int k_win[][2] = { { 1280, 720 }, { 1600, 900 }, { 1920, 1080 }, { 2560, 1440 },
                                { 3200, 1800 }, { 3840, 2160 } };
#define N_OF(a) ((int)(sizeof(a) / sizeof((a)[0])))

static int env_int(const char* k, int def) { const char* v = getenv(k); return (v && *v) ? atoi(v) : def; }
static int env_is(const char* k, const char* s) { const char* v = getenv(k); return v && !SDL_strcasecmp(v, s); }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void rsx_host_ui_load_options(void)
{
    if (s_loaded) return;
    s_loaded = 1;
    rsx_host_options o;
    memset(&o, 0, sizeof o);
    o.display_mode = RSX_UI_DISPLAY_WINDOWED;
    { const char* v = getenv("PS3RECOMP_VK_FULLSCREEN"); if (v && *v && *v != '0') o.display_mode = RSX_UI_DISPLAY_BORDERLESS; }
    if (env_is("RACACIT_DISPLAY_MODE", "windowed"))   o.display_mode = RSX_UI_DISPLAY_WINDOWED;
    if (env_is("RACACIT_DISPLAY_MODE", "borderless")) o.display_mode = RSX_UI_DISPLAY_BORDERLESS;
    if (env_is("RACACIT_DISPLAY_MODE", "fullscreen")) o.display_mode = RSX_UI_DISPLAY_EXCLUSIVE;
    { const char* v = getenv("RACACIT_WINDOW_SIZE"); int w = 0, h = 0;
      if (v && sscanf(v, "%dx%d", &w, &h) == 2 && w >= 320 && h >= 200 && w <= 16384 && h <= 16384) { o.win_w = w; o.win_h = h; } }
    o.vsync = RSX_UI_VSYNC_FIFO;   /* QfB: the D3D12 engine's default (VSync on) */
    if (env_is("RACACIT_PRESENT_MODE", "mailbox"))   o.vsync = RSX_UI_VSYNC_MAILBOX;
    if (env_is("RACACIT_PRESENT_MODE", "immediate")) o.vsync = RSX_UI_VSYNC_IMMEDIATE;
    o.keep_aspect = !env_is("RACACIT_ASPECT", "stretch");
    o.upscale = env_is("RACACIT_UPSCALE", "sharp") ? RSX_UI_UPSCALE_SHARP
              : env_is("RACACIT_UPSCALE", "nearest") ? RSX_UI_UPSCALE_NEAREST : RSX_UI_UPSCALE_BILINEAR;
    o.sharpness  = clampi(env_int("RACACIT_SHARPNESS", 5), 0, 10);
    o.brightness = clampi(env_int("RACACIT_BRIGHTNESS", 0), -5, 5);
    { const char* v = getenv("RACACIT_RES_SCALE"); float r = v ? (float)atof(v) : 1.0f;
      if (!(r >= 0.25f)) r = 1.0f; if (r > 4.0f) r = 4.0f; o.res_scale = r; }
    { int a = env_int("RACACIT_ANISO", 0); o.aniso = a >= 16 ? 16 : a >= 8 ? 8 : a >= 4 ? 4 : a >= 2 ? 2 : 0; }
    { const char* v = getenv("RACACIT_TRILINEAR"); o.trilinear = v && *v && *v != '0'; }
    o.fps = env_int("RACACIT_FPS", 0) ? 1 : 0;
    { const char* v = getenv("RACACIT_DISCORD"); o.discord = !(v && *v == '0'); }
    o.skip_clank = env_int("RACACIT_SKIP_CLANK", 0) ? 1 : 0;
    o.skip_intro = env_int("RACACIT_SKIP_INTRO", 0) ? 1 : 0;
    o.skip_press_start = env_int("RACACIT_SKIP_PRESS_START", 0) ? 1 : 0;
    o.auto_continue    = env_int("RACACIT_AUTO_CONTINUE", 0) ? 1 : 0;
    o.armor_look = clampi(env_int("RACACIT_ARMOR_LOOK", 0), 0, 4);
    { const char* v = getenv("RACACIT_DS_SPEAKER"); o.ds_speaker = !(v && *v == '0'); }
    o.ds_volume = clampi(env_int("RACACIT_DS_SPK_VOL", 30), 0, 100);   /* QfB: ds_haptics.c's default (ToD tuned) */
    o.ds_haptics    = env_int("RACACIT_DS_HAPTICS", 1) ? 1 : 0;
    o.ds_haptic_vol = clampi(env_int("RACACIT_DS_HAPTIC_VOL", 100), 10, 100);   /* QfB: ds_haptics.c strength, 100 = as tuned */
    o.ds_rumble     = clampi(env_int("RACACIT_DS_RUMBLE", 100), 0, 100);
    o.ds_triggers   = env_int("RACACIT_DS_TRIGGERS", 1) ? 1 : 0;
    o.ds_trig_str   = clampi(env_int("RACACIT_DS_TRIG_STR", 100), 10, 100);
    o.ds_swap       = env_int("RACACIT_DS_SWAP", 1) ? 1 : 0;
    o.ds_lightbar   = env_int("RACACIT_DS_LIGHT", 1) ? 1 : 0;
    o.ds_motion     = env_int("RACACIT_DS_MOTION", 1) ? 1 : 0;
    o.shoulder_swap = env_int("RACACIT_SWAP_SHOULDERS", 0) ? 1 : 0;
    o.ds_plus       = env_int("RACACIT_DUALSENSE_PLUS", 0) ? 1 : 0;
    fprintf(stderr, "[settings] DualSense Plus: %s%c", o.ds_plus ? "on (DualSense extras, Fire on R2)"
                                                    : "off (every controller a plain pad, PS3 layout)", 10);
    o.tex_quality   = env_is("RACACIT_TEX_QUALITY", "low") || env_is("RACACIT_TEX_QUALITY", "2") ? 2
                    : env_is("RACACIT_TEX_QUALITY", "medium") || env_is("RACACIT_TEX_QUALITY", "1") ? 1 : 0;
    o.bloom         = env_is("RACACIT_BLOOM", "off") ? 0 : 1;
    /* QfB: the D3D12 engine's modes (RSX_AA): 0 off, 1 FXAA, 2 MSAA 2x, 3 MSAA 4x, 4 MSAA 8x; off unless set. */
    o.msaa          = env_is("RACACIT_MSAA", "fxaa") ? 1
                    : env_is("RACACIT_MSAA", "on") || env_is("RACACIT_MSAA", "2") || env_is("RACACIT_MSAA", "msaa2") ? 2
                    : env_is("RACACIT_MSAA", "4") || env_is("RACACIT_MSAA", "msaa4") ? 3
                    : env_is("RACACIT_MSAA", "8") || env_is("RACACIT_MSAA", "msaa8") ? 4 : 0;
    o.cpu_mode      = env_is("RACACIT_CPU_MODE", "max") || env_is("RACACIT_CPU_MODE", "maximum") ? 1 : 0;
    o.present_pace  = env_int("RACACIT_PRESENT_PACE", RSX_UI_PACE_DEFAULT) ? 1 : 0;
    o.kbm           = env_int("RACACIT_KBM", 1) ? 1 : 0;
    { const char* v = getenv("RACACIT_MOUSE_SENS"); const double m = v && *v ? atof(v) : 1.0;
      o.mouse_sens = clampi((int)(m * 100.0 + 0.5), 10, 500); }
    o.mouse_invert  = env_int("RACACIT_MOUSE_INVERT_Y", 0) ? 1 : 0;
    o.fov           = clampi(env_int("RACACIT_FOV", 100), 75, 150);
    o.cam_dist      = clampi(env_int("RACACIT_CAM_DIST", 100), 50, 200);
    { const char* v = getenv("RACACIT_LANGUAGE");
      for (int i = 1; i < (int)(sizeof k_lang_codes / sizeof k_lang_codes[0]); i++) if (v && !strcmp(v, k_lang_codes[i])) o.language = i; }
    o.shadow_res    = env_int("RACACIT_SHADOW_RES", 2); o.shadow_res = o.shadow_res >= 4 ? 4 : o.shadow_res >= 2 ? 2 : 1;
    o.bloom_res     = env_int("RACACIT_BLOOM_RES", 2);  o.bloom_res  = o.bloom_res >= 4 ? 4 : o.bloom_res >= 2 ? 2 : 1;
    o.tex_sharp     = clampi(env_int("RACACIT_TEX_SHARP", 0), 0, 2);
    o.crop_bars     = env_int("RACACIT_CROP_BARS", 0) ? 1 : 0;
    o.fps_cap       = env_int("RACACIT_FPS_CAP", 0);
    if (o.fps_cap < 0) o.fps_cap = 0;
    o.start_skips_movies = env_int("RACACIT_START_SKIPS_MOVIES", 1) ? 1 : 0;
    o.all_cutscenes = env_int("RACACIT_ALL_CUTSCENES_SKIPPABLE", 1) ? 1 : 0;
    o.free_landing  = env_int("RACACIT_SPACE_FREE_LANDING", 1) ? 1 : 0;
    o.tod_discount  = env_int("RACACIT_TOD_DISCOUNT", 1) ? 1 : 0;
    o.power_pack    = env_int("RACACIT_POWER_PACK", 1) ? 1 : 0;
    o.cheats        = env_is("RACACIT_CHEATS", "1");
    o.save_ui       = env_int("RACACIT_SAVE_UI", 1) ? 1 : 0;
    s_hint_hz       = env_int("RACACIT_REFRESH_HINT_HZ", 0);
    if (s_texq_active < 0) s_texq_active = o.tex_quality;
    if (!s_game_start.gen) { s_game_start = o; s_game_start.gen = 1; }
    g_racacit_spu_spin_us = o.cpu_mode ? 200 : 30;
    g_racacit_present_pace = o.present_pace;
    __atomic_store_n(&g_racacit_bloom, o.bloom, __ATOMIC_RELAXED);
    __atomic_store_n(&g_racacit_msaa, o.msaa, __ATOMIC_RELAXED);
    o.gen = 1;
    if (o.display_mode != RSX_UI_DISPLAY_WINDOWED) s_last_full = o.display_mode;
    LOCK(); s_opt = o; UNLOCK();
#ifdef _WIN32
    /* Real pixels on high-DPI screens: without this Windows renders the game
     * at 100% and stretches the window, blurring everything. */
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
#endif
}

/* Without the DualSense Plus mod the DualSense extras read as off for
 * everyone (pad, audio, prompts); the menu keeps editing the stored values
 * (s_opt), so turning the mod back on brings the player's choices back. */
static void ds_plus_mask(rsx_host_options* o)
{
    if (o->ds_plus) return;
    o->ds_speaker = o->ds_haptics = o->ds_triggers = o->ds_swap = o->ds_lightbar = o->ds_motion = 0;
}

void rsx_host_ui_options(rsx_host_options* out)
{
    rsx_host_ui_load_options();
    LOCK(); *out = s_opt; UNLOCK();
    ds_plus_mask(out);
}

/* The armor look picked in the game's own Extras > Skins menu (game/stubs.cpp):
 * kept in settings.txt like the menu's options, written at once -- the
 * menu's own changes wait for the next input event, which a game closed
 * right after the pick may never get. */
static void settings_save(void);
void rsx_host_ui_set_armor_look(int look)
{
    rsx_host_ui_load_options();
    if (look < 0 || look > 4) look = 0;
    LOCK();
    const int changed = s_opt.armor_look != look;
    if (changed) { s_opt.armor_look = look; s_opt.gen++; }
    UNLOCK();
    if (changed) settings_save();
}

/* One KEY=value per option, in settings.txt's own wording. */
static void settings_lines(const rsx_host_options* o, char kv[][96], int* n)
{
    int k = 0;
    snprintf(kv[k++], 96, "RACACIT_DISPLAY_MODE=%s", o->display_mode == RSX_UI_DISPLAY_EXCLUSIVE ? "fullscreen"
                                                   : o->display_mode == RSX_UI_DISPLAY_BORDERLESS ? "borderless" : "windowed");
    if (o->win_w && o->win_h) snprintf(kv[k++], 96, "RACACIT_WINDOW_SIZE=%dx%d", o->win_w, o->win_h);
    snprintf(kv[k++], 96, "RACACIT_PRESENT_MODE=%s", o->vsync == RSX_UI_VSYNC_FIFO ? "fifo"
                                                   : o->vsync == RSX_UI_VSYNC_IMMEDIATE ? "immediate" : "mailbox");
    snprintf(kv[k++], 96, "RACACIT_ASPECT=%s", o->keep_aspect ? "keep" : "stretch");
    snprintf(kv[k++], 96, "RACACIT_UPSCALE=%s", o->upscale == RSX_UI_UPSCALE_SHARP ? "sharp"
                                              : o->upscale == RSX_UI_UPSCALE_NEAREST ? "nearest" : "bilinear");
    snprintf(kv[k++], 96, "RACACIT_SHARPNESS=%d", o->sharpness);
    snprintf(kv[k++], 96, "RACACIT_BRIGHTNESS=%d", o->brightness);
    snprintf(kv[k++], 96, "RACACIT_RES_SCALE=%g", (double)o->res_scale);
    snprintf(kv[k++], 96, "RACACIT_ANISO=%d", o->aniso);
    snprintf(kv[k++], 96, "RACACIT_TRILINEAR=%d", o->trilinear);
    snprintf(kv[k++], 96, "RACACIT_SHADOW_RES=%d", o->shadow_res);
    snprintf(kv[k++], 96, "RACACIT_BLOOM_RES=%d", o->bloom_res);
    snprintf(kv[k++], 96, "RACACIT_TEX_SHARP=%d", o->tex_sharp);
    snprintf(kv[k++], 96, "RACACIT_CROP_BARS=%d", o->crop_bars);
    snprintf(kv[k++], 96, "RACACIT_FPS=%d", o->fps);
    snprintf(kv[k++], 96, "RACACIT_DISCORD=%d", o->discord);
    snprintf(kv[k++], 96, "RACACIT_SKIP_CLANK=%d", o->skip_clank);
    snprintf(kv[k++], 96, "RACACIT_SKIP_INTRO=%d", o->skip_intro);
    snprintf(kv[k++], 96, "RACACIT_SKIP_PRESS_START=%d", o->skip_press_start);
    snprintf(kv[k++], 96, "RACACIT_AUTO_CONTINUE=%d", o->auto_continue);
    snprintf(kv[k++], 96, "RACACIT_ARMOR_LOOK=%d", o->armor_look);
    snprintf(kv[k++], 96, "RACACIT_DS_SPEAKER=%d", o->ds_speaker);
    snprintf(kv[k++], 96, "RACACIT_DS_SPK_VOL=%d", o->ds_volume);
    snprintf(kv[k++], 96, "RACACIT_DS_HAPTICS=%d", o->ds_haptics);
    snprintf(kv[k++], 96, "RACACIT_DS_HAPTIC_VOL=%d", o->ds_haptic_vol);
    snprintf(kv[k++], 96, "RACACIT_DS_RUMBLE=%d", o->ds_rumble);
    snprintf(kv[k++], 96, "RACACIT_DS_TRIGGERS=%d", o->ds_triggers);
    snprintf(kv[k++], 96, "RACACIT_DS_TRIG_STR=%d", o->ds_trig_str);
    snprintf(kv[k++], 96, "RACACIT_DS_SWAP=%d", o->ds_swap);
    snprintf(kv[k++], 96, "RACACIT_DS_LIGHT=%d", o->ds_lightbar);
    snprintf(kv[k++], 96, "RACACIT_DS_MOTION=%d", o->ds_motion);
    snprintf(kv[k++], 96, "RACACIT_SWAP_SHOULDERS=%d", o->shoulder_swap);
    snprintf(kv[k++], 96, "RACACIT_BLOOM=%s", o->bloom ? "on" : "off");
    { static const char* const aa[] = { "off", "fxaa", "2", "4", "8" };   /* QfB: the engine's modes */
      snprintf(kv[k++], 96, "RACACIT_MSAA=%s", aa[clampi(o->msaa, 0, 4)]); }
    snprintf(kv[k++], 96, "RACACIT_TEX_QUALITY=%s", o->tex_quality == 2 ? "low" : o->tex_quality == 1 ? "medium" : "high");
    snprintf(kv[k++], 96, "RACACIT_CPU_MODE=%s", o->cpu_mode ? "max" : "efficient");
    snprintf(kv[k++], 96, "RACACIT_PRESENT_PACE=%d", o->present_pace);
    snprintf(kv[k++], 96, "RACACIT_KBM=%d", o->kbm);
    snprintf(kv[k++], 96, "RACACIT_MOUSE_SENS=%.2f", o->mouse_sens / 100.0);
    snprintf(kv[k++], 96, "RACACIT_MOUSE_INVERT_Y=%d", o->mouse_invert);
    snprintf(kv[k++], 96, "RACACIT_FOV=%d", o->fov);
    snprintf(kv[k++], 96, "RACACIT_CAM_DIST=%d", o->cam_dist);
    snprintf(kv[k++], 96, "RACACIT_LANGUAGE=%s", k_lang_codes[o->language]);
    if (o->fps_cap) snprintf(kv[k++], 96, "RACACIT_FPS_CAP=%d", o->fps_cap); else snprintf(kv[k++], 96, "RACACIT_FPS_CAP=");
    snprintf(kv[k++], 96, "RACACIT_START_SKIPS_MOVIES=%d", o->start_skips_movies);
    snprintf(kv[k++], 96, "RACACIT_ALL_CUTSCENES_SKIPPABLE=%d", o->all_cutscenes);
    snprintf(kv[k++], 96, "RACACIT_SPACE_FREE_LANDING=%d", o->free_landing);
    snprintf(kv[k++], 96, "RACACIT_TOD_DISCOUNT=%d", o->tod_discount);
    snprintf(kv[k++], 96, "RACACIT_POWER_PACK=%d", o->power_pack);
    snprintf(kv[k++], 96, "RACACIT_CHEATS=%d", o->cheats);
    snprintf(kv[k++], 96, "RACACIT_SAVE_UI=%d", o->save_ui);
    if (s_hint_hz) snprintf(kv[k++], 96, "RACACIT_REFRESH_HINT_HZ=%d", s_hint_hz);
    {   /* QfB: only the keys Quest for Booty reads; ACiT's own (its present pass, renderer, camera and game options)
         * stay out of qfb.ini */
        static const char* const unused[] = { "ASPECT", "UPSCALE", "SHARPNESS", "BRIGHTNESS", "TRILINEAR", "SKIP_CLANK",
            "SKIP_INTRO", "SKIP_PRESS_START", "AUTO_CONTINUE", "ARMOR_LOOK", "SWAP_SHOULDERS", "BLOOM", "TEX_QUALITY",
            "CPU_MODE", "PRESENT_PACE", "KBM", "MOUSE_SENS", "MOUSE_INVERT_Y", "FOV", "CAM_DIST", "LANGUAGE", "FPS_CAP",
            "START_SKIPS_MOVIES", "ALL_CUTSCENES_SKIPPABLE", "SPACE_FREE_LANDING", "TOD_DISCOUNT", "POWER_PACK", "CHEATS",
            "SAVE_UI" };
        int m = 0;
        for (int i = 0; i < k; i++) {
            int drop = 0;
            for (int u = 0; u < N_OF(unused) && !drop; u++) {
                const size_t ul = strlen(unused[u]);
                drop = !strncmp(kv[i] + 8, unused[u], ul) && kv[i][8 + ul] == '=';   /* after "RACACIT_" */
            }
            if (!drop && m != i) memcpy(kv[m], kv[i], 96);
            if (!drop) m++;
        }
        k = m;
    }
    *n = k;
}

/* Rewrite the settings file with the current values: each key replaces its
 * own line (or the commented "#KEY=" template line of the shipped file), so
 * the file's comments and other settings stay where they are; keys it never
 * had are appended under a header. Written beside and renamed over, so a
 * crash mid-write cannot leave half a file. One writer at a time: the menu
 * saves from the event thread, the Skins menu's armor look from the game's. */
static void settings_save_file(void);
static void settings_save(void)
{
    static SDL_SpinLock save_lock;
    SDL_AtomicLock(&save_lock);
    settings_save_file();
    SDL_AtomicUnlock(&save_lock);
}
static void settings_save_file(void)
{
    const char* path = getenv("RACACIT_SETTINGS_FILE");
    if (!path || !*path) return;
    rsx_host_options o;
    LOCK(); o = s_opt; UNLOCK();
    char kv[64][96]; int nkv = 0;
    settings_lines(&o, kv, &nkv);

    char* text = NULL; size_t len = 0;
    FILE* f = fopen(path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        if (sz > 0 && sz < (1 << 20)) {
            text = (char*)malloc((size_t)sz + 1);
            if (text) { len = fread(text, 1, (size_t)sz, f); text[len] = 0; }
        }
        fclose(f);
    }
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE* out = fopen(tmp, "wb");
    if (!out) { free(text); return; }
    int done[sizeof kv / sizeof kv[0]] = {0};
    const char* nl = (text && strstr(text, "\r\n")) ? "\r\n" : "\n";
    for (char* p = text; p && *p; ) {
        char* e = strchr(p, '\n');
        size_t ln = e ? (size_t)(e - p) : strlen(p);
        size_t body = ln; if (body && p[body - 1] == '\r') body--;
        int replaced = 0;
        for (int i = 0; i < nkv && !replaced; i++) {
            const size_t kl = (size_t)(strchr(kv[i], '=') - kv[i]) + 1;   /* "KEY=" */
            const char* q = p; size_t qb = body;
            if (qb && *q == '#') { q++; qb--; }
            if (qb >= kl && !strncmp(q, kv[i], kl)) {
                /* The first line for a key takes the value; later duplicates go. */
                if (!done[i]) fprintf(out, "%s%s", kv[i], nl);
                else if (*p == '#') fwrite(p, 1, body, out), fputs(nl, out);
                done[i] = 1; replaced = 1;
            }
        }
        if (!replaced) { fwrite(p, 1, body, out); if (e) fputs(nl, out); }
        p = e ? e + 1 : p + ln;
    }
    int header = 0;
    for (int i = 0; i < nkv; i++)
        if (!done[i]) {
            if (!header++) fprintf(out, "%s# --- Set from the in-game Settings menu (F1 / Esc) ---%s", nl, nl);
            fprintf(out, "%s%s", kv[i], nl);
        }
    fclose(out);
    free(text);
#ifdef _WIN32
    if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) remove(tmp);
#else
    if (rename(tmp, path) != 0) remove(tmp);
#endif
}

/* ---------------------------------------------------------------------------
 * Window
 * -------------------------------------------------------------------------*/
static void desktop_size(int* w, int* h)
{
    if (qfb_ui_desktop_size(w, h) == 0 && *w > 0 && *h > 0) return;   /* QfB: no SDL video */
    *w = 1920; *h = 1080;
}

/* The default window: the largest preset that leaves room around it. */
static void default_window(int* w, int* h)
{
    int dw, dh; desktop_size(&dw, &dh);
    *w = 1280; *h = 720;
    for (int i = 0; i < N_OF(k_win); i++)
        if (k_win[i][0] <= dw * 3 / 4 && k_win[i][1] <= dh * 3 / 4) { *w = k_win[i][0]; *h = k_win[i][1]; }
}

void rsx_host_ui_initial_window(int* w, int* h, unsigned* flags)
{
    rsx_host_ui_load_options();
    rsx_host_options o; rsx_host_ui_options(&o);
    if (o.win_w && o.win_h) { *w = o.win_w; *h = o.win_h; }
    else default_window(w, h);
    unsigned f = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    if (o.display_mode == RSX_UI_DISPLAY_BORDERLESS) f |= SDL_WINDOW_FULLSCREEN_DESKTOP;
    if (o.display_mode == RSX_UI_DISPLAY_EXCLUSIVE)  f |= SDL_WINDOW_FULLSCREEN;
    *flags = f;
}

/* The game makes 60 frames a second. A display whose refresh 60 does not divide
 * shows them unevenly however evenly they arrive: at 165 Hz each frame stays for
 * 3, 3, 3, then 2 refreshes (18, 18, 18, 12 ms) -- judder on every fast camera
 * turn at a steady "60 fps" (tester report, Into the Nexus 2026-11-24, 165 Hz panel).
 * Exclusive fullscreen therefore takes the desktop's resolution at the highest
 * refresh that is a multiple of 60 (120 Hz on such a panel), when the desktop's
 * own refresh is not one. RACACIT_FULLSCREEN_HZ=0 keeps the desktop's refresh,
 * =<n> asks for n Hz. Windowed and borderless cannot change it: G-Sync/FreeSync
 * or a 60/120 Hz desktop does that there (the log says so). */
static int hz_even60(int hz) { return hz > 0 && (hz % 60 <= 1 || hz % 60 >= 59); }   /* 59.94 / 119.88 too */
static int pick_exclusive_mode(int disp, SDL_DisplayMode* dm)
{
    if (SDL_GetDesktopDisplayMode(disp, dm) != 0) return 0;
    const char* e = getenv("RACACIT_FULLSCREEN_HZ");
    const int want = e && *e ? atoi(e) : -1;
    if (want == 0 || (want < 0 && hz_even60(dm->refresh_rate))) return 1;
    SDL_DisplayMode best; int found = 0;
    for (int i = 0, n = SDL_GetNumDisplayModes(disp); i < n; i++) {
        SDL_DisplayMode m;
        if (SDL_GetDisplayMode(disp, i, &m) != 0 || m.w != dm->w || m.h != dm->h) continue;
        if (want > 0 ? abs(m.refresh_rate - want) > 1 : !hz_even60(m.refresh_rate)) continue;
        if (!found || m.refresh_rate > best.refresh_rate ||
            (m.refresh_rate == best.refresh_rate && m.format == dm->format)) { best = m; found = 1; }
    }
    fprintf(stderr, "[ui] exclusive fullscreen: desktop %dx%d at %d Hz -> %d Hz%s\n", dm->w, dm->h, dm->refresh_rate,
            found ? best.refresh_rate : dm->refresh_rate, found ? "" : " (no mode 60 divides at this resolution)");
    if (found) *dm = best;
    return 1;
}

static void apply_window(void)
{
    /* QfB: qfb_ui.cpp sees the new gen and applies it on the window thread (RSX_DISPLAY / RSX_WINDOW). */
    if (!s_win) { LOCK(); s_opt.swap_gen++; UNLOCK(); return; }
    rsx_host_options o; rsx_host_ui_options(&o);
    if (o.display_mode == RSX_UI_DISPLAY_WINDOWED) {
        SDL_SetWindowFullscreen(s_win, 0);
        int w = o.win_w, h = o.win_h;
        if (!w || !h) default_window(&w, &h);
        SDL_SetWindowSize(s_win, w, h);
        SDL_SetWindowPosition(s_win, SDL_WINDOWPOS_CENTERED_DISPLAY(SDL_GetWindowDisplayIndex(s_win)),
                              SDL_WINDOWPOS_CENTERED_DISPLAY(SDL_GetWindowDisplayIndex(s_win)));
    } else if (o.display_mode == RSX_UI_DISPLAY_BORDERLESS) {
        SDL_SetWindowFullscreen(s_win, SDL_WINDOW_FULLSCREEN_DESKTOP);
    } else {
        /* Exclusive at the desktop's resolution, at a refresh 60 divides when the
         * desktop's is not one (pick_exclusive_mode). */
        SDL_DisplayMode dm;
        if (pick_exclusive_mode(SDL_GetWindowDisplayIndex(s_win), &dm))
            SDL_SetWindowDisplayMode(s_win, &dm);
        SDL_SetWindowFullscreen(s_win, SDL_WINDOW_FULLSCREEN);
    }
    LOCK(); s_opt.swap_gen++; UNLOCK();
}

static void update_cursor(void)
{
    if (!s_win) return;   /* QfB: the engine's window keeps its own cursor */
    rsx_host_options o; rsx_host_ui_options(&o);
    SDL_ShowCursor((s_open || rsx_photo_active() || o.display_mode == RSX_UI_DISPLAY_WINDOWED) ? SDL_ENABLE : SDL_DISABLE);
}

static int s_attached; /* attached to a window; QfB passes none (s_win stays NULL) and draws the UI on its D3D12 window */
static int s_win_up;   /* rsx_host_ui_pumps_events: read by cellPad.c on guest threads */
void rsx_host_ui_attach(SDL_Window* win, float max_aniso, float res_scale_active)
{
    rsx_host_ui_load_options();
    s_win = win;
    __atomic_store_n(&s_attached, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&s_win_up, win != NULL, __ATOMIC_RELEASE);
    s_max_aniso = max_aniso;
    s_rs_active = res_scale_active;
    if (win) {
        rsx_host_options o; rsx_host_ui_options(&o);
        if (o.display_mode == RSX_UI_DISPLAY_EXCLUSIVE) apply_window();
        else {
            SDL_DisplayMode dm;
            if (SDL_GetDesktopDisplayMode(SDL_GetWindowDisplayIndex(win), &dm) == 0 && !hz_even60(dm.refresh_rate))
                fprintf(stderr, "[ui] the display runs at %d Hz, which 60 does not divide: 60 fps cannot be shown evenly "
                        "in a window (judder when the camera turns). Fullscreen (exclusive) switches to a refresh 60 "
                        "divides; or use G-Sync / FreeSync, or set the desktop to 120 or 60 Hz.\n", dm.refresh_rate);
        }
        update_cursor();
    }
}

/* ---------------------------------------------------------------------------
 * Menu model
 * -------------------------------------------------------------------------*/
enum { K_HEAD, K_OPT, K_ACT, K_GAP };
enum { R_DISPLAY = 1, R_WINSIZE, R_VSYNC, R_ASPECT, R_UPSCALE, R_SHARP, R_BRIGHT,
       R_RES, R_ANISO, R_TRI, R_DSSPK, R_DSVOL, R_DSHAP, R_DSHVOL, R_DSRUMBLE, R_DSTRIG, R_DSSWAP,
       R_DSLIGHT, R_DSMOTION, R_FPS, R_DISCORD, R_SKIPCLANK, R_RESUME, R_QUIT,
       R_PRESET, R_TEXQ, R_BLOOM, R_PACE, R_CPU, R_KBM, R_MSENS, R_MINV, R_DSTRIGSTR, R_TROPHIES,
       R_FOV, R_CAMDIST, R_SKIPINTRO, R_SKIPSTART, R_AUTOCONT, R_SHOULDER,
       R_CH_BOLTAMT, R_CH_ADDBOLTS, R_CH_WPN, R_CH_WPNUP, R_CH_WPNMAX, R_CH_WPNRESET, R_CH_GOD,
       R_CH_DEST, R_CH_GO,
       R_LANG, R_FPSCAP, R_STARTSKIP, R_ALLCUTS, R_FREELAND, R_TODDISC, R_POWERPACK, R_CHEATS, R_SAVEUI, R_MSAA, R_SHADOWRES, R_BLOOMRES, R_TEXSHARP, R_CROP,   /* the last four: QfB */
      
       R_PHOTO };
typedef struct { int kind, id; const char* label; } ui_row;
/* Three pages: General; Graphics -- every option that changes how the game
 * is drawn, for fitting it to a slower PC (each scales detail only: the
 * game's own art, effects and framing stay as they are); Controls. */
static const ui_row k_rows_general[] = {
    { K_HEAD, 0, "Display" },
    { K_OPT, R_DISPLAY, "Display mode" },
    { K_OPT, R_WINSIZE, "Window size" },
    { K_OPT, R_VSYNC,   "VSync" },
    { K_OPT, R_ASPECT,  "Aspect ratio" },
    { K_OPT, R_CROP,    "Crop black bars" },
    { K_HEAD, 0, "Camera" },
    { K_OPT, R_FOV,     "Field of view" },
    { K_OPT, R_CAMDIST, "Camera distance" },
    { K_HEAD, 0, "Other" },
    { K_OPT, R_FPS,     "FPS counter" },
    { K_OPT, R_DISCORD, "Discord status" },
    { K_OPT, R_SKIPINTRO, "Logos and notices at boot" },
    { K_OPT, R_SKIPSTART, "PRESS START screen" },
    { K_OPT, R_AUTOCONT, "Continue at start" },
    { K_OPT, R_SKIPCLANK, "Clank levels (testing)" },
    { K_GAP, 0, "" },
    { K_ACT, R_PHOTO,   "Photo mode" },      /* only with the Photo mode mod (page_rows) */
    { K_ACT, R_RESUME,  "Resume" },
    { K_ACT, R_QUIT,    "Quit game" },
};
static const ui_row k_rows_controls[] = {
    { K_HEAD, 0, "Controller" },
    { K_OPT, R_SHOULDER, "Bumpers and triggers" },
    { K_OPT, R_DSSWAP,  "Fire button" },
    { K_OPT, R_DSRUMBLE, "Rumble" },
    { K_OPT, R_DSTRIG,  "Adaptive triggers" },
    { K_OPT, R_DSTRIGSTR, "Trigger strength" },
    { K_HEAD, 0, "DualSense" },
    { K_OPT, R_DSSPK,   "Controller speaker" },
    { K_OPT, R_DSVOL,   "Speaker volume" },
    { K_OPT, R_DSHAP,   "Haptic feedback" },
    { K_OPT, R_DSHVOL,  "Haptic strength" },
    { K_OPT, R_DSLIGHT, "Light bar" },
    { K_OPT, R_DSMOTION, "Motion sensors" },
    { K_HEAD, 0, "Keyboard and mouse" },
    { K_OPT, R_KBM,     "Play with keyboard and mouse" },
    { K_OPT, R_MSENS,   "Mouse sensitivity" },
    { K_OPT, R_MINV,    "Invert mouse Y" },
    { K_GAP, 0, "" },
    { K_ACT, R_RESUME,  "Resume" },
    { K_ACT, R_QUIT,    "Quit game" },
};
static const ui_row k_rows_graphics[] = {
    { K_HEAD, 0, "Quick setup" },
    { K_OPT, R_PRESET,  "Graphics preset" },
    { K_HEAD, 0, "Resolution and image" },
    { K_OPT, R_RES,     "Internal resolution" },
    { K_OPT, R_UPSCALE, "Upscaling" },
    { K_OPT, R_SHARP,   "Sharpness" },
    { K_OPT, R_BRIGHT,  "Brightness" },
    { K_OPT, R_BLOOM,   "Bloom" },
    { K_OPT, R_MSAA,    "Anti-aliasing" },
    { K_HEAD, 0, "Shadows and bloom" },
    { K_OPT, R_SHADOWRES, "Shadow resolution" },
    { K_OPT, R_BLOOMRES,  "Bloom resolution" },
    { K_HEAD, 0, "Textures" },
    { K_OPT, R_TEXQ,    "Texture quality" },
    { K_OPT, R_ANISO,   "Anisotropic filtering" },
    { K_OPT, R_TRI,     "Trilinear filtering" },
    { K_OPT, R_TEXSHARP, "Texture sharpness" },
    { K_HEAD, 0, "Performance" },
    { K_OPT, R_PACE,    "Frame pacing" },
    { K_OPT, R_CPU,     "CPU usage" },
    { K_GAP, 0, "" },
    { K_ACT, R_RESUME,  "Resume" },
    { K_ACT, R_QUIT,    "Quit game" },
};
/* The launcher's Game options and its Frame rate, so the menu and the launcher
 * have the same settings. The game reads most of them once at start: the
 * value says "after restart" until then (value_text). */
static const ui_row k_rows_game[] = {
    { K_HEAD, 0, "Game" },
    { K_OPT, R_LANG,      "Language" },
    { K_OPT, R_FPSCAP,    "Frame rate" },
    { K_HEAD, 0, "Movies and story" },
    { K_OPT, R_STARTSKIP, "START skips movies" },
    { K_OPT, R_ALLCUTS,   "Every cutscene skippable" },
    { K_OPT, R_FREELAND,  "Land anywhere in space" },
    { K_HEAD, 0, "Bonuses and saves" },
    { K_OPT, R_TODDISC,   "Tools of Destruction discount" },
    { K_OPT, R_POWERPACK, "Power pack (pre-order bonus)" },
    { K_OPT, R_CHEATS,    "Cheat menu" },
    { K_OPT, R_SAVEUI,    "Save list screen" },
    { K_GAP, 0, "" },
    { K_ACT, R_RESUME,  "Resume" },
    { K_ACT, R_QUIT,    "Quit game" },
};
/* The Trophies page draws its own list (tr_build); its one row only keeps the
 * row-based code (selection, adjust) on something harmless. */
static const ui_row k_rows_trophies[] = {
    { K_OPT, R_TROPHIES, "Trophies" },
};
/* The cheat menu (RACACIT_CHEATS=1, from the launcher): a Cheats page in the
 * Trophies page's place -- trophies and skill points are off while it is on
 * (and for good in a save a cheat was used in; game/stubs.cpp). What each
 * row does is the title's (rsx_cheat_api); the rows only ask and queue. */
static const ui_row k_rows_cheats[] = {
    { K_HEAD, 0, "Cheats on: no skill points or trophies" },
    { K_OPT, R_CH_BOLTAMT,  "Bolts to add" },
    { K_ACT, R_CH_ADDBOLTS, "Add bolts" },
    { K_HEAD, 0, "Weapons" },
    { K_OPT, R_CH_WPN,      "Weapon" },
    { K_ACT, R_CH_WPNUP,    "Add a level to it" },
    { K_ACT, R_CH_WPNMAX,   "Max out every weapon" },
    { K_ACT, R_CH_WPNRESET, "Reset every weapon to level 1" },
    { K_OPT, R_CH_GOD,      "God mode" },
    { K_HEAD, 0, "Teleport" },
    { K_OPT, R_CH_DEST,     "Destination" },
    { K_ACT, R_CH_GO,       "Go there" },
    { K_GAP, 0, "" },
    { K_ACT, R_RESUME,  "Resume" },
    { K_ACT, R_QUIT,    "Quit game" },
};
static const rsx_cheat_api* s_cheat;
static const int k_ch_bolts[] = { 1000, 10000, 100000, 1000000 };
static int s_ch_bolt = 1, s_ch_wsel, s_ch_dest;
static char s_ch_msg[96]; static int s_ch_msg_row; static unsigned long long s_ch_msg_ms;
/* QfB: General, Graphics and Controls; the Game page's options and the Trophies page are ACiT's. */
#define N_PAGES 3
static const char* k_page_names[5] = { "General", "Graphics", "Controls", "Game", "Trophies" };
static int cheats_mode(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_CHEATS"); on = e && *e == '1'; }
    if (on && s_cheat) { k_page_names[TR_PAGE] = "Cheats"; return 1; }
    return 0;
}
void rsx_host_ui_set_cheats(const rsx_cheat_api* api) { s_cheat = api; }
static int tr_shown(void) { return s_page == TR_PAGE && !cheats_mode(); }
/* QfB: rows Quest for Booty's build has nothing behind: ACiT's own present pass (aspect, upscaling, sharpness,
 * brightness), its renderer and CPU knobs, its game hooks (camera, boot skips, bonuses, cheats, save list) and the
 * keyboard-and-mouse rows (QfB's keyboard and mouse are src/input/host_input.cpp's, always on). */
static int qfb_row_ok(int id)
{
    switch (id) {
    case R_BLOOM: case R_TEXQ: case R_PACE: case R_CPU: case R_CAMDIST: case R_SKIPCLANK: case R_SKIPINTRO: case R_SKIPSTART:
    case R_AUTOCONT: case R_SHOULDER: case R_KBM: case R_MSENS: case R_MINV: case R_LANG: case R_FPSCAP:
    case R_STARTSKIP: case R_ALLCUTS: case R_FREELAND: case R_TODDISC: case R_POWERPACK: case R_CHEATS: case R_SAVEUI:
        return 0;
    default:
        return 1;
    }
}
static const ui_row* page_rows(int p, int* n)
{
    /* Filtered copies, made once. Without the DualSense Plus mod: no
     * DualSense rows (Fire button, adaptive triggers, the DualSense section)
     * -- Rumble stays, it is every controller's. Phones also go without the
     * rows they have no use for: window mode and size, Discord, the DualSense
     * speaker and haptics (USB audio, Windows only) and the mouse (no cursor
     * capture). */
    static ui_row f[4][N_OF(k_rows_controls) + N_OF(k_rows_general) + N_OF(k_rows_graphics) + N_OF(k_rows_game)];
    static int fn[4] = { -1, -1, -1, -1 };
    if (p == TR_PAGE) {
        if (cheats_mode()) { *n = N_OF(k_rows_cheats); return k_rows_cheats; }
        *n = N_OF(k_rows_trophies); return k_rows_trophies;
    }
    if (p < 0 || p > 3) p = 0;
    if (fn[p] < 0) {
        rsx_host_ui_load_options();
        LOCK(); const int plus = s_opt.ds_plus; UNLOCK();
        const ui_row* src = p == 1 ? k_rows_graphics : p == 2 ? k_rows_controls : p == 3 ? k_rows_game : k_rows_general;
        const int ns = p == 1 ? N_OF(k_rows_graphics) : p == 2 ? N_OF(k_rows_controls) : p == 3 ? N_OF(k_rows_game) : N_OF(k_rows_general);
        int k = 0;
        for (int i = 0; i < ns; i++) {
            const int id = src[i].kind == K_OPT ? src[i].id : 0;
            if (!plus && (id == R_DSSWAP || id == R_DSTRIG || id == R_DSTRIGSTR || id == R_DSSPK || id == R_DSVOL ||
                          id == R_DSHAP || id == R_DSHVOL || id == R_DSLIGHT || id == R_DSMOTION ||
                          (src[i].kind == K_HEAD && !strcmp(src[i].label, "DualSense")))) continue;
#ifdef __ANDROID__
            if (id == R_DISPLAY || id == R_WINSIZE || id == R_DISCORD || id == R_DSSPK || id == R_DSVOL ||
                id == R_DSHAP || id == R_DSHVOL || id == R_MSENS || id == R_MINV) continue;
#endif
            if (src[i].kind == K_ACT && src[i].id == R_PHOTO && !rsx_photo_enabled()) continue;
            if (!qfb_row_ok(id)) continue;   /* QfB */
            f[p][k++] = src[i];
        }
        {   /* QfB: a heading left with no option under it goes too */
            int m = 0;
            for (int i = 0; i < k; i++)
                if (!(f[p][i].kind == K_HEAD && (i + 1 >= k || f[p][i + 1].kind != K_OPT))) f[p][m++] = f[p][i];
            k = m;
        }
        fn[p] = k;
    }
    *n = fn[p]; return f[p];
}
static const ui_row* rows(void) { int n; return page_rows(s_page, &n); }
static int n_rows(void) { int n; page_rows(s_page, &n); return n; }
/* Height of the longest page (head and row heights given), so the panel is
 * sized once and does not move when the page changes. */
static float rows_height(float head, float row)
{
    float best = 0.0f;
    for (int p = 0; p < N_PAGES; p++) {
        int n; const ui_row* r = page_rows(p, &n);
        float h = 0.0f;
        for (int i = 0; i < n; i++) h += r[i].kind == K_HEAD ? head : r[i].kind == K_GAP ? row * 0.5f : row;
        if (h > best) best = h;
    }
    return best;
}
#define N_ROWS n_rows()
#define k_rows rows()

/* Graphics presets: internal resolution, texture filtering and texture
 * quality as one choice. "Original" is the PS3's own image: 960x704, plain
 * filtering, every texture level. */
/* QfB: the D3D12 engine's levers -- internal resolution, anisotropic filtering and anti-aliasing (o->msaa: 0 off,
 * 1 FXAA, 2 MSAA 2x, 3 MSAA 4x); "Standard" is what the game starts with. */
static const struct { const char* name; float res; int aniso, msaa; } k_presets[] = {
    { "Low",            0.75f, 0,  0 },
    { "Standard",       1.0f, 16,  0 },
    { "High",           1.5f, 16,  2 },
    { "Ultra",          2.0f, 16,  3 },
    { "Original (PS3)", 1.0f,  0,  0 },
};
static int preset_aniso(int i)   /* the preset's anisotropy, within what the GPU offers */
{
    int an = k_presets[i].aniso;
    while (an > 1 && (float)an > s_max_aniso) an /= 2;
    return an == 1 ? 0 : an;
}
static int preset_of(const rsx_host_options* o)
{
    for (int i = 0; i < N_OF(k_presets); i++)
        if (fabsf(o->res_scale - k_presets[i].res) < 0.01f && o->aniso == preset_aniso(i) &&
            o->msaa == k_presets[i].msaa) return i;   /* QfB */
    return -1;
}

static int row_enabled(int i, const rsx_host_options* o)
{
    if (k_rows[i].kind == K_HEAD || k_rows[i].kind == K_GAP) return 0;
    if (k_rows[i].id == R_WINSIZE) return o->display_mode == RSX_UI_DISPLAY_WINDOWED;
    if (k_rows[i].id == R_TRI) return !o->aniso;   /* QfB: anisotropic filtering blends the mips already */
    if (k_rows[i].id == R_SHARP) return o->upscale == RSX_UI_UPSCALE_SHARP;
    if (k_rows[i].id == R_DSVOL) return o->ds_speaker;
    if (k_rows[i].id == R_DSHVOL) return o->ds_haptics;
    if (k_rows[i].id == R_DSTRIGSTR) return o->ds_triggers;
    if (k_rows[i].id == R_MSENS || k_rows[i].id == R_MINV) return o->kbm;
    return 1;
}

/* ---- the cheat rows ---------------------------------------------------- */
static void open_menu(int open);
static void ch_say(int row, const char* msg) { snprintf(s_ch_msg, sizeof s_ch_msg, "%s", msg); s_ch_msg_row = row; s_ch_msg_ms = now_ms(); }
static int ch_weapons(int* ids, int max) { return s_cheat && s_cheat->weapons ? s_cheat->weapons(ids, max) : 0; }
static int ch_weapon_sel(void)   /* the selected weapon's id, or -1 */
{
    int ids[32]; const int n = ch_weapons(ids, 32);
    if (n <= 0) return -1;
    if (s_ch_wsel >= n) s_ch_wsel = n - 1;
    if (s_ch_wsel < 0) s_ch_wsel = 0;
    return ids[s_ch_wsel];
}
static int ch_value(int id, char* b, size_t n)   /* 1 if `id` is a cheat row */
{
    if (id < R_CH_BOLTAMT || id > R_CH_GO) return 0;
    b[0] = 0;
    if (s_ch_msg_row == id && now_ms() - s_ch_msg_ms < 4000) { snprintf(b, n, "%s", s_ch_msg); return 1; }
    switch (id) {
    case R_CH_BOLTAMT: { const int v = k_ch_bolts[s_ch_bolt];
        if (v >= 1000000) snprintf(b, n, "%d,%03d,%03d", v / 1000000, v / 1000 % 1000, v % 1000);
        else snprintf(b, n, "%d,%03d", v / 1000, v % 1000); break; }
    case R_CH_WPN: {
        const int w = ch_weapon_sel();
        char nm[64] = ""; int lv = 0, top = 0;
        if (w < 0 || !s_cheat->weapon(w, nm, sizeof nm, &lv, &top)) { snprintf(b, n, "No weapons with levels yet"); break; }
        snprintf(b, n, "%s  %d / %d", nm, lv + 1, top + 1); break; }
    case R_CH_GOD: snprintf(b, n, "%s", s_cheat && s_cheat->god && s_cheat->god() ? "On" : "Off"); break;
    case R_CH_DEST: {
        const int nd = s_cheat && s_cheat->n_dests ? s_cheat->n_dests() : 0;
        if (nd <= 0) break;
        s_ch_dest = (s_ch_dest % nd + nd) % nd;
        snprintf(b, n, "%s", s_cheat->dest(s_ch_dest)); break; }
    default: break;
    }
    return 1;
}
/* Left / right on a cheat row (and Enter / Cross, dir 1): 1 if handled. */
static int ch_adjust(int id, int dir, int enter)
{
    if (id < R_CH_BOLTAMT || id > R_CH_GO || !s_cheat) return 0;
    switch (id) {
    case R_CH_BOLTAMT: s_ch_bolt = (s_ch_bolt + dir + N_OF(k_ch_bolts)) % N_OF(k_ch_bolts); break;
    case R_CH_WPN: { int ids[32]; const int nw = ch_weapons(ids, 32); if (nw > 0) s_ch_wsel = (s_ch_wsel + dir + nw) % nw; break; }
    case R_CH_GOD: s_cheat->command(RSX_CHEAT_GOD, !(s_cheat->god && s_cheat->god())); break;
    case R_CH_DEST: { const int nd = s_cheat->n_dests ? s_cheat->n_dests() : 0; if (nd > 0) s_ch_dest = (s_ch_dest + dir + nd) % nd; break; }
    case R_CH_ADDBOLTS: if (enter) { s_cheat->command(RSX_CHEAT_BOLTS, k_ch_bolts[s_ch_bolt]); ch_say(id, "Added"); } break;
    case R_CH_WPNUP: if (enter) { const int w = ch_weapon_sel();
        if (w >= 0) { s_cheat->command(RSX_CHEAT_WEAPON_UP, w); ch_say(id, "One level up"); } else ch_say(id, "No weapon picked"); } break;
    case R_CH_WPNMAX: if (enter) { s_cheat->command(RSX_CHEAT_WEAPONS_MAX, 0); ch_say(id, "Done"); } break;
    case R_CH_WPNRESET: if (enter) { s_cheat->command(RSX_CHEAT_WEAPONS_RESET, 0); ch_say(id, "Done"); } break;
    case R_CH_GO: if (enter) { s_cheat->command(RSX_CHEAT_GO, s_ch_dest); ch_say(id, "On the way"); open_menu(0); } break;
    }
    return 1;
}

static void value_text(int id, const rsx_host_options* o, char* b, size_t n)
{
    if (ch_value(id, b, n)) return;
    b[0] = 0;
    switch (id) {
    case R_DISPLAY: snprintf(b, n, "%s", o->display_mode == RSX_UI_DISPLAY_EXCLUSIVE ? "Exclusive fullscreen"
                                       : o->display_mode == RSX_UI_DISPLAY_BORDERLESS ? "Borderless fullscreen" : "Windowed"); break;
    case R_WINSIZE: {
        int w = o->win_w, h = o->win_h;
        if (!w && s_win) SDL_GetWindowSize(s_win, &w, &h);
        if (!w) qfb_ui_window_size(&w, &h);   /* QfB */
        snprintf(b, n, "%d x %d", w, h); break; }
    case R_VSYNC:   snprintf(b, n, "%s", o->vsync == RSX_UI_VSYNC_FIFO ? "On" : "Off"); break;   /* QfB: the engine has on and off */
    case R_ASPECT:  snprintf(b, n, "%s", o->keep_aspect ? "16:9" : "Stretch to window"); break;
    case R_UPSCALE: snprintf(b, n, "%s", o->upscale == RSX_UI_UPSCALE_SHARP ? "Sharp (bicubic + sharpen)"
                                       : o->upscale == RSX_UI_UPSCALE_NEAREST ? "Nearest (pixelated)" : "Bilinear"); break;
    case R_SHARP:   snprintf(b, n, "%d%%", o->sharpness * 10); break;
    case R_BRIGHT:  snprintf(b, n, "%+d", o->brightness); if (!o->brightness) snprintf(b, n, "Default"); break;
    case R_RES: {   /* QfB: the game draws 1280x720, and the engine changes the scale at once */
        const int w = (int)(1280.0f * o->res_scale + 0.5f), h = (int)(720.0f * o->res_scale + 0.5f);
        snprintf(b, n, "%gx  (%dx%d)", (double)o->res_scale, w, h); break; }
    case R_ANISO:   if (o->aniso) snprintf(b, n, "%dx", o->aniso); else snprintf(b, n, "Off"); break;
    case R_TRI:     snprintf(b, n, "%s", o->aniso ? "On (with anisotropic)" : o->trilinear ? "On" : "Off"); break;
    case R_SHADOWRES: snprintf(b, n, "%s", o->shadow_res == 4 ? "Very high (4x)" : o->shadow_res == 2 ? "High (2x)" : "Original (PS3)"); break;
    case R_BLOOMRES:  snprintf(b, n, "%s", o->bloom_res == 4 ? "Very high (4x)" : o->bloom_res == 2 ? "High (2x)" : "Original (PS3)"); break;
    case R_TEXSHARP:  snprintf(b, n, "%s", o->tex_sharp == 2 ? "Sharpest" : o->tex_sharp ? "Sharper" : "Default"); break;
    case R_CROP:      snprintf(b, n, "%s", o->crop_bars ? "On" : "Off"); break;
    case R_DSSPK:   snprintf(b, n, "%s", o->ds_speaker ? "On" : "Off"); break;
    case R_DSVOL:   snprintf(b, n, "%d%%", o->ds_volume); break;
    case R_DSHAP:   snprintf(b, n, "%s", o->ds_haptics ? "On" : "Off (rumble motors)"); break;
    case R_DSHVOL:  snprintf(b, n, "%d%%", o->ds_haptic_vol); break;
    case R_DSRUMBLE: if (o->ds_rumble) snprintf(b, n, "%d%%", o->ds_rumble); else snprintf(b, n, "Off"); break;
    case R_DSTRIG:  snprintf(b, n, "%s", o->ds_triggers ? "On" : "Off"); break;
    case R_DSTRIGSTR: snprintf(b, n, "%d%%", o->ds_trig_str); break;
    case R_DSSWAP:  snprintf(b, n, "%s", o->ds_swap ? "R2 (Rift Apart layout)" : "R1 (PS3 layout)"); break;
    case R_DSLIGHT: snprintf(b, n, "%s", o->ds_lightbar ? "On" : "Off"); break;
    case R_DSMOTION: snprintf(b, n, "%s", o->ds_motion ? "On" : "Off"); break;
    case R_SHOULDER: snprintf(b, n, "%s", o->shoulder_swap ? "Swapped (triggers are L1/R1)" : "As on the PS3"); break;
    case R_PRESET: { const int p = preset_of(o); snprintf(b, n, "%s", p >= 0 ? k_presets[p].name : "Custom"); break; }
    case R_TEXQ:    snprintf(b, n, "%s%s", o->tex_quality == 2 ? "Low" : o->tex_quality == 1 ? "Medium" : "High (original)",
                         o->tex_quality != s_texq_active ? "  - after restart" : ""); break;
    case R_BLOOM:   snprintf(b, n, "%s", o->bloom ? "On" : "Off"); break;
    case R_MSAA: { static const char* const t[] = { "Off", "FXAA", "MSAA 2x", "MSAA 4x", "MSAA 8x" };   /* QfB */
                   snprintf(b, n, "%s", t[clampi(o->msaa, 0, 4)]); break; }
    case R_PACE:    snprintf(b, n, "%s", o->present_pace ? "On (even 60 Hz)" : "Off (turn on if motion stutters)"); break;
    case R_CPU:     snprintf(b, n, "%s", o->cpu_mode ? "Maximum (spin on all cores)" : "Efficient"); break;
    case R_KBM:     snprintf(b, n, "%s", o->kbm ? "On" : "Off"); break;
    case R_MSENS:   snprintf(b, n, "%d%%", o->mouse_sens); break;
    case R_MINV:    snprintf(b, n, "%s", o->mouse_invert ? "On" : "Off"); break;
    case R_FOV:     snprintf(b, n, "%d%%%s", o->fov, o->fov == 100 ? " (as the game has it)" : ""); break;
    case R_CAMDIST: snprintf(b, n, "%d%%%s", o->cam_dist, o->cam_dist == 100 ? " (as the game has it)" : ""); break;
    case R_FPS:    snprintf(b, n, "%s", o->fps ? "On" : "Off"); break;
    case R_DISCORD: snprintf(b, n, "%s", o->discord ? "On" : "Off"); break;
    case R_SKIPCLANK: snprintf(b, n, "%s", o->skip_clank ? "Skip" : "Play"); break;
    case R_SKIPINTRO: snprintf(b, n, "%s", o->skip_intro ? "Skip" : "Show"); break;
    case R_SKIPSTART: snprintf(b, n, "%s", !o->skip_press_start ? "Show" : o->skip_intro ? "Skip" : "Skip (with logos skipped)"); break;
    case R_AUTOCONT: snprintf(b, n, "%s", o->auto_continue ? "Latest save" : "Off (main menu)"); break;
    case R_LANG:    snprintf(b, n, "%s", k_lang_names[o->language]); break;
    case R_FPSCAP:  if (o->fps_cap > 60) snprintf(b, n, "%d fps (set in settings.txt)", o->fps_cap);
                    else snprintf(b, n, "%s", o->fps_cap > 0 && o->fps_cap < 60 ? "Steady 30 fps (for slower PCs)" : "60 fps"); break;
    case R_STARTSKIP: snprintf(b, n, "%s", o->start_skips_movies ? "Yes" : "No"); break;
    case R_ALLCUTS: snprintf(b, n, "%s", o->all_cutscenes ? "Yes" : "No (as the game)"); break;
    case R_FREELAND: snprintf(b, n, "%s", o->free_landing ? "Yes" : "No (as the game)"); break;
    case R_TODDISC: snprintf(b, n, "%s", o->tod_discount ? "On" : "Off"); break;
    case R_POWERPACK: snprintf(b, n, "%s", o->power_pack ? "On" : "Off"); break;
    case R_CHEATS:  snprintf(b, n, "%s", o->cheats ? "On (no skill points or trophies)" : "Off"); break;
    case R_SAVEUI:  snprintf(b, n, "%s", o->save_ui ? "On" : "Off"); break;
    case R_QUIT:    if (s_quit_armed) snprintf(b, n, "Press again to quit"); break;
    default: break;
    }
    /* The game reads these once at start (save_ui is read at each save screen). */
    const rsx_host_options* s = &s_game_start;
    const int later = (id == R_LANG && o->language != s->language) || (id == R_FPSCAP && o->fps_cap != s->fps_cap)
                   || (id == R_STARTSKIP && o->start_skips_movies != s->start_skips_movies)
                   || (id == R_ALLCUTS && o->all_cutscenes != s->all_cutscenes)
                   || (id == R_FREELAND && o->free_landing != s->free_landing)
                   || (id == R_TODDISC && o->tod_discount != s->tod_discount)
                   || (id == R_POWERPACK && o->power_pack != s->power_pack) || (id == R_CHEATS && o->cheats != s->cheats);
    if (later) { const size_t l = strlen(b); snprintf(b + l, n - l, "  - after restart"); }
}

static int cycle(int v, int n, int dir) { return ((v + dir) % n + n) % n; }

/* Change the option on row `id` one step in `dir` (-1 / +1). */
static void adjust(int id, int dir)
{
    if (ch_adjust(id, dir, 0)) return;
    int window = 0;
    LOCK();
    rsx_host_options* o = &s_opt;
    switch (id) {
    case R_DISPLAY:
        o->display_mode = cycle(o->display_mode, 3, dir);
        if (o->display_mode != RSX_UI_DISPLAY_WINDOWED) s_last_full = o->display_mode;
        window = 1; break;
    case R_WINSIZE: {
        int dw, dh; UNLOCK(); desktop_size(&dw, &dh); LOCK();
        int fit = 0;   /* presets that fit on the desktop */
        while (fit < N_OF(k_win) && k_win[fit][0] <= dw && k_win[fit][1] <= dh) fit++;
        if (!fit) fit = 1;
        int cur = -1, w = o->win_w, h = o->win_h;
        if (!w && s_win) { UNLOCK(); SDL_GetWindowSize(s_win, &w, &h); LOCK(); }
        if (!w) { UNLOCK(); qfb_ui_window_size(&w, &h); LOCK(); }   /* QfB */
        for (int i = 0; i < fit; i++) if (k_win[i][0] == w && k_win[i][1] == h) cur = i;
        if (cur < 0) { cur = 0; for (int i = 0; i < fit; i++) if (k_win[i][0] < w) cur = i; if (dir < 0) cur++; }
        cur = cycle(cur, fit, dir);
        o->win_w = k_win[cur][0]; o->win_h = k_win[cur][1];
        window = 1; break; }
    case R_VSYNC:   o->vsync = o->vsync == RSX_UI_VSYNC_FIFO ? RSX_UI_VSYNC_IMMEDIATE : RSX_UI_VSYNC_FIFO; o->swap_gen++; break;   /* QfB */
    case R_ASPECT:  o->keep_aspect = !o->keep_aspect; break;
    case R_UPSCALE: o->upscale = cycle(o->upscale, 3, dir); break;
    case R_SHARP:   o->sharpness = clampi(o->sharpness + dir, 0, 10); break;
    case R_BRIGHT:  o->brightness = clampi(o->brightness + dir, -5, 5); break;
    case R_RES: {
        int cur = 2;
        for (int i = 0; i < N_OF(k_res); i++) if (fabsf(k_res[i] - o->res_scale) < 0.01f) cur = i;
        o->res_scale = k_res[cycle(cur, N_OF(k_res), dir)]; break; }
    case R_ANISO: {
        int n = 1; while (n < N_OF(k_aniso) && (float)k_aniso[n] <= s_max_aniso) n++;
        int cur = 0; for (int i = 0; i < n; i++) if (k_aniso[i] == o->aniso) cur = i;
        o->aniso = k_aniso[cycle(cur, n, dir)]; o->sampler_gen++; break; }
    case R_TRI:     o->trilinear = !o->trilinear; o->sampler_gen++; break;
    case R_SHADOWRES: { const int c = cycle(o->shadow_res == 4 ? 2 : o->shadow_res == 2 ? 1 : 0, 3, dir); o->shadow_res = 1 << c; break; }
    case R_BLOOMRES:  { const int c = cycle(o->bloom_res == 4 ? 2 : o->bloom_res == 2 ? 1 : 0, 3, dir); o->bloom_res = 1 << c; break; }
    case R_TEXSHARP:  o->tex_sharp = cycle(o->tex_sharp, 3, dir); o->sampler_gen++; break;
    case R_CROP:      o->crop_bars = !o->crop_bars; break;
    case R_DSSPK:   o->ds_speaker = !o->ds_speaker; break;
    case R_DSVOL:   o->ds_volume = clampi(o->ds_volume + dir * 5, 0, 100); break;
    case R_DSHAP:   o->ds_haptics = !o->ds_haptics; break;
    case R_DSHVOL:  o->ds_haptic_vol = clampi(o->ds_haptic_vol + dir * 5, 0, 100); break;
    case R_DSRUMBLE: o->ds_rumble = clampi(o->ds_rumble + dir * 10, 0, 100); break;
    case R_DSTRIG:  o->ds_triggers = !o->ds_triggers; break;
    case R_DSTRIGSTR: o->ds_trig_str = clampi(o->ds_trig_str + dir * 10, 10, 100); break;
    case R_DSSWAP:  o->ds_swap = !o->ds_swap; break;
    case R_DSLIGHT: o->ds_lightbar = !o->ds_lightbar; break;
    case R_DSMOTION: o->ds_motion = !o->ds_motion; break;
    case R_SHOULDER: o->shoulder_swap = !o->shoulder_swap; break;
    case R_PRESET: {
        int cur = preset_of(o);
        cur = cur < 0 ? (dir > 0 ? 0 : N_OF(k_presets) - 1) : cycle(cur, N_OF(k_presets), dir);
        o->res_scale = k_presets[cur].res; o->msaa = k_presets[cur].msaa;   /* QfB */
        __atomic_store_n(&g_racacit_msaa, o->msaa, __ATOMIC_RELAXED);
        o->aniso = preset_aniso(cur); o->sampler_gen++; break; }
    case R_TEXQ:    o->tex_quality = cycle(o->tex_quality, 3, -dir); break;
    case R_BLOOM:   o->bloom = cycle(o->bloom, 2, dir); __atomic_store_n(&g_racacit_bloom, o->bloom, __ATOMIC_RELAXED); break;
    case R_MSAA:    o->msaa = cycle(o->msaa, 5, dir); __atomic_store_n(&g_racacit_msaa, o->msaa, __ATOMIC_RELAXED); break;   /* QfB: 5 modes */
    case R_PACE:    o->present_pace = !o->present_pace; g_racacit_present_pace = o->present_pace; break;
    case R_CPU:     o->cpu_mode = !o->cpu_mode; g_racacit_spu_spin_us = o->cpu_mode ? 200 : 30; break;
    case R_KBM:     o->kbm = !o->kbm; break;
    case R_MSENS:   o->mouse_sens = clampi(o->mouse_sens + dir * (o->mouse_sens + dir * 5 > 100 ? 25 : 10), 10, 500); break;
    case R_MINV:    o->mouse_invert = !o->mouse_invert; break;
    case R_FOV:     o->fov = clampi(o->fov + dir * 5, 75, 150); break;
    case R_CAMDIST: o->cam_dist = clampi(o->cam_dist + dir * 10, 50, 200); break;
    case R_FPS:    o->fps = !o->fps; break;
    case R_DISCORD: o->discord = !o->discord; break;
    case R_SKIPCLANK: o->skip_clank = !o->skip_clank; break;
    case R_SKIPINTRO: o->skip_intro = !o->skip_intro; break;
    case R_SKIPSTART: o->skip_press_start = !o->skip_press_start; break;
    case R_AUTOCONT: o->auto_continue = !o->auto_continue; break;
    case R_LANG:    o->language = cycle(o->language, (int)N_OF(k_lang_codes), dir); break;
    case R_FPSCAP:  o->fps_cap = o->fps_cap == 0 ? 30 : 0; break;   /* 60 <-> steady 30 (a cap set by hand goes to 60) */
    case R_STARTSKIP: o->start_skips_movies = !o->start_skips_movies; break;
    case R_ALLCUTS: o->all_cutscenes = !o->all_cutscenes; break;
    case R_FREELAND: o->free_landing = !o->free_landing; break;
    case R_TODDISC: o->tod_discount = !o->tod_discount; break;
    case R_POWERPACK: o->power_pack = !o->power_pack; break;
    case R_CHEATS:  o->cheats = !o->cheats; break;
    case R_SAVEUI:  o->save_ui = !o->save_ui; break;
    default: UNLOCK(); return;
    }
    o->gen++;
    UNLOCK();
    if (window) { apply_window(); update_cursor(); }
    s_dirty_ms = now_ms();
    {   /* every change in log.txt: what a player changed, for bug reports */
        const char* label = "?";
        for (int p = 0; p < N_PAGES && !strcmp(label, "?"); p++) {
            int n; const ui_row* r = page_rows(p, &n);
            for (int i = 0; i < n; i++) if (r[i].kind == K_OPT && r[i].id == id) { label = r[i].label; break; }
        }
        rsx_host_options cur; rsx_host_ui_options(&cur);
        char val[96]; value_text(id, &cur, val, sizeof val);
        fprintf(stderr, "[settings] %s: %s%c", label, val, 10);
    }
}

static void mouse_capture(int on);
static int s_mcap, s_mcap_resume;   /* see "Keyboard and mouse for the game" */
static const char* s_menu_src = "?";   /* what opened or closed it, for the log */
void racit_pad_host_cancel(void);        /* libs/input/cellPad.c */
void racit_save_autopick_cancel(void);   /* libs/system/cellSaveData.c */
static void open_menu(int open)
{
    if (open == s_open) return;
    __atomic_store_n(&s_open, open, __ATOMIC_RELEASE);   /* read by rsx_host_ui_capturing on game threads */
    /* A person opened Settings: anything Continue at start still had pending
     * (a Cross to deliver, a save to pick) is dropped now. */
    if (open) { racit_pad_host_cancel(); racit_save_autopick_cancel(); }
    s_quit_armed = 0;
    fprintf(stderr, "[settings] menu %s (%s)%c", open ? "opened" : "closed", s_menu_src, 10);
    s_menu_src = "?";
    if (open) { s_mcap_resume = s_mcap; mouse_capture(0); }
    else if (s_mcap_resume) { s_mcap_resume = 0; LOCK(); const int on = s_opt.kbm; UNLOCK(); if (on) mouse_capture(1); }
    if (open) {
        /* First selectable row. */
        rsx_host_options o; rsx_host_ui_options(&o);
        if (s_sel <= 0 || s_sel >= N_ROWS || !row_enabled(s_sel, &o))
            for (s_sel = 0; s_sel < N_ROWS && !row_enabled(s_sel, &o); s_sel++) {}
    } else if (s_dirty_ms) {
        settings_save(); s_dirty_ms = 0;
    }
    update_cursor();
}

/* Photo mode opened or closed (rsx_photo.c): the game's mouse capture is let
 * go while it is open (its own right button turns the camera) and comes back
 * after, as for the menu. */
void rsx_host_ui_photo_opened(int open)
{
    if (open) { s_mcap_resume = s_mcap; mouse_capture(0); if (s_win) SDL_ShowCursor(SDL_ENABLE); }
    else {
        if (s_mcap_resume) { s_mcap_resume = 0; LOCK(); const int on = s_opt.kbm; UNLOCK(); if (on) mouse_capture(1); }
        update_cursor();
    }
}

static void move_sel(int dir)
{
    rsx_host_options o; rsx_host_ui_options(&o);
    for (int k = 0, i = s_sel; k < N_ROWS; k++) {
        i = cycle(i, N_ROWS, dir);
        if (row_enabled(i, &o)) { s_sel = i; break; }
    }
    s_quit_armed = 0;
}

/* Switch to page `page` (0 General, 1 Graphics, 2 Controls, 3 Game, TR_PAGE; wraps) at its
 * first selectable row. */
static void set_page(int page)
{
    page = (page % N_PAGES + N_PAGES) % N_PAGES;
    if (page == s_page) return;
    s_page = page;
    rsx_host_options o; rsx_host_ui_options(&o);
    for (s_sel = 0; s_sel < N_ROWS && !row_enabled(s_sel, &o); s_sel++) {}
    s_quit_armed = 0;
}

/* Enter / Cross / click on the selected row. Returns 1 for quit. */
static int activate(int dir)
{
    if (s_sel < 0 || s_sel >= N_ROWS) return 0;
    const int id = k_rows[s_sel].id;
    if (id == R_RESUME) { open_menu(0); return 0; }
    if (id == R_PHOTO) { s_menu_src = "Photo mode"; open_menu(0); rsx_photo_open(1, "Settings menu"); return 0; }
    if (ch_adjust(id, dir >= 0 ? 1 : -1, 1)) return 0;
    if (id == R_QUIT) {
        if (s_quit_armed) { if (s_dirty_ms) { settings_save(); s_dirty_ms = 0; } return 1; }
        s_quit_armed = 1; return 0;
    }
    adjust(id, dir);
    return 0;
}

static void toggle_fullscreen(void)
{
    LOCK();
    s_opt.display_mode = s_opt.display_mode == RSX_UI_DISPLAY_WINDOWED ? s_last_full : RSX_UI_DISPLAY_WINDOWED;
    s_opt.gen++;
    UNLOCK();
    apply_window();
    update_cursor();
    settings_save();
}

static int s_sv_active;      /* the save screen is up: written by the guest's save call, read with sv_up() */
static int sv_up(void) { return __atomic_load_n(&s_sv_active, __ATOMIC_ACQUIRE); }
static int sv_event(const SDL_Event* e);

/* The message dialog (rsx_host_ui_msg_open), under the lock. s_md_shown and
 * s_md_ask copy s_md.shown and s_md.shown && s_md.ask for the threads that
 * only ask whether one is up (the pad library, the render loop): md_flags
 * writes them under the lock after every change to s_md, and SDL's atomic
 * get and set are full memory barriers. */
#define MD_LINE  200
#define MD_LINES 24
static struct {
    int id, next_id;              /* the dialog up (0: none), the last id handed out */
    unsigned type;                /* its CellMsgDialogType bits (MD_* below) */
    int shown, ask;               /* drawn; the player answers its buttons */
    int yes;                      /* Yes/No: the highlight is on Yes */
    int answer;                   /* the player's answer, not yet collected (0: none) */
    char text[1024];              /* folded to the font's ASCII, line breaks kept */
    int bar[2];                   /* progress bars, percent */
    char bar_msg[2][160];
    int bx0[2], bx1[2], by0, by1, nb;   /* its buttons on screen, target pixels (the mouse) */
    int held[2];                  /* the left stick is pushed (x, y): one step per push */
} s_md;
static SDL_atomic_t s_md_shown, s_md_ask;
static void md_flags(void) { SDL_AtomicSet(&s_md_shown, s_md.shown); SDL_AtomicSet(&s_md_ask, s_md.shown && s_md.ask); }
/* CellMsgDialogType bits (libs/system/cellMsgDialog.h) the panel reads. */
#define MD_SE_NORMAL  0x00000001u     /* clear: an error message */
#define MD_BUTTONS    0x00000030u
#define MD_YESNO      0x00000010u
#define MD_NO_CANCEL  0x00000080u     /* Circle does not close an OK dialog */
#define MD_CURSOR_NO  0x00000100u     /* the highlight starts on No */
#define MD_BARS       0x0000F000u
#define MD_BAR_DOUBLE 0x00002000u

int rsx_host_ui_capturing(void)
{
    return __atomic_load_n(&s_open, __ATOMIC_ACQUIRE) || __atomic_load_n(&s_sv_active, __ATOMIC_ACQUIRE) ||
           SDL_AtomicGet(&s_md_ask) || rsx_photo_active() || rsx_photo_open_pending();
}
int rsx_host_ui_modal(void) { return sv_up() || SDL_AtomicGet(&s_md_ask); }
int rsx_host_ui_pumps_events(void) { return __atomic_load_n(&s_win_up, __ATOMIC_ACQUIRE); }

int rsx_host_ui_visible(void)
{
    if (s_open || sv_up() || s_tr.pop_n || s_note.on || SDL_AtomicGet(&s_md_shown) || rsx_photo_visible()) return 1;
    LOCK(); const int f = s_opt.fps; UNLOCK();
    return f;
}

/* ---------------------------------------------------------------------------
 * Input
 * -------------------------------------------------------------------------*/
static int mouse_row(int wx, int wy)
{
    LOCK();
    const float x = (float)wx * s_hit.sx, y = (float)wy * s_hit.sy;
    int r = -1;
    if (x >= (float)s_hit.x0 && x < (float)s_hit.x1)
        for (int i = 0; i < s_hit.n && i < 32; i++)
            if (y >= (float)s_hit.y0[i] && y < (float)s_hit.y1[i]) { r = i; break; }
    UNLOCK();
    return r;
}

/* ---------------------------------------------------------------------------
 * Keyboard and mouse for the game (cellPad.c reads them)
 * -------------------------------------------------------------------------*/
volatile int g_racacit_kbm_on;      /* set by cellPad: keyboard and mouse play */
/* s_mcap: the cursor is captured (relative mouse mode); s_mcap_resume: it
 * was when the menu opened, so it is again when the menu closes. */
static int s_mdx, s_mdy, s_mwheel;  /* since the last take, under the lock */
static unsigned s_mbtn, s_mbtn_tap; /* buttons held / pressed since the last take */
static int s_mtest;                 /* the test hook moved the mouse: captured from then on, as a
                                     * real capture stays on between moves */
#define TEST_KEYS 8
static struct { int key; unsigned long long until; } s_tkey[TEST_KEYS];
static volatile int s_tkey_n;       /* test keys set (a cheap "none" for the pad poll) */

static void mouse_capture(int on)
{
#ifdef __ANDROID__
    on = 0;   /* touch screens: the touch controls, no cursor */
#endif
    if (!s_win || (on && SDL_GetKeyboardFocus() != s_win)) return;
    const SDL_bool wanted = on ? SDL_TRUE : SDL_FALSE;
    if (SDL_GetRelativeMouseMode() != wanted) SDL_SetRelativeMouseMode(wanted);
    const int captured = SDL_GetRelativeMouseMode() == SDL_TRUE;
    LOCK();
    s_mcap = captured;
    s_mdx = s_mdy = s_mwheel = 0;
    s_mbtn = s_mbtn_tap = 0;
    UNLOCK();
    if (!captured) update_cursor();
}

int rsx_host_ui_mouse_take(int* dx, int* dy, int* wheel, unsigned* buttons)
{
    LOCK();
    *dx = s_mdx; *dy = s_mdy; *wheel = s_mwheel; *buttons = s_mbtn | s_mbtn_tap;
    s_mdx = s_mdy = s_mwheel = 0; s_mbtn_tap = 0;
    const int r = s_mcap || s_mtest;
    UNLOCK();
    return r;
}

int rsx_host_ui_test_key(int key)
{
    if (!s_tkey_n) return 0;
    const unsigned long long t = now_ms();
    int r = 0, n = 0;
    LOCK();
    for (int i = 0; i < TEST_KEYS; i++)
        if (s_tkey[i].until) {
            if (t >= s_tkey[i].until) { s_tkey[i].until = 0; continue; }
            n++;
            if (key < 0 || s_tkey[i].key == key) r = 1;
        }
    s_tkey_n = n;
    UNLOCK();
    return r;
}

/* One press, one step: the same controller button down again within 120 ms
 * is the same press. Since v80 the owner's controller delivered 2-4 down
 * events per press (the touchpad opened and closed the menu at once, and
 * d-pad moves skipped 3-4 rows); the game reads the pad's state, only these
 * screens read events. Until 0.9.7 only the Settings menu had this, and the
 * save list skipped rows on a DualSense (owner, 0.9.7: "it will just skip
 * over certain options"). The first repeats are logged with their spacing
 * and device. */
static int pad_repeat_press(const SDL_Event* e)
{
    static Uint64 s_last[SDL_CONTROLLER_BUTTON_MAX]; static SDL_JoystickID s_last_id[SDL_CONTROLLER_BUTTON_MAX];
    static int s_logged;
    const int b = e->cbutton.button;
    if (b < 0 || b >= SDL_CONTROLLER_BUTTON_MAX) return 0;
    const Uint64 t = SDL_GetTicks64();
    if (s_last[b] && t - s_last[b] < 120) {
        if (s_logged < 12) { s_logged++;
            fprintf(stderr, "[settings] controller button %d down again after %llu ms (device %d, before %d): same press, ignored%c",
                    b, (unsigned long long)(t - s_last[b]), (int)e->cbutton.which, (int)s_last_id[b], 10); }
        return 1;
    }
    s_last[b] = t; s_last_id[b] = e->cbutton.which;
    return 0;
}

/* The Trophies page: move the selection, scrolling with it. */
static void tr_move(int d)
{
    LOCK();
    if (s_tr.n > 0) {
        s_tr.sel = clampi(s_tr.sel + d, 0, s_tr.n - 1);
        const int vis = s_tr.vis > 0 ? s_tr.vis : 1;
        if (s_tr.sel < s_tr.top) s_tr.top = s_tr.sel;
        if (s_tr.sel >= s_tr.top + vis) s_tr.top = s_tr.sel - vis + 1;
    }
    UNLOCK();
}
static void tr_toggle_hidden(void)
{
    LOCK(); s_tr.show_hidden = !s_tr.show_hidden; const int on = s_tr.show_hidden; UNLOCK();
    fprintf(stderr, "[settings] Trophies: hidden trophies' details %s%c", on ? "shown" : "hidden", 10);
}

/* Input while a message dialog waits for the player. Returns 1 when the event
 * was the dialog's; the rest (F1, F11, the PS button, the touchpad, L3+R3)
 * goes on as usual, so the Settings menu still opens -- and can quit the game
 * -- over it. Cross / Enter: the highlighted button. Circle / Esc: No, and on
 * an OK dialog ESCAPE, as the system reports Circle, unless the title turned
 * that off (then nothing). */
static int md_event(const SDL_Event* e)
{
    LOCK();
    if (!s_md.shown || !s_md.ask) { UNLOCK(); return 0; }
    const int yesno = (s_md.type & MD_BUTTONS) == MD_YESNO;
    const int enter = yesno ? (s_md.yes ? RSX_MSG_YES : RSX_MSG_NO) : RSX_MSG_OK;
    const int back = yesno ? RSX_MSG_NO : (s_md.type & MD_NO_CANCEL) ? 0 : RSX_MSG_ESCAPE;
    int used = 1, b = 0;
    switch (e->type) {
    case SDL_KEYDOWN:
        switch (e->key.keysym.sym) {
        case SDLK_LEFT: case SDLK_RIGHT: case SDLK_UP: case SDLK_DOWN: case SDLK_TAB:
        case SDLK_a: case SDLK_d: case SDLK_w: case SDLK_s:
            if (yesno) s_md.yes = !s_md.yes;
            break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE:
            if (e->key.keysym.mod & KMOD_ALT) { used = 0; break; }   /* Alt+Enter: fullscreen */
            if (!e->key.repeat) b = enter;
            break;
        case SDLK_ESCAPE: case SDLK_BACKSPACE: if (!e->key.repeat) b = back; break;
        default: used = 0; break;
        }
        break;
    case SDL_CONTROLLERBUTTONDOWN:
        switch (e->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
        case SDL_CONTROLLER_BUTTON_DPAD_UP: case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
            if (yesno) s_md.yes = !s_md.yes;
            break;
        case SDL_CONTROLLER_BUTTON_A: b = enter; break;
        case SDL_CONTROLLER_BUTTON_B: b = back; break;
        default: used = 0; break;
        }
        break;
    case SDL_CONTROLLERAXISMOTION: {
        if (e->caxis.axis != SDL_CONTROLLER_AXIS_LEFTX && e->caxis.axis != SDL_CONTROLLER_AXIS_LEFTY) { used = 0; break; }
        const int a = e->caxis.axis == SDL_CONTROLLER_AXIS_LEFTY;
        const int v = e->caxis.value;
        if (abs(v) < 12000) s_md.held[a] = 0;
        else if (abs(v) > 20000 && !s_md.held[a]) { s_md.held[a] = 1; if (yesno) s_md.yes = !s_md.yes; }
        break; }
    case SDL_MOUSEMOTION: case SDL_MOUSEBUTTONDOWN: {
        /* A click off the buttons does nothing: it must not take the mouse for the camera. */
        const int down = e->type == SDL_MOUSEBUTTONDOWN;
        const float x = (float)(down ? e->button.x : e->motion.x) * s_hit.sx;
        const float y = (float)(down ? e->button.y : e->motion.y) * s_hit.sy;
        int k = -1;
        for (int i = 0; i < s_md.nb && i < 2; i++)
            if (x >= (float)s_md.bx0[i] && x < (float)s_md.bx1[i] && y >= (float)s_md.by0 && y < (float)s_md.by1) k = i;
        if (k >= 0 && yesno) s_md.yes = (k == 0);
        if (down && k >= 0 && e->button.button == SDL_BUTTON_LEFT) b = yesno ? (k == 0 ? RSX_MSG_YES : RSX_MSG_NO) : RSX_MSG_OK;
        break; }
    default: used = 0; break;
    }
    const int id = s_md.id;
    if (b > 0) {   /* the panel goes; cellMsgDialog collects the answer on the title's next sysutil poll */
        s_md.answer = b; s_md.shown = 0; s_md.ask = 0;
        md_flags();
    }
    UNLOCK();
    if (b > 0) fprintf(stderr, "[msg dialog] %d answered %s%c", id,
                       b == RSX_MSG_ESCAPE ? "ESCAPE" : b == RSX_MSG_NO ? "No" : yesno ? "Yes" : "OK", 10);
    return used;
}

int rsx_host_ui_event(const SDL_Event* e)
{
    if (s_mcap && (sv_up() || s_open || SDL_AtomicGet(&s_md_ask))) mouse_capture(0);
    if (e->type == SDL_CONTROLLERBUTTONDOWN && pad_repeat_press(e)) return 0;
    /* The save screen owns the input while it is up (F11 still works). */
    if (sv_up()) {
        if (e->type == SDL_KEYDOWN && !e->key.repeat &&
            (e->key.keysym.sym == SDLK_F11 || (e->key.keysym.sym == SDLK_RETURN && (e->key.keysym.mod & KMOD_ALT)))) {
            toggle_fullscreen(); return 0;
        }
        if (e->type != SDL_WINDOWEVENT) return sv_event(e);
    }
    /* Photo mode, while open, has every control (rsx_photo.c); F2 opens it. */
    if (!s_open && rsx_photo_event(e)) return 0;
    /* A message dialog waiting for an answer takes the keys it answers with
     * (the Settings menu, when open, has them first). */
    if (!s_open && md_event(e)) return 0;
    /* Unsaved changes made outside the menu (a dragged window size). */
    if (!s_open && s_dirty_ms && now_ms() - s_dirty_ms > 1000) { settings_save(); s_dirty_ms = 0; }

    switch (e->type) {
    case SDL_KEYDOWN: {
        const SDL_Keycode k = e->key.keysym.sym;
        if (k == SDLK_F11 || (k == SDLK_RETURN && (e->key.keysym.mod & KMOD_ALT))) {
            if (!e->key.repeat) toggle_fullscreen();
            return 0;
        }
        /* Esc is the game's START (its pause menu) while the keyboard plays; F1 is this menu. */
        if (k == SDLK_F1 || (k == SDLK_ESCAPE && !s_open && !g_racacit_kbm_on)) {
            if (!e->key.repeat) { s_menu_src = k == SDLK_F1 ? "F1" : "Esc"; open_menu(!s_open); }
            return 0; }
        if (!s_open) return 0;
        if (tr_shown()) {
            switch (k) {
            case SDLK_UP: case SDLK_w: tr_move(-1); return 0;
            case SDLK_DOWN: case SDLK_s: tr_move(+1); return 0;
            case SDLK_HOME: tr_move(-1000); return 0;
            case SDLK_END: tr_move(+1000); return 0;
            case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: case SDLK_h:
                if (!e->key.repeat) tr_toggle_hidden();
                return 0;
            default: break;
            }
        }
        switch (k) {
        case SDLK_ESCAPE: case SDLK_BACKSPACE: open_menu(0); break;
        case SDLK_TAB: set_page(s_page + ((e->key.keysym.mod & KMOD_SHIFT) ? -1 : 1)); break;
        case SDLK_q: case SDLK_PAGEUP: set_page(s_page - 1); break;
        case SDLK_e: case SDLK_PAGEDOWN: set_page(s_page + 1); break;
        case SDLK_UP:   case SDLK_w: move_sel(-1); break;
        case SDLK_DOWN: case SDLK_s: move_sel(+1); break;
        case SDLK_LEFT: case SDLK_a: if (k_rows[s_sel].kind == K_OPT) adjust(k_rows[s_sel].id, -1); break;
        case SDLK_RIGHT: case SDLK_d: if (k_rows[s_sel].kind == K_OPT) adjust(k_rows[s_sel].id, +1); break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: if (!e->key.repeat) return activate(+1);
        default: break;
        }
        return 0; }
    case SDL_CONTROLLERBUTTONDOWN: {
        const int b = e->cbutton.button;
        /* One press, one toggle: a second down event within 0.4 s is the same
         * press. The owner's DualSense (v81 log) sent two touchpad downs per
         * click, so the menu opened and closed at once. */
        if (b == SDL_CONTROLLER_BUTTON_GUIDE || b == SDL_CONTROLLER_BUTTON_TOUCHPAD) {
            static Uint64 s_toggle_ms;
            const Uint64 t = SDL_GetTicks64();
            if (s_toggle_ms && t - s_toggle_ms < 400) return 0;
            s_toggle_ms = t;
            s_menu_src = b == SDL_CONTROLLER_BUTTON_GUIDE ? "PS / Guide button" : "touchpad";
            open_menu(!s_open); return 0; }
        if (b == SDL_CONTROLLER_BUTTON_LEFTSTICK || b == SDL_CONTROLLER_BUTTON_RIGHTSTICK) {
            SDL_GameController* gc = SDL_GameControllerFromInstanceID(e->cbutton.which);
            const int other = b == SDL_CONTROLLER_BUTTON_LEFTSTICK ? SDL_CONTROLLER_BUTTON_RIGHTSTICK
                                                                   : SDL_CONTROLLER_BUTTON_LEFTSTICK;
            if (gc && SDL_GameControllerGetButton(gc, (SDL_GameControllerButton)other)) { s_menu_src = "L3+R3"; open_menu(!s_open); return 0; }
        }
        if (!s_open) return 0;
        if (tr_shown()) {
            switch (b) {
            case SDL_CONTROLLER_BUTTON_DPAD_UP:   tr_move(-1); return 0;
            case SDL_CONTROLLER_BUTTON_DPAD_DOWN: tr_move(+1); return 0;
            case SDL_CONTROLLER_BUTTON_A: case SDL_CONTROLLER_BUTTON_Y: tr_toggle_hidden(); return 0;
            default: break;
            }
        }
        switch (b) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP:    move_sel(-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  move_sel(+1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  if (k_rows[s_sel].kind == K_OPT) adjust(k_rows[s_sel].id, -1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: if (k_rows[s_sel].kind == K_OPT) adjust(k_rows[s_sel].id, +1); break;
        case SDL_CONTROLLER_BUTTON_A: return activate(+1);
        case SDL_CONTROLLER_BUTTON_B: case SDL_CONTROLLER_BUTTON_START: open_menu(0); break;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  set_page(s_page - 1); break;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: set_page(s_page + 1); break;
        default: break;
        }
        return 0; }
    case SDL_CONTROLLERAXISMOTION: {
        /* The left stick steps like the d-pad, once per push. */
        static int held[2];
        if (e->caxis.axis != SDL_CONTROLLER_AXIS_LEFTX && e->caxis.axis != SDL_CONTROLLER_AXIS_LEFTY) return 0;
        const int a = e->caxis.axis == SDL_CONTROLLER_AXIS_LEFTY;
        const int v = e->caxis.value, dir = v > 20000 ? 1 : v < -20000 ? -1 : 0;
        if (abs(v) < 12000) held[a] = 0;
        if (!s_open || !dir || held[a]) return 0;
        held[a] = 1;
        if (tr_shown()) { if (a) tr_move(dir); return 0; }
        if (a) move_sel(dir);
        else if (k_rows[s_sel].kind == K_OPT) adjust(k_rows[s_sel].id, dir);
        return 0; }
    case SDL_MOUSEMOTION: {
        /* SDL mirrors touches as mouse motion: the touch controls already turn
         * the camera from them, so a captured mouse takes only a real mouse. */
        if (s_mcap) { if (e->motion.which != SDL_TOUCH_MOUSEID) { LOCK(); s_mdx += e->motion.xrel; s_mdy += e->motion.yrel; UNLOCK(); } return 0; }
        if (!s_open) return 0;
        const int r = mouse_row(e->motion.x, e->motion.y);
        rsx_host_options o; rsx_host_ui_options(&o);
        if (r >= 0 && r < N_ROWS && row_enabled(r, &o) && r != s_sel) { s_sel = r; s_quit_armed = 0; }
        return 0; }
    case SDL_MOUSEBUTTONUP:
        if (e->button.button >= 1 && e->button.button <= 5) { LOCK(); s_mbtn &= ~(1u << (e->button.button - 1)); UNLOCK(); }
        return 0;
    case SDL_MOUSEBUTTONDOWN: {
        if (!s_open) {
            /* A click in the game window captures the mouse for the camera (the
             * click itself does nothing else); Alt+Tab, F1 or the save screen
             * let it go. */
            if (e->button.which == SDL_TOUCH_MOUSEID || e->button.button < 1 || e->button.button > 5) return 0;
            if (!s_mcap) { if (g_racacit_kbm_on) mouse_capture(1); return 0; }
            LOCK(); s_mbtn |= 1u << (e->button.button - 1); s_mbtn_tap |= 1u << (e->button.button - 1); UNLOCK();
            return 0;
        }
        {   /* a page tab */
            LOCK();
            const float x = (float)e->button.x * s_hit.sx, y = (float)e->button.y * s_hit.sy;
            int t = -1;
            if (y >= (float)s_hit.ty0 && y < (float)s_hit.ty1)
                for (int k = 0; k < N_PAGES; k++) if (x >= (float)s_hit.tx0[k] && x < (float)s_hit.tx1[k]) t = k;
            UNLOCK();
            if (t >= 0) { set_page(t); return 0; }
        }
        const int r = mouse_row(e->button.x, e->button.y);
        rsx_host_options o; rsx_host_ui_options(&o);
        if (r < 0 || r >= N_ROWS || !row_enabled(r, &o)) return 0;
        s_sel = r;
        return activate(e->button.button == SDL_BUTTON_RIGHT ? -1 : +1); }
    case SDL_MOUSEWHEEL:
        if (s_mcap) { LOCK(); s_mwheel += e->wheel.y; UNLOCK(); return 0; }
        if (s_open && tr_shown()) { if (e->wheel.y) tr_move(e->wheel.y > 0 ? -3 : 3); return 0; }
        if (s_open && k_rows[s_sel].kind == K_OPT && e->wheel.y) adjust(k_rows[s_sel].id, e->wheel.y > 0 ? 1 : -1);
        return 0;
    case SDL_WINDOWEVENT:
        if (e->window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            s_mcap_resume = 0;
            mouse_capture(0);
        }
        if (e->window.event == SDL_WINDOWEVENT_SIZE_CHANGED && s_win &&
            !(SDL_GetWindowFlags(s_win) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_MAXIMIZED))) {
            /* A window dragged to a new size keeps it next time. */
            int w = e->window.data1, h = e->window.data2;
            LOCK();
            if (s_opt.display_mode == RSX_UI_DISPLAY_WINDOWED && (s_opt.win_w != w || s_opt.win_h != h)) {
                s_opt.win_w = w; s_opt.win_h = h; s_opt.gen++;
                s_dirty_ms = now_ms();
            }
            UNLOCK();
        }
        return 0;
    default:
        return 0;
    }
}

/* ---------------------------------------------------------------------------
 * Display refresh rate
 *
 * The game makes 60 frames a second and frame pacing (rsx_be_proxy.c) spaces
 * them 16.7 ms apart. A 60, 120 or 240 Hz display shows each for the same
 * number of refreshes; a 144 or 165 Hz one cannot (2, 3, 2, 2, 3 ... at 144):
 * a judder at a steady 60 fps that players call stutter, unless G-Sync or
 * FreeSync runs the display at the game's rate. The log names the rate
 * (players with fast PCs reported stutter, and the log could not say whether
 * the display was part of it); the first time the game runs on a rate 60 does
 * not divide, a notice says so once. RACACIT_REFRESH_HINT_HZ keeps the rate
 * it was shown for; -1 never shows it.
 * -------------------------------------------------------------------------*/
static void display_check(void)
{
    if (!s_win) return;
    const int di = SDL_GetWindowDisplayIndex(s_win);
    SDL_DisplayMode dm;
    if (di < 0 || SDL_GetCurrentDisplayMode(di, &dm) != 0) return;
    { const char* t = getenv("RACACIT_DISPLAY_HZ_TEST");   /* test: act as if the display ran at this rate */
      if (t && atoi(t) > 0) dm.refresh_rate = atoi(t); }
    if (di == s_disp_idx && dm.refresh_rate == s_disp_hz && dm.w == s_disp_w && dm.h == s_disp_h) return;
    s_disp_idx = di; s_disp_hz = dm.refresh_rate; s_disp_w = dm.w; s_disp_h = dm.h;
    rsx_host_options o; rsx_host_ui_options(&o);
    const int hz = dm.refresh_rate, r = hz > 0 ? hz % 60 : 0;
    const int even = hz <= 61 ? 1 : (r <= 1 || r >= 59);   /* 59.94 Hz modes come as 59 or 119 */
    /* One fputs: the first present comes while boot threads print, and an
     * fprintf to the unbuffered log went out in pieces, mixed into their lines. */
    char line[320];
    snprintf(line, sizeof line, "[display] display %d: %dx%d at %d Hz, %s, VSync %s%s%c", di, dm.w, dm.h, hz,
             o.display_mode == RSX_UI_DISPLAY_EXCLUSIVE ? "fullscreen" : o.display_mode == RSX_UI_DISPLAY_BORDERLESS ? "borderless" : "windowed",
             o.vsync == RSX_UI_VSYNC_FIFO ? "on" : o.vsync == RSX_UI_VSYNC_IMMEDIATE ? "off (tearing)" : "off (no tearing)",
             even ? "" : "; 60 fps does not divide this rate: motion judders unless G-Sync/FreeSync is on", 10);
    fputs(line, stderr);
    if (even || s_hint_hz < 0 || s_hint_hz == hz) return;
    LOCK();
    snprintf(s_note.head, sizeof s_note.head, "Display at %d Hz", hz);
    snprintf(s_note.l1, sizeof s_note.l1, "60 fps can't be shown evenly at %d Hz: without G-Sync/FreeSync, motion judders.", hz);
#if defined(_WIN32)
    const char* where = "in Windows display settings";
#elif defined(__APPLE__)
    const char* where = "in System Settings > Displays";
#else
    const char* where = "in the system display settings";
#endif
    snprintf(s_note.l2, sizeof s_note.l2, "Turn on G-Sync/FreeSync, or set the display to 60, 120 or 240 Hz %s.", where);
    s_note.t0 = 0; s_note.on = 1;
    s_hint_hz = hz;
    UNLOCK();
    settings_save();   /* once per rate, not every start */
}

/* ---------------------------------------------------------------------------
 * FPS counter
 *
 * Every present's interval goes into two rings: the last 128 for the bar
 * graphs, and about the last 30 s for the lows. Twice a second, over the last
 * 10 s of frames: average FPS, and the 1% and 0.1% lows, each the frame rate
 * over the slowest 1% (0.1%) of frames, as the headless benchmark computes
 * them (rust/frame_metrics.rs). Those three go into a history of the last
 * 60 s for the lows graph. The sort runs on a copy at that half-second tick,
 * never per frame.
 * -------------------------------------------------------------------------*/
static int cmp_desc(const void* a, const void* b)
{
    const float x = *(const float*)a, y = *(const float*)b;
    return x < y ? 1 : x > y ? -1 : 0;
}
static double tail_fps(const float* sorted, unsigned k)
{
    double s = 0.0;
    for (unsigned i = 0; i < k; i++) s += sorted[i];
    return s > 0.0 ? k * 1000.0 / s : 0.0;
}
void rsx_host_ui_on_present(void)
{
    {   static unsigned long long s_disp_next;   /* the display: at the first present, then every 2 s */
        const unsigned long long m = now_ms();
        if (m >= s_disp_next) { s_disp_next = m + 2000; display_check(); } }
    const unsigned long long t = SDL_GetPerformanceCounter();
    static double freq;
    if (!freq) freq = (double)SDL_GetPerformanceFrequency();
    if (s_last_present) {
        const double d = (double)(t - s_last_present) * 1000.0 / freq;
        s_ft[s_ft_n % N_OF(s_ft)] = d;
        s_ft_n++;
        s_ftl[s_ftl_n % N_OF(s_ftl)] = (float)d;
        s_ftl_n++;
    }
    s_last_present = t;
    const unsigned long long ms = now_ms();
    if (ms < s_fps_next) return;
    s_fps_next = ms + 500;
    /* Over the last 10 s of frames: average and the lows. */
    static float sorted[N_OF(s_ftl)];
    double sum = 0.0; unsigned n = 0;
    for (unsigned i = 0; i < N_OF(s_ftl) && i < s_ftl_n && sum < 10000.0; i++) {
        const float d = s_ftl[(s_ftl_n - 1 - i) % N_OF(s_ftl)];
        sorted[n++] = d; sum += d;
    }
    char b[64];
    float avg = 0.f, low1 = 0.f, low01 = 0.f;
    if (n && sum > 0.0) {
        qsort(sorted, n, sizeof sorted[0], cmp_desc);
        avg = (float)(n * 1000.0 / sum);
        low1 = (float)tail_fps(sorted, (n + 99) / 100);
        low01 = (float)tail_fps(sorted, (n + 999) / 1000);
        snprintf(b, sizeof b, "%.0f FPS  %.1f ms  1%% low %.0f  0.1%% low %.0f", avg, sum / n, low1, low01);
    } else snprintf(b, sizeof b, "-- FPS");
    LOCK();
    memcpy(s_fps_text, b, sizeof b);
    const unsigned h = s_lows_n % N_OF(s_lows);
    s_lows[h][0] = avg; s_lows[h][1] = low1; s_lows[h][2] = low01;
    s_lows_n++;
    UNLOCK();
    /* The pacing hint reads the same 10 s window: the slowest frame is sorted[0]. */
    const double worst = n ? sorted[0] : 0.0;
    /* Uneven (a frame twice the average and past 25 ms) or low (under 45
     * fps) for about 10 s more than it was even, past the first 90 s of boot
     * and loading, with pacing off: show the hint, unless another notice or
     * the menu is up. */
    if (!s_first_present_ms) s_first_present_ms = ms;
    if (!s_pace_hinted && !s_open && !s_note.on && g_racacit_present_pace == 0 && n >= 15 && sum > 0.0
        && ms - s_first_present_ms > 90000) {
        const double avg_ms = sum / n, fps = n * 1000.0 / sum;
        const int bad = (worst > avg_ms * 2.0 && worst > 25.0) || fps < 45.0;
        s_pace_score = bad ? s_pace_score + 1 : (s_pace_score > 0 ? s_pace_score - 1 : 0);
        if (s_pace_score >= 20) {
            s_pace_hinted = 1;
            fprintf(stderr, "[settings] frame rate uneven with pacing off (%.0f fps, worst %.0f ms): showing the frame pacing hint%c", fps, worst, 10);
            LOCK();
            snprintf(s_note.head, sizeof s_note.head, "Frame rate uneven?");
#ifdef __ANDROID__
            snprintf(s_note.l1, sizeof s_note.l1, "Frame pacing in the RACiT menu (hold Select) can even it out.");
#else
            snprintf(s_note.l1, sizeof s_note.l1, "Frame pacing in the RACiT menu (F1, or %s on a controller) can even it out.", ui_btn(UB_STICKS));
#endif
            snprintf(s_note.l2, sizeof s_note.l2, "It can lower the frame rate when the GPU is busy.");
            s_note.t0 = 0; s_note.on = 1;
            UNLOCK();
        }
    }
}

/* ---------------------------------------------------------------------------
 * Font
 *
 * Windows: Segoe UI rasterised by GDI at exactly the size drawn, grey
 * anti-aliasing, into an R8 atlas. Elsewhere (and if GDI fails): a built-in
 * 5x7 pixel font, scaled up by whole pixels.
 * -------------------------------------------------------------------------*/
static const unsigned char k_font5x7[95][7] = {
    {0,0,0,0,0,0,0},{4,4,4,4,4,0,4},{10,10,10,0,0,0,0},{10,10,31,10,31,10,10},
    {4,15,20,14,5,30,4},{24,25,2,4,8,19,3},{12,18,20,8,21,18,13},{12,4,8,0,0,0,0},
    {2,4,8,8,8,4,2},{8,4,2,2,2,4,8},{0,4,21,14,21,4,0},{0,4,4,31,4,4,0},
    {0,0,0,0,12,4,8},{0,0,0,31,0,0,0},{0,0,0,0,0,12,12},{0,1,2,4,8,16,0},
    {14,17,19,21,25,17,14},{4,12,4,4,4,4,14},{14,17,1,2,4,8,31},{31,2,4,2,1,17,14},
    {2,6,10,18,31,2,2},{31,16,30,1,1,17,14},{6,8,16,30,17,17,14},{31,1,2,4,8,8,8},
    {14,17,17,14,17,17,14},{14,17,17,15,1,2,12},{0,12,12,0,12,12,0},{0,12,12,0,12,4,8},
    {2,4,8,16,8,4,2},{0,0,31,0,31,0,0},{8,4,2,1,2,4,8},{14,17,1,2,4,0,4},
    {14,17,1,13,21,21,14},{14,17,17,17,31,17,17},{30,17,17,30,17,17,30},{14,17,16,16,16,17,14},
    {28,18,17,17,17,18,28},{31,16,16,30,16,16,31},{31,16,16,30,16,16,16},{14,17,16,23,17,17,15},
    {17,17,17,31,17,17,17},{14,4,4,4,4,4,14},{7,2,2,2,2,18,12},{17,18,20,24,20,18,17},
    {16,16,16,16,16,16,31},{17,27,21,21,17,17,17},{17,17,25,21,19,17,17},{14,17,17,17,17,17,14},
    {30,17,17,30,16,16,16},{14,17,17,17,21,18,13},{30,17,17,30,20,18,17},{15,16,16,14,1,1,30},
    {31,4,4,4,4,4,4},{17,17,17,17,17,17,14},{17,17,17,17,17,10,4},{17,17,17,21,21,21,10},
    {17,17,10,4,10,17,17},{17,17,17,10,4,4,4},{31,1,2,4,8,16,31},{14,8,8,8,8,8,14},
    {0,16,8,4,2,1,0},{14,2,2,2,2,2,14},{4,10,17,0,0,0,0},{0,0,0,0,0,0,31},
    {8,4,2,0,0,0,0},{0,0,14,1,15,17,15},{16,16,22,25,17,17,30},{0,0,14,16,16,17,14},
    {1,1,13,19,17,17,15},{0,0,14,17,31,16,14},{6,9,8,28,8,8,8},{0,15,17,17,15,1,14},
    {16,16,22,25,17,17,17},{4,0,12,4,4,4,14},{2,0,6,2,2,18,12},{16,16,18,20,24,20,18},
    {12,4,4,4,4,4,14},{0,0,26,21,21,17,17},{0,0,22,25,17,17,17},{0,0,14,17,17,17,14},
    {0,0,30,17,30,16,16},{0,0,13,19,15,1,1},{0,0,22,25,16,16,16},{0,0,14,16,14,1,30},
    {8,8,28,8,8,9,6},{0,0,17,17,17,19,13},{0,0,17,17,17,10,4},{0,0,17,17,21,21,10},
    {0,0,17,10,4,10,17},{0,0,17,17,15,1,14},{0,0,31,2,4,8,31},{2,4,4,8,4,4,2},
    {4,4,4,4,4,4,4},{8,4,4,2,4,4,8},{0,0,8,21,2,0,0},
};

static int font_alloc(rsx_ui_font* f, int aw, int ah)
{
    unsigned char* p = (unsigned char*)calloc((size_t)aw * (size_t)ah, 1);
    if (!p) return -1;
    free(f->pixels);
    f->pixels = p; f->atlas_w = aw; f->atlas_h = ah;
    return 0;
}

/* Glyph 127: a solid 4x4 block in the atlas' top-left corner, its centre the
 * UV every rectangle samples. */
static void font_block(rsx_ui_font* f)
{
    for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) f->pixels[y * f->atlas_w + x] = 255;
    f->g[95] = (rsx_ui_glyph){ 0, 0, 4, 4, 0, 0 };
}

static int font_build_pixel(rsx_ui_font* f, int px)
{
    int s = px / 9; if (s < 1) s = 1;              /* 7 rows + spacing in px */
    const int cw = 6 * s, ch = 9 * s, per_row = 16;
    if (font_alloc(f, 8 + per_row * cw, 4 + 6 * ch + 8)) return -1;
    font_block(f);
    for (int c = 0; c < 95; c++) {
        const int gx = 8 + (c % per_row) * cw, gy = 4 + (c / per_row) * ch;
        for (int r = 0; r < 7; r++)
            for (int b = 0; b < 5; b++)
                if (k_font5x7[c][r] & (16 >> b))
                    for (int yy = 0; yy < s; yy++)
                        memset(&f->pixels[(gy + s + r * s + yy) * f->atlas_w + gx + b * s], 255, (size_t)s);
        f->g[c] = (rsx_ui_glyph){ (short)gx, (short)gy, (short)cw, (short)ch, 0, (short)cw };
    }
    f->line_h = ch; f->ascent = 8 * s;
    return 0;
}

#ifdef __ANDROID__
/* Android: the glyphs drawn by the platform's own text engine (Roboto Medium,
 * through JNI: game/android_companion.cpp, HostFont.java), laid out as the GDI
 * ones are. The 5x7 fallback read as wide block capitals -- the save screen
 * looked stretched out. */
extern int racacit_android_font(int px, int* aw, int* ah, int* line_h, int* ascent,
                                short glyph[95][6], unsigned char** pixels);
static int font_build_android(rsx_ui_font* f, int px)
{
    int aw = 0, ah = 0, lh = 0, asc = 0; short g[95][6]; unsigned char* pix = NULL;
    if (racacit_android_font(px, &aw, &ah, &lh, &asc, g, &pix) != 0 || !pix) return -1;
    if (font_alloc(f, aw, ah)) { free(pix); return -1; }
    memcpy(f->pixels, pix, (size_t)aw * (size_t)ah);
    free(pix);
    for (int c = 0; c < 95; c++) f->g[c] = (rsx_ui_glyph){ g[c][0], g[c][1], g[c][2], g[c][3], g[c][4], g[c][5] };
    font_block(f);
    f->line_h = lh; f->ascent = asc;
    return 0;
}
#endif

#ifdef _WIN32
static int font_build_gdi(rsx_ui_font* f, int px)
{
    int ok = -1;
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return -1;
    HFONT font = CreateFontW(-px, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                             VARIABLE_PITCH | FF_SWISS, L"Segoe UI");
    HBITMAP bmp = NULL;
    if (font) {
        HGDIOBJ oldf = SelectObject(dc, font);
        TEXTMETRICW tm; GetTextMetricsW(dc, &tm);
        const int lh = tm.tmHeight, pad = px / 6 + 2;
        ABC abc[95];
        if (!GetCharABCWidthsW(dc, 32, 126, abc)) {
            for (int c = 0; c < 95; c++) { SIZE sz; WCHAR ch = (WCHAR)(32 + c);
                GetTextExtentPoint32W(dc, &ch, 1, &sz); abc[c].abcA = 0; abc[c].abcB = (UINT)sz.cx; abc[c].abcC = 0; }
        }
        /* Pack the cells into rows of a 1024-wide atlas. */
        const int aw = 1024;
        int x = 8, y = 0, rows_h = lh + 2;
        int gx[95], gy[95], gw[95];
        for (int c = 0; c < 95; c++) {
            const int w = (int)abc[c].abcB + 2 * pad;
            if (x + w > aw) { x = 8; y += rows_h; }
            gx[c] = x; gy[c] = y; gw[c] = w; x += w;
        }
        const int ah = y + rows_h + 4;
        BITMAPINFO bi; memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = aw; bi.bmiHeader.biHeight = -ah;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        void* bits = NULL;
        bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (bmp && bits && font_alloc(f, aw, ah) == 0) {
            HGDIOBJ oldb = SelectObject(dc, bmp);
            memset(bits, 0, (size_t)aw * ah * 4);
            SetTextColor(dc, RGB(255, 255, 255));
            SetBkMode(dc, TRANSPARENT);
            for (int c = 0; c < 95; c++) {
                WCHAR ch = (WCHAR)(32 + c);
                TextOutW(dc, gx[c] + pad - abc[c].abcA, gy[c] + 1, &ch, 1);
                f->g[c] = (rsx_ui_glyph){ (short)gx[c], (short)gy[c], (short)gw[c], (short)(lh + 2),
                                          (short)(abc[c].abcA - pad),
                                          (short)(abc[c].abcA + (int)abc[c].abcB + abc[c].abcC) };
            }
            GdiFlush();
            const unsigned char* s = (const unsigned char*)bits;
            for (int i = 0; i < aw * ah; i++) f->pixels[i] = s[i * 4 + 1];   /* green: grey AA */
            font_block(f);
            f->line_h = lh + 2; f->ascent = tm.tmAscent + 1;
            SelectObject(dc, oldb);
            ok = 0;
        }
        SelectObject(dc, oldf);
        DeleteObject(font);
    }
    if (bmp) DeleteObject(bmp);
    DeleteDC(dc);
    return ok;
}
#endif

#if !defined(_WIN32) && !defined(__ANDROID__)
/* macOS and Linux: a real font in place of the 5x7 pixels, laid out in the
 * atlas the way the GDI glyphs are (cells in rows of a 1024-wide R8 atlas,
 * drawn `pad` in from the cell's left, baseline at the cell's top + 1 + ascent).
 * It is built once per text size; drawing it costs what the pixel font did.
 *
 * Any font file: RACACIT_UI_FONT=<.ttf/.otf/.ttc>, rasterized with
 * stb_truetype (libs/font). Linux without it: the desktop's sans-serif from
 * fontconfig (loaded at run time, so the build needs nothing new), else the
 * usual DejaVu and Noto paths. macOS without it: the system UI font, semibold,
 * through Core Text. If none works the pixel font is still there. */
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "../font/stb_truetype.h"

static unsigned char* font_read_file(const char* path)
{
    FILE* fp = fopen(path, "rb");
    if (!fp) return NULL;
    unsigned char* data = NULL;
    if (fseek(fp, 0, SEEK_END) == 0) {
        const long n = ftell(fp);
        if (n > 0 && n < (64L << 20) && fseek(fp, 0, SEEK_SET) == 0 && (data = (unsigned char*)malloc((size_t)n)))
            if (fread(data, 1, (size_t)n, fp) != (size_t)n) { free(data); data = NULL; }
    }
    fclose(fp);
    return data;
}

static int font_build_stb(rsx_ui_font* f, int px, const char* path)
{
    /* Kept for the process: the text size changes with the window. */
    static unsigned char* s_data; static char s_path[512]; static stbtt_fontinfo s_info;
    if (!s_data || strcmp(s_path, path) != 0) {
        unsigned char* d = font_read_file(path);
        if (!d) return -1;
        stbtt_fontinfo info;
        const int off = stbtt_GetFontOffsetForIndex(d, 0);
        if (off < 0 || !stbtt_InitFont(&info, d, off)) { free(d); return -1; }
        free(s_data); s_data = d; s_info = info;
        snprintf(s_path, sizeof s_path, "%s", path);
    }
    const float scale = stbtt_ScaleForMappingEmToPixels(&s_info, (float)px);
    int va, vd, vg; stbtt_GetFontVMetrics(&s_info, &va, &vd, &vg);
    const int asc = (int)ceilf((float)va * scale), lh = asc + (int)ceilf((float)-vd * scale);
    const int pad = px / 6 + 2, aw = 1024, rows_h = lh + 2;
    int gx[95], gy[95], gw[95], bx0[95], by0[95], bw[95], bh[95], adv[95];
    int x = 8, y = 0;
    for (int c = 0; c < 95; c++) {
        int a, lsb, x0, y0, x1, y1;
        stbtt_GetCodepointHMetrics(&s_info, 32 + c, &a, &lsb);
        stbtt_GetCodepointBitmapBox(&s_info, 32 + c, scale, scale, &x0, &y0, &x1, &y1);
        bx0[c] = x0; by0[c] = y0; bw[c] = x1 - x0; bh[c] = y1 - y0;
        adv[c] = (int)lroundf((float)a * scale);
        const int w = (bw[c] > 0 ? bw[c] : 0) + 2 * pad;
        if (x + w > aw) { x = 8; y += rows_h; }
        gx[c] = x; gy[c] = y; gw[c] = w; x += w;
    }
    const int ah = y + rows_h + 4;
    if (font_alloc(f, aw, ah)) return -1;
    for (int c = 0; c < 95; c++) {
        int top = gy[c] + 1 + asc + by0[c], h = bh[c], skip = 0;
        if (top < gy[c]) { skip = gy[c] - top; top = gy[c]; h -= skip; }
        if (top + h > gy[c] + rows_h) h = gy[c] + rows_h - top;
        if (bw[c] > 0 && h > 0 && !skip)
            stbtt_MakeCodepointBitmap(&s_info, f->pixels + (size_t)top * aw + gx[c] + pad, bw[c], h, aw, scale, scale, 32 + c);
        f->g[c] = (rsx_ui_glyph){ (short)gx[c], (short)gy[c], (short)gw[c], (short)rows_h,
                                  (short)(bx0[c] - pad), (short)adv[c] };
    }
    font_block(f);
    f->line_h = rows_h; f->ascent = asc + 1;
    return 0;
}
#endif

#if defined(__linux__) && !defined(__ANDROID__)
#include <dlfcn.h>
/* The file fontconfig matches for sans-serif at medium weight, or NULL. */
static const char* font_file_fontconfig(void)
{
    static char path[512]; static int done;
    if (done) return path[0] ? path : NULL;
    done = 1;
    void* lib = dlopen("libfontconfig.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return NULL;
    void* (*init)(void) = (void* (*)(void))dlsym(lib, "FcInitLoadConfigAndFonts");
    void* (*parse)(const unsigned char*) = (void* (*)(const unsigned char*))dlsym(lib, "FcNameParse");
    int (*subst)(void*, void*, int) = (int (*)(void*, void*, int))dlsym(lib, "FcConfigSubstitute");
    void (*dflt)(void*) = (void (*)(void*))dlsym(lib, "FcDefaultSubstitute");
    void* (*match)(void*, void*, int*) = (void* (*)(void*, void*, int*))dlsym(lib, "FcFontMatch");
    int (*gets)(void*, const char*, int, unsigned char**) = (int (*)(void*, const char*, int, unsigned char**))dlsym(lib, "FcPatternGetString");
    void (*destroy)(void*) = (void (*)(void*))dlsym(lib, "FcPatternDestroy");
    if (!init || !parse || !subst || !dflt || !match || !gets || !destroy) return NULL;
    void* cfg = init();
    void* pat = cfg ? parse((const unsigned char*)"sans-serif:weight=100") : NULL;   /* FC_WEIGHT_MEDIUM */
    if (!pat) return NULL;
    subst(cfg, pat, 0 /* FcMatchPattern */); dflt(pat);
    int res = 0; void* m = match(cfg, pat, &res);
    unsigned char* file = NULL;
    if (m && gets(m, "file", 0, &file) == 0 /* FcResultMatch */ && file) snprintf(path, sizeof path, "%s", (const char*)file);
    if (m) destroy(m);
    destroy(pat);
    return path[0] ? path : NULL;
}

static int font_build_linux(rsx_ui_font* f, int px)
{
    const char* fc = font_file_fontconfig();
    if (fc && font_build_stb(f, px, fc) == 0) return 0;
    static const char* const k_paths[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/noto/NotoSans-Medium.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Medium.ttf",
        "/usr/share/fonts/google-noto/NotoSans-Medium.ttf", "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf" };
    for (int i = 0; i < N_OF(k_paths); i++)
        if (font_build_stb(f, px, k_paths[i]) == 0) return 0;
    return -1;
}
#endif

#ifdef __APPLE__
#include <CoreText/CoreText.h>
static int font_build_coretext(rsx_ui_font* f, int px)
{
    CTFontRef base = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, (CGFloat)px, NULL);
    if (!base) return -1;
    /* Semibold, as Segoe UI is on Windows. */
    CGFloat weight = 0.3;   /* NSFontWeightSemibold */
    CFNumberRef wnum = CFNumberCreate(NULL, kCFNumberCGFloatType, &weight);
    const void* tk[] = { kCTFontWeightTrait }; const void* tv[] = { wnum };
    CFDictionaryRef traits = CFDictionaryCreate(NULL, tk, tv, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const void* ak[] = { kCTFontTraitsAttribute }; const void* av[] = { traits };
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, ak, av, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CTFontDescriptorRef desc = CTFontDescriptorCreateWithAttributes(attrs);
    CTFontRef font = CTFontCreateCopyWithAttributes(base, (CGFloat)px, NULL, desc);
    CFRelease(desc); CFRelease(attrs); CFRelease(traits); CFRelease(wnum); CFRelease(base);
    if (!font) return -1;
    UniChar chars[95]; CGGlyph glyphs[95]; CGSize advs[95]; CGRect box[95];
    for (int c = 0; c < 95; c++) chars[c] = (UniChar)(32 + c);
    CTFontGetGlyphsForCharacters(font, chars, glyphs, 95);
    CTFontGetAdvancesForGlyphs(font, kCTFontOrientationHorizontal, glyphs, advs, 95);
    CTFontGetBoundingRectsForGlyphs(font, kCTFontOrientationHorizontal, glyphs, box, 95);
    const int asc = (int)ceil(CTFontGetAscent(font)), lh = asc + (int)ceil(CTFontGetDescent(font));
    const int pad = px / 6 + 2, aw = 1024, rows_h = lh + 2;
    int gx[95], gy[95], gw[95], left[95];
    int x = 8, y = 0;
    for (int c = 0; c < 95; c++) {
        left[c] = (int)floor(box[c].origin.x);
        const int w = (int)ceil(box[c].origin.x + box[c].size.width) - left[c] + 2 * pad;
        if (x + w > aw) { x = 8; y += rows_h; }
        gx[c] = x; gy[c] = y; gw[c] = w; x += w;
    }
    const int ah = y + rows_h + 4;
    int ok = -1;
    if (font_alloc(f, aw, ah) == 0) {
        CGColorSpaceRef gray = CGColorSpaceCreateDeviceGray();
        /* Row 0 of the bitmap is the top of the image; Core Graphics' y runs up from the bottom. */
        CGContextRef cx = CGBitmapContextCreate(f->pixels, (size_t)aw, (size_t)ah, 8, (size_t)aw, gray, kCGImageAlphaNone);
        CGColorSpaceRelease(gray);
        if (cx) {
            CGContextSetGrayFillColor(cx, 1.0, 1.0);
            CGContextSetShouldAntialias(cx, true);
            CGContextSetShouldSmoothFonts(cx, false);
            for (int c = 0; c < 95; c++) {
                const CGPoint at = CGPointMake((CGFloat)(gx[c] + pad - left[c]), (CGFloat)(ah - (gy[c] + 1 + asc)));
                CTFontDrawGlyphs(font, &glyphs[c], &at, 1, cx);
                f->g[c] = (rsx_ui_glyph){ (short)gx[c], (short)gy[c], (short)gw[c], (short)rows_h,
                                          (short)(left[c] - pad), (short)lround(advs[c].width) };
            }
            CGContextFlush(cx);
            CGContextRelease(cx);
            font_block(f);
            f->line_h = rows_h; f->ascent = asc + 1;
            ok = 0;
        }
    }
    CFRelease(font);
    return ok;
}
#endif

/* The UI text size for a screen height: 1/44 of it, smaller when the menu at
 * its tightest (a line a row, the layout's 0.78 squeeze) would not fit --
 * Segoe UI's line is ~1.45 of its size. */
static int ui_px(int sh)
{
    int px = (sh + 22) / 44;
    float lines = 3.5f;                                  /* title and footer */
    lines += rows_height(1.15f, 1.0f);                   /* the longest page */
    const int fit = (int)((float)sh * 0.94f / (lines * 1.45f));
    if (px > fit) px = fit;
    return px < 12 ? 12 : px > 72 ? 72 : px;
}

int rsx_host_ui_font_for(rsx_ui_font* f, int sw, int sh)
{
    (void)sw;
    const int px = ui_px(sh);
    if (f->px == px && f->pixels) return 0;
    int r = -1;
#ifdef _WIN32
    r = font_build_gdi(f, px);
#elif defined(__ANDROID__)
    r = font_build_android(f, px);
#else
    { const char* e = getenv("RACACIT_UI_FONT");
      if (e && *e) r = font_build_stb(f, px, e); }
#if defined(__APPLE__)
    if (r) r = font_build_coretext(f, px);
#elif defined(__linux__)
    if (r) r = font_build_linux(f, px);
#endif
#endif
    if (r) r = font_build_pixel(f, px);
    if (r) return 0;
    f->px = px;
    f->gen++;
    return 1;
}

/* ---------------------------------------------------------------------------
 * Layout
 * -------------------------------------------------------------------------*/
typedef struct { rsx_ui_vtx* v; int n, cap; const rsx_ui_font* f; float aw, ah; } ui_out;

void rsx_host_ui_atlas_size(const rsx_ui_font* f, int* w, int* h)
{
    *w = f->atlas_w > RSX_UI_SHEET_W ? f->atlas_w : RSX_UI_SHEET_W;
    *h = f->atlas_h + RSX_UI_SHEET_H;
}

static uint32_t rgba(int r, int g, int b, int a) { return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24); }

static void quad(ui_out* o, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t c)
{
    if (o->n + 6 > o->cap) return;
    rsx_ui_vtx* v = o->v + o->n;
    v[0] = (rsx_ui_vtx){ x0, y0, u0, v0, c }; v[1] = (rsx_ui_vtx){ x1, y0, u1, v0, c };
    v[2] = (rsx_ui_vtx){ x1, y1, u1, v1, c }; v[3] = v[0]; v[4] = v[2];
    v[5] = (rsx_ui_vtx){ x0, y1, u0, v1, c };
    o->n += 6;
}

static void rect(ui_out* o, float x0, float y0, float x1, float y1, uint32_t c)
{
    const float u = 2.0f / o->aw, v = 2.0f / o->ah;   /* inside the block */
    quad(o, x0, y0, x1, y1, u, v, u, v, c);
}

static float text_w(const rsx_ui_font* f, const char* s)
{
    float w = 0.0f;
    for (; *s; s++) { const unsigned c = (unsigned char)*s; if (c >= 32 && c < 127) w += (float)f->g[c - 32].adv; }
    return w;
}

/* `y` is the line's top. */
static void text(ui_out* o, float x, float y, const char* s, uint32_t c)
{
    const rsx_ui_font* f = o->f;
    const float iw = 1.0f / o->aw, ih = 1.0f / o->ah;
    for (; *s; s++) {
        const unsigned ch = (unsigned char)*s;
        if (ch < 32 || ch >= 127) continue;
        const rsx_ui_glyph* g = &f->g[ch - 32];
        if (ch != ' ')
            quad(o, x + g->xoff, y, x + g->xoff + g->w, y + g->h,
                 g->x * iw, g->y * ih, (g->x + g->w) * iw, (g->y + g->h) * ih, c);
        x += (float)g->adv;
    }
}

/* Mouse coordinates arrive in window points; the layout is in pixels. */
static void hit_scale(void)
{
    if (!s_win) {   /* QfB: the window's client pixels are the target's (DPI aware) */
        LOCK(); s_hit.sx = s_hit.sy = 1.0f; UNLOCK();
        rsx_photo_set_hit_scale(1.0f, 1.0f);
        return;
    }
    int ww = 0, wh = 0, dw = 0, dh = 0;
    SDL_GetWindowSize(s_win, &ww, &wh);
    SDL_Vulkan_GetDrawableSize(s_win, &dw, &dh);
    LOCK();
    s_hit.sx = ww > 0 ? (float)dw / (float)ww : 1.0f;
    s_hit.sy = wh > 0 ? (float)dh / (float)wh : 1.0f;
    const float sx = s_hit.sx, sy = s_hit.sy;
    UNLOCK();
    rsx_photo_set_hit_scale(sx, sy);
}

/* ---------------------------------------------------------------------------
 * Save data screen (rsx_host_ui_save_pick)
 *
 * Styled after the game's own pause menu: a dark navy panel, cyan headings
 * and highlight. The rows show what the game wrote into each save: its ICON0
 * (the location's art), SUB_TITLE (the location) and DETAIL (time played).
 * -------------------------------------------------------------------------*/
#define SV_MAX 64
#define SV_ICON_W 240
#define SV_ICON_H 132
#define SV_ICONS ((RSX_UI_SHEET_W / SV_ICON_W) * (RSX_UI_TROPHY_SHEET_Y / SV_ICON_H))   /* above the trophy cells */
static unsigned char s_sheet[RSX_UI_SHEET_W * RSX_UI_SHEET_H * 4];
static volatile unsigned s_sheet_gen = 1;

static struct {
    int is_save, allow_new, n;
    rsx_save_entry e[SV_MAX];
    int gone[SV_MAX];             /* deleted while the screen was up         */
    int icon[SV_MAX];             /* sheet slot, -1 = none                   */
    int sel, top, vis;            /* selected row, first row shown, rows that fit */
    int confirm, yes;             /* 1 overwrite, 2 delete; Yes selected     */
    volatile int done, result;
    int (*del)(const char*);
    char msg[96]; unsigned long long msg_ms;
    /* mouse: rows on screen and the confirm buttons, in target pixels */
    int hx0, hx1, hy0[16], hy1[16], hrow[16], hn;
    int bx0[2], bx1[2], by0, by1;
} s_sv;

unsigned rsx_host_ui_sheet(unsigned char* out)
{
    const unsigned g = s_sheet_gen;
    SDL_MemoryBarrierAcquire();
    if (out) memcpy(out, s_sheet, sizeof s_sheet);
    return g;
}

/* Rows: "New save" first when offered, then the saves still there. */
static int sv_rows(int* map, int cap)
{
    int k = 0;
    if (s_sv.allow_new && k < cap) map[k++] = RSX_SAVE_PICK_NEW;
    for (int i = 0; i < s_sv.n && k < cap; i++) if (!s_sv.gone[i]) map[k++] = i;
    return k;
}

static void sv_keep_visible(int nrows)
{
    if (s_sv.sel >= nrows) s_sv.sel = nrows - 1;
    if (s_sv.sel < 0) s_sv.sel = 0;
    const int vis = s_sv.vis > 0 ? s_sv.vis : 4;
    if (s_sv.sel < s_sv.top) s_sv.top = s_sv.sel;
    if (s_sv.sel >= s_sv.top + vis) s_sv.top = s_sv.sel - vis + 1;
    if (s_sv.top > nrows - vis) s_sv.top = nrows - vis;
    if (s_sv.top < 0) s_sv.top = 0;
}

static void sv_finish(int result) { s_sv.result = result; SDL_MemoryBarrierRelease(); s_sv.done = 1; }

/* Enter / Cross on the selected row (or in the confirm box). */
static void sv_activate(void)
{
    int map[SV_MAX + 1];
    const int nrows = sv_rows(map, SV_MAX + 1);
    if (s_sv.confirm) {
        const int what = s_sv.confirm, yes = s_sv.yes;
        s_sv.confirm = 0;
        if (!yes || s_sv.sel >= nrows) return;
        const int i = map[s_sv.sel];
        if (what == 1) { sv_finish(i); return; }
        if (what == 2 && i >= 0) {
            if (s_sv.del && s_sv.del(s_sv.e[i].dir) == 0) {
                s_sv.gone[i] = 1;
                snprintf(s_sv.msg, sizeof s_sv.msg, "Save deleted");
            } else snprintf(s_sv.msg, sizeof s_sv.msg, "Could not delete that save");
            s_sv.msg_ms = now_ms();
            sv_keep_visible(sv_rows(map, SV_MAX + 1));
        }
        return;
    }
    if (s_sv.sel < 0 || s_sv.sel >= nrows) return;
    const int i = map[s_sv.sel];
    if (s_sv.is_save == RSX_SAVE_MODE_DELETE) { if (i >= 0 && s_sv.del) { s_sv.confirm = 2; s_sv.yes = 0; } return; }
    if (i == RSX_SAVE_PICK_NEW || !s_sv.is_save) { sv_finish(i); return; }
    s_sv.confirm = 1; s_sv.yes = 0;          /* overwrite: ask, No first */
}

static void sv_delete(void)
{
    int map[SV_MAX + 1];
    const int nrows = sv_rows(map, SV_MAX + 1);
    if (s_sv.confirm || !s_sv.del || s_sv.sel < 0 || s_sv.sel >= nrows || map[s_sv.sel] < 0) return;
    s_sv.confirm = 2; s_sv.yes = 0;
}

static void sv_back(void)
{
    if (s_sv.confirm) { s_sv.confirm = 0; return; }
    sv_finish(RSX_SAVE_PICK_CANCEL);
}

static void sv_move(int dir)
{
    if (s_sv.confirm) { s_sv.yes = !s_sv.yes; return; }
    int map[SV_MAX + 1];
    const int nrows = sv_rows(map, SV_MAX + 1);
    if (!nrows) return;
    s_sv.sel = ((s_sv.sel + dir) % nrows + nrows) % nrows;
    sv_keep_visible(nrows);
}

static int sv_hit(int wx, int wy, int* button)
{
    const float x = (float)wx * s_hit.sx, y = (float)wy * s_hit.sy;
    *button = -1;
    if (s_sv.confirm) {
        for (int b = 0; b < 2; b++)
            if (x >= s_sv.bx0[b] && x < s_sv.bx1[b] && y >= s_sv.by0 && y < s_sv.by1) *button = b;
        return -1;
    }
    if (x < s_sv.hx0 || x >= s_sv.hx1) return -1;
    for (int i = 0; i < s_sv.hn; i++)
        if (y >= s_sv.hy0[i] && y < s_sv.hy1[i]) return s_sv.hrow[i];
    return -1;
}

static int sv_event(const SDL_Event* e)
{
    LOCK();
    switch (e->type) {
    case SDL_KEYDOWN:
        switch (e->key.keysym.sym) {
        case SDLK_UP: case SDLK_w: sv_move(-1); break;
        case SDLK_DOWN: case SDLK_s: sv_move(+1); break;
        case SDLK_LEFT: case SDLK_RIGHT: case SDLK_a: case SDLK_d: if (s_sv.confirm) s_sv.yes = !s_sv.yes; break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: if (!e->key.repeat) sv_activate(); break;
        case SDLK_ESCAPE: case SDLK_BACKSPACE: if (!e->key.repeat) sv_back(); break;
        case SDLK_DELETE: case SDLK_x: if (!e->key.repeat) sv_delete(); break;
        default: break;
        }
        break;
    case SDL_CONTROLLERBUTTONDOWN:
        switch (e->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: sv_move(-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: sv_move(+1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: if (s_sv.confirm) s_sv.yes = !s_sv.yes; break;
        case SDL_CONTROLLER_BUTTON_A: sv_activate(); break;
        case SDL_CONTROLLER_BUTTON_B: sv_back(); break;
        case SDL_CONTROLLER_BUTTON_Y: sv_delete(); break;
        default: break;
        }
        break;
    case SDL_CONTROLLERAXISMOTION: {
        static int held[2];
        if (e->caxis.axis != SDL_CONTROLLER_AXIS_LEFTX && e->caxis.axis != SDL_CONTROLLER_AXIS_LEFTY) break;
        const int a = e->caxis.axis == SDL_CONTROLLER_AXIS_LEFTY;
        const int v = e->caxis.value, dir = v > 20000 ? 1 : v < -20000 ? -1 : 0;
        if (abs(v) < 12000) held[a] = 0;
        if (!dir || held[a]) break;
        held[a] = 1;
        if (a) sv_move(dir); else if (s_sv.confirm) s_sv.yes = !s_sv.yes;
        break; }
    case SDL_MOUSEMOTION: {
        int b; const int r = sv_hit(e->motion.x, e->motion.y, &b);
        if (s_sv.confirm) { if (b >= 0) s_sv.yes = (b == 0); }
        else if (r >= 0) s_sv.sel = r;
        break; }
    case SDL_MOUSEBUTTONDOWN: {
        int b; const int r = sv_hit(e->button.x, e->button.y, &b);
        if (s_sv.confirm) { if (b >= 0) { s_sv.yes = (b == 0); sv_activate(); } }
        else if (r >= 0) { s_sv.sel = r; if (e->button.button == SDL_BUTTON_RIGHT) sv_delete(); else sv_activate(); }
        break; }
    case SDL_MOUSEWHEEL:
        if (e->wheel.y) sv_move(e->wheel.y > 0 ? -1 : +1);
        break;
    default: break;
    }
    UNLOCK();
    return 0;
}

/* `s` cut to fit `maxw` pixels, with "..." when it was cut. */
static void fit_text(const rsx_ui_font* f, const char* s, float maxw, char* out, size_t n)
{
    snprintf(out, n, "%s", s);
    if (text_w(f, out) <= maxw) return;
    size_t len = strlen(out);
    while (len > 0) {
        out[--len] = 0;
        char t[300]; snprintf(t, sizeof t, "%s...", out);
        if (text_w(f, t) <= maxw) { snprintf(out, n, "%s", t); return; }
    }
}

static void sv_build(ui_out* o, int sw, int sh)
{
    const rsx_ui_font* f = o->f;
    const float px = (float)f->px, lh = (float)f->line_h;
    const uint32_t cyan = rgba(90, 205, 255, 255), white = rgba(240, 244, 250, 255), grey = rgba(150, 160, 178, 255);
    LOCK();
    int map[SV_MAX + 1];
    const int nrows = sv_rows(map, SV_MAX + 1);

    rect(o, 0, 0, (float)sw, (float)sh, rgba(0, 4, 14, 170));
    const float pad = px * 1.1f;
    float pw = px * 36.0f; if (pw > sw * 0.94f) pw = sw * 0.94f;
    const float title_h = lh * 2.4f, foot_h = lh * 2.2f;
    float row_h = lh * 2.9f;
    /* As many rows as fit in 82% of the screen, at most five. */
    int vis = (int)(((float)sh * 0.82f - pad * 2.0f - title_h - foot_h) / row_h);
    if (vis > 5) vis = 5;
    if (vis < 1) vis = 1;
    s_sv.vis = vis;
    sv_keep_visible(nrows);
    const int shown = nrows < vis ? (nrows ? nrows : 1) : vis;
    const float ph = pad + title_h + shown * row_h + foot_h + pad * 0.5f;
    const float x0 = ((float)sw - pw) * 0.5f, y0 = ((float)sh - ph) * 0.5f, x1 = x0 + pw;

    rect(o, x0, y0, x1, y0 + ph, rgba(8, 16, 34, 238));
    rect(o, x0, y0, x1, y0 + px * 0.16f, cyan);
    rect(o, x0, y0 + ph - px * 0.08f, x1, y0 + ph, rgba(90, 205, 255, 120));
    text(o, x0 + pad, y0 + pad * 0.7f, s_sv.is_save == RSX_SAVE_MODE_DELETE ? "DELETE SAVE DATA"
                                       : s_sv.is_save ? "SAVE GAME" : "LOAD GAME", cyan);
    {
        char b[96];
        const int cnt = nrows - (s_sv.allow_new ? 1 : 0);
        snprintf(b, sizeof b, "%d save%s", cnt, cnt == 1 ? "" : "s");
        text(o, x1 - pad - text_w(f, b), y0 + pad * 0.7f, b, grey);
    }
    rect(o, x0 + pad, y0 + pad * 0.7f + lh * 1.35f, x1 - pad, y0 + pad * 0.7f + lh * 1.35f + px * 0.06f, rgba(90, 205, 255, 70));

    float y = y0 + pad + title_h;
    const float ih = row_h - px * 0.7f, iw = ih * (float)SV_ICON_W / (float)SV_ICON_H;
    s_sv.hx0 = (int)x0; s_sv.hx1 = (int)x1; s_sv.hn = 0;
    if (!nrows) text(o, x0 + pad, y + (row_h - lh) * 0.5f, "No save data", grey);
    for (int r = s_sv.top; r < nrows && r < s_sv.top + vis; r++) {
        const int i = map[r], sel = (r == s_sv.sel);
        if (s_sv.hn < 16) { s_sv.hy0[s_sv.hn] = (int)y; s_sv.hy1[s_sv.hn] = (int)(y + row_h); s_sv.hrow[s_sv.hn] = r; s_sv.hn++; }
        if (sel) {
            rect(o, x0 + pad * 0.5f, y + px * 0.1f, x1 - pad * 0.5f, y + row_h - px * 0.1f, rgba(30, 120, 200, 200));
            rect(o, x0 + pad * 0.5f, y + px * 0.1f, x0 + pad * 0.5f + px * 0.22f, y + row_h - px * 0.1f, cyan);
        }
        const float ix = x0 + pad * 1.1f, iy = y + (row_h - ih) * 0.5f;
        const float tx = ix + iw + pad * 0.8f, tw = x1 - pad - tx;
        char b[300];
        if (i == RSX_SAVE_PICK_NEW) {
            rect(o, ix, iy, ix + iw, iy + ih, rgba(20, 40, 70, 255));
            rect(o, ix + iw * 0.5f - px * 0.12f, iy + ih * 0.25f, ix + iw * 0.5f + px * 0.12f, iy + ih * 0.75f, cyan);
            rect(o, ix + iw * 0.5f - ih * 0.25f, iy + ih * 0.5f - px * 0.12f, ix + iw * 0.5f + ih * 0.25f, iy + ih * 0.5f + px * 0.12f, cyan);
            text(o, tx, y + (row_h - lh) * 0.5f, "New Save Data", white);
        } else {
            const int slot = s_sv.icon[i];
            if (slot >= 0) {
                const int cols = RSX_UI_SHEET_W / SV_ICON_W;
                const float ax = (float)((slot % cols) * SV_ICON_W), ay = (float)(f->atlas_h + (slot / cols) * SV_ICON_H);
                quad(o, ix, iy, ix + iw, iy + ih, (ax + 0.5f) / o->aw, (ay + 0.5f) / o->ah,
                     (ax + SV_ICON_W - 0.5f) / o->aw, (ay + SV_ICON_H - 0.5f) / o->ah, rgba(255, 255, 255, 255));
            } else rect(o, ix, iy, ix + iw, iy + ih, rgba(20, 40, 70, 255));
            const rsx_save_entry* se = &s_sv.e[i];
            const float ty = y + (row_h - lh * 2.1f) * 0.5f;
            const float dw = text_w(f, se->when);
            fit_text(f, se->subtitle[0] ? se->subtitle : se->dir, tw - dw - pad, b, sizeof b);
            text(o, tx, ty, b, white);
            text(o, x1 - pad - dw, ty, se->when, sel ? white : grey);
            fit_text(f, se->detail[0] ? se->detail : se->title, tw, b, sizeof b);
            text(o, tx, ty + lh * 1.1f, b, sel ? rgba(200, 235, 255, 255) : cyan);
        }
        y += row_h;
    }
    if (s_sv.top > 0) text(o, x1 - pad * 0.9f - text_w(f, "^"), y0 + pad + title_h - lh * 0.6f, "^", cyan);
    if (s_sv.top + vis < nrows) text(o, x1 - pad * 0.9f - text_w(f, "v"), y - lh * 0.9f, "v", cyan);

    char foot[128];
    if (s_sv.is_save == RSX_SAVE_MODE_DELETE)
        snprintf(foot, sizeof foot, "Enter / %s  delete      Esc / %s  back", ui_btn(UB_OK), ui_btn(UB_BACK));
    else if (s_sv.del)
        snprintf(foot, sizeof foot, "Enter / %s  select      Del / %s  delete      Esc / %s  back", ui_btn(UB_OK), ui_btn(UB_DEL), ui_btn(UB_BACK));
    else
        snprintf(foot, sizeof foot, "Enter / %s  select      Esc / %s  back", ui_btn(UB_OK), ui_btn(UB_BACK));
    text(o, x0 + (pw - text_w(f, foot)) * 0.5f, y0 + ph - foot_h * 0.5f - lh * 0.5f - pad * 0.2f, foot, grey);

    if (s_sv.msg[0] && now_ms() - s_sv.msg_ms < 2500) {
        const float mw = text_w(f, s_sv.msg) + pad * 2.0f, my = y0 - lh * 2.0f;
        rect(o, ((float)sw - mw) * 0.5f, my, ((float)sw + mw) * 0.5f, my + lh * 1.5f, rgba(8, 16, 34, 238));
        text(o, ((float)sw - mw) * 0.5f + pad, my + lh * 0.25f, s_sv.msg, cyan);
    }

    if (s_sv.confirm && s_sv.sel < nrows && map[s_sv.sel] >= 0) {
        const rsx_save_entry* se = &s_sv.e[map[s_sv.sel]];
        const char* q = s_sv.confirm == 1 ? "Overwrite this save?" : "Delete this save?";
        char b[300]; fit_text(f, se->subtitle[0] ? se->subtitle : se->dir, pw * 0.6f, b, sizeof b);
        float cw = text_w(f, q); if (text_w(f, b) > cw) cw = text_w(f, b);
        cw += pad * 3.0f; if (cw < px * 16.0f) cw = px * 16.0f;
        const float chh = lh * 5.6f, cx0 = ((float)sw - cw) * 0.5f, cy0 = ((float)sh - chh) * 0.5f;
        rect(o, x0, y0, x1, y0 + ph, rgba(0, 0, 0, 120));
        rect(o, cx0, cy0, cx0 + cw, cy0 + chh, rgba(10, 22, 44, 250));
        rect(o, cx0, cy0, cx0 + cw, cy0 + px * 0.14f, s_sv.confirm == 2 ? rgba(240, 90, 70, 255) : cyan);
        text(o, cx0 + (cw - text_w(f, q)) * 0.5f, cy0 + lh * 0.7f, q, white);
        text(o, cx0 + (cw - text_w(f, b)) * 0.5f, cy0 + lh * 1.8f, b, cyan);
        const float bw = px * 5.5f, gap = px * 1.2f, by = cy0 + lh * 3.4f;
        const char* lab[2] = { "Yes", "No" };
        s_sv.by0 = (int)by; s_sv.by1 = (int)(by + lh * 1.4f);
        for (int k = 0; k < 2; k++) {
            const float bx = (float)sw * 0.5f + (k == 0 ? -(bw + gap * 0.5f) : gap * 0.5f);
            const int on = (k == 0) == (s_sv.yes != 0);
            rect(o, bx, by, bx + bw, by + lh * 1.4f, on ? rgba(30, 120, 200, 230) : rgba(30, 40, 60, 230));
            text(o, bx + (bw - text_w(f, lab[k])) * 0.5f, by + lh * 0.2f, lab[k], on ? white : grey);
            s_sv.bx0[k] = (int)bx; s_sv.bx1[k] = (int)(bx + bw);
        }
    }
    UNLOCK();
    hit_scale();
}

/* An icon into its sheet cell, scaled to fit (area average) and flattened
 * over the row background. */
static void sv_put_icon(int slot, const unsigned char* px, int w, int h)
{
    const int cols = RSX_UI_SHEET_W / SV_ICON_W;
    const int cx = (slot % cols) * SV_ICON_W, cy = (slot / cols) * SV_ICON_H;
    for (int y = 0; y < SV_ICON_H; y++) {
        const int sy0 = y * h / SV_ICON_H, sy1 = (y + 1) * h / SV_ICON_H > sy0 ? (y + 1) * h / SV_ICON_H : sy0 + 1;
        for (int x = 0; x < SV_ICON_W; x++) {
            const int sx0 = x * w / SV_ICON_W, sx1 = (x + 1) * w / SV_ICON_W > sx0 ? (x + 1) * w / SV_ICON_W : sx0 + 1;
            unsigned acc[4] = { 0, 0, 0, 0 }, cnt = 0;
            for (int yy = sy0; yy < sy1 && yy < h; yy++)
                for (int xx = sx0; xx < sx1 && xx < w; xx++) {
                    const unsigned char* p = px + ((size_t)yy * w + xx) * 4;
                    acc[0] += p[0]; acc[1] += p[1]; acc[2] += p[2]; acc[3] += p[3]; cnt++;
                }
            unsigned char* d = s_sheet + ((size_t)(cy + y) * RSX_UI_SHEET_W + cx + x) * 4;
            if (!cnt) cnt = 1;
            const unsigned a = acc[3] / cnt;
            d[0] = (unsigned char)((acc[0] / cnt) * a / 255 + 20 * (255 - a) / 255);
            d[1] = (unsigned char)((acc[1] / cnt) * a / 255 + 40 * (255 - a) / 255);
            d[2] = (unsigned char)((acc[2] / cnt) * a / 255 + 70 * (255 - a) / 255);
            d[3] = 255;
        }
    }
}

void cellPad_poll(void);   /* libs/input/cellPad.c */
int rsx_host_ui_save_pick(int is_save, rsx_save_entry* entries, int n, int allow_new, int initial,
                          int (*del)(const char* dir))
{
    { rsx_host_ui_load_options(); LOCK(); const int on = s_opt.save_ui; UNLOCK(); if (!on) return RSX_SAVE_PICK_UNAVAILABLE; }
    if (!__atomic_load_n(&s_attached, __ATOMIC_ACQUIRE) || !entries || n < 0) return RSX_SAVE_PICK_UNAVAILABLE;   /* not s_win: the list never came up in QfB (2026-12-30) */
    if (n > SV_MAX) n = SV_MAX;
    LOCK();
    memset(&s_sv, 0, sizeof s_sv);
    s_sv.is_save = is_save; s_sv.allow_new = allow_new; s_sv.n = n; s_sv.del = del;
    for (int i = 0; i < n; i++) {
        s_sv.e[i] = entries[i];
        s_sv.e[i].icon = NULL;
        s_sv.icon[i] = -1;
        if (i < SV_ICONS && entries[i].icon && entries[i].icon_w > 0 && entries[i].icon_h > 0) {
            sv_put_icon(i, entries[i].icon, entries[i].icon_w, entries[i].icon_h);
            s_sv.icon[i] = i;
        }
    }
    int map[SV_MAX + 1];
    const int nrows = sv_rows(map, SV_MAX + 1);
    for (int r = 0; r < nrows; r++) if (map[r] == initial) s_sv.sel = r;
    s_sv.vis = 4;
    sv_keep_visible(nrows);
    SDL_MemoryBarrierRelease();
    s_sheet_gen++;
    __atomic_store_n(&s_sv_active, 1, __ATOMIC_RELEASE);
    UNLOCK();
    fprintf(stderr, "[save ui] %s screen: %d saves%s%c", is_save == RSX_SAVE_MODE_DELETE ? "delete" : is_save ? "save" : "load",
            n, allow_new ? " + new" : "", 10);
    /* The controller is read only when something asks (cellPad.c), and the
     * game can wait in this call without reading its pad: no reads, no
     * button events for this screen. So the wait reads it. */
    while (!s_sv.done) { cellPad_poll(); SDL_Delay(10); }
    SDL_MemoryBarrierAcquire();
    const int r = s_sv.result;
    LOCK(); __atomic_store_n(&s_sv_active, 0, __ATOMIC_RELEASE); UNLOCK();
    fprintf(stderr, "[save ui] chose %d%c", r, 10);
    return r;
}

/* ---------------------------------------------------------------------------
 * Message dialog (rsx_host_ui_msg_open)
 *
 * The save screen's look: a navy panel, its top edge cyan, or red for an
 * error message. It sits in the band below the notices at the top (a trophy
 * on the right, display_check's in the centre) and, while it is on, the FPS
 * counter's graphs at the top left, and is drawn before them, so nothing it
 * adds covers either.
 * -------------------------------------------------------------------------*/

/* `s` wrapped to `maxw` pixels into `ln`: at most `max` lines, a break in `s`
 * starts a new one, a word too long for a line is cut. Returns the count; a
 * text with more lines than that ends the last one in "...". */
static int md_wrap(const rsx_ui_font* f, const char* s, float maxw, char ln[][MD_LINE], int max)
{
    int n = 0;
    while (*s) {
        if (n == max) {
            char t[MD_LINE + 4];
            snprintf(t, sizeof t, "%s...", ln[max - 1]);
            fit_text(f, t, maxw, ln[max - 1], MD_LINE);
            break;
        }
        size_t k = 0, brk = 0;   /* brk: the last space that fits, 0 = none */
        float w = 0.0f;
        while (s[k] && s[k] != '\n' && k < MD_LINE - 1) {
            const unsigned c = (unsigned char)s[k];
            const float cw = (c >= 32 && c < 127) ? (float)f->g[c - 32].adv : 0.0f;
            if (w + cw > maxw && k > 0) break;
            if (c == ' ') brk = k;
            w += cw; k++;
        }
        size_t take = k, skip = k;
        if (s[k] == '\n') skip = k + 1;
        else if (s[k] && brk > 0) { take = brk; skip = brk + 1; }
        memcpy(ln[n], s, take); ln[n][take] = 0;
        n++;
        s += skip;
    }
    return n;
}

static void md_build(ui_out* o, int sw, int sh, int fps_on)
{
    const rsx_ui_font* f = o->f;
    const float px = (float)f->px, lh = (float)f->line_h;
    const uint32_t cyan = rgba(90, 205, 255, 255), white = rgba(240, 244, 250, 255), grey = rgba(150, 160, 178, 255);
    LOCK();
    if (!s_md.shown) { UNLOCK(); return; }
    const unsigned type = s_md.type;
    const int ask = s_md.ask, yesno = (type & MD_BUTTONS) == MD_YESNO;
    const int nbars = !(type & MD_BARS) ? 0 : (type & MD_BAR_DOUBLE) ? 2 : 1;
    char foot[128];
    const char *ok = ui_btn(UB_OK), *back = ui_btn(UB_BACK);
#ifdef __ANDROID__
    if (yesno) snprintf(foot, sizeof foot, "Left/Right  choose     %s  select     %s  No", ok, back);
    else if (type & MD_NO_CANCEL) snprintf(foot, sizeof foot, "%s  OK", ok);
    else snprintf(foot, sizeof foot, "%s  OK     %s  close", ok, back);
#else
    if (yesno) snprintf(foot, sizeof foot, "Left/Right  choose     Enter / %s  select     Esc / %s  No", ok, back);
    else if (type & MD_NO_CANCEL) snprintf(foot, sizeof foot, "Enter / %s  OK", ok);
    else snprintf(foot, sizeof foot, "Enter / %s  OK     Esc / %s  close", ok, back);
#endif
    const float pad = px * 1.1f;
    float pw = px * 34.0f;
    if (ask && pw < text_w(f, foot) + pad * 2.0f) pw = text_w(f, foot) + pad * 2.0f;
    if (pw > (float)sw * 0.92f) pw = (float)sw * 0.92f;
    /* The band: below tr_popup and note_popup (top px * 0.8, at most three
     * lines and their padding) and, when on, racit_perf_overlay's box. */
    float top = px * 2.6f + lh * 3.0f;
    if (fps_on && top < px * 9.3f + lh * 4.0f) top = px * 9.3f + lh * 4.0f;
    const float bottom = (float)sh - px * 0.8f;
    const float line_h = lh * 1.05f, bar_h = lh * 2.6f, btn_h = lh * 1.4f;
    const float fixed = pad * 2.0f + (float)nbars * bar_h + (ask ? lh * 0.9f + btn_h + lh * 1.5f : 0.0f);
    int maxl = (int)((bottom - top - fixed) / line_h);
    if (maxl > MD_LINES) maxl = MD_LINES;
    if (maxl < 1) maxl = 1;
    char ln[MD_LINES][MD_LINE];
    const int nl = md_wrap(f, s_md.text, pw - pad * 2.0f, ln, maxl);
    const float ph = fixed + (float)nl * line_h;
    float y0 = ((float)sh - ph) * 0.5f;
    if (y0 + ph > bottom) y0 = bottom - ph;
    if (y0 < top) y0 = top;
    const float x0 = ((float)sw - pw) * 0.5f, x1 = x0 + pw;

    if (ask) rect(o, 0, 0, (float)sw, (float)sh, rgba(0, 4, 14, 120));   /* the game waits for the answer */
    rect(o, x0, y0, x1, y0 + ph, rgba(8, 16, 34, 238));
    rect(o, x0, y0, x1, y0 + px * 0.16f, (type & MD_SE_NORMAL) ? cyan : rgba(240, 90, 70, 255));
    rect(o, x0, y0 + ph - px * 0.08f, x1, y0 + ph, rgba(90, 205, 255, 120));
    float y = y0 + pad;
    for (int i = 0; i < nl; i++) { text(o, x0 + (pw - text_w(f, ln[i])) * 0.5f, y, ln[i], white); y += line_h; }
    for (int b = 0; b < nbars; b++) {
        char pct[16], m[160];
        const int v = clampi(s_md.bar[b], 0, 100);
        snprintf(pct, sizeof pct, "%d%%", v);
        fit_text(f, s_md.bar_msg[b], pw - pad * 3.0f - text_w(f, pct), m, sizeof m);
        y += lh * 0.4f;
        text(o, x0 + pad, y, m, grey);
        text(o, x1 - pad - text_w(f, pct), y, pct, cyan);
        y += lh * 1.15f;
        rect(o, x0 + pad, y, x1 - pad, y + lh * 0.55f, rgba(30, 40, 60, 230));
        rect(o, x0 + pad, y, x0 + pad + (pw - pad * 2.0f) * (float)v / 100.0f, y + lh * 0.55f, cyan);
        y += lh * 1.05f;
    }
    s_md.nb = 0;
    if (ask) {
        y += lh * 0.9f;
        const float bw = px * 5.5f, gap = px * 1.2f;
        const char* lab[2] = { yesno ? "Yes" : "OK", "No" };
        s_md.nb = yesno ? 2 : 1;
        s_md.by0 = (int)y; s_md.by1 = (int)(y + btn_h);
        for (int k = 0; k < s_md.nb; k++) {
            const float bx = yesno ? (float)sw * 0.5f + (k == 0 ? -(bw + gap * 0.5f) : gap * 0.5f) : ((float)sw - bw) * 0.5f;
            const int on = !yesno || (k == 0) == (s_md.yes != 0);
            rect(o, bx, y, bx + bw, y + btn_h, on ? rgba(30, 120, 200, 230) : rgba(30, 40, 60, 230));
            text(o, bx + (bw - text_w(f, lab[k])) * 0.5f, y + lh * 0.2f, lab[k], on ? white : grey);
            s_md.bx0[k] = (int)bx; s_md.bx1[k] = (int)(bx + bw);
        }
        y += btn_h;
        char b[160]; fit_text(f, foot, pw - pad * 2.0f, b, sizeof b);
        text(o, x0 + (pw - text_w(f, b)) * 0.5f, y + lh * 0.3f, b, grey);
    }
    UNLOCK();
    if (ask) hit_scale();
}

int rsx_host_ui_msg_open(unsigned type, const char* text, int ask)
{
    if (!s_win) return 0;
    LOCK();
    if (++s_md.next_id <= 0) s_md.next_id = 1;
    s_md.id = s_md.next_id;
    s_md.type = type;
    s_md.shown = 1; s_md.ask = ask != 0; s_md.answer = 0;
    s_md.yes = !(type & MD_CURSOR_NO);
    rsx_host_ui_fold_ascii(text ? text : "", s_md.text, sizeof s_md.text, 1);
    memset(s_md.bar, 0, sizeof s_md.bar);
    memset(s_md.bar_msg, 0, sizeof s_md.bar_msg);
    s_md.nb = 0;
    const int id = s_md.id;
    md_flags();
    UNLOCK();
    fprintf(stderr, "[msg dialog] %d on screen%s%c", id, ask ? ", waiting for the player" : "", 10);
    return id;
}

int rsx_host_ui_msg_answer(int id, int* button)
{
    LOCK();
    const int got = id && id == s_md.id && s_md.answer;
    if (got) { *button = s_md.answer; s_md.answer = 0; }
    UNLOCK();
    return got;
}

void rsx_host_ui_msg_close(int id)
{
    LOCK();
    const int mine = id && id == s_md.id;
    if (mine) { s_md.id = 0; s_md.shown = 0; s_md.ask = 0; s_md.answer = 0; md_flags(); }
    UNLOCK();
    if (mine) fprintf(stderr, "[msg dialog] %d off screen%c", id, 10);
}

void rsx_host_ui_msg_progress(int id, int bar, int percent, const char* msg)
{
    if (bar < 0 || bar > 1) return;
    LOCK();
    if (id && id == s_md.id) {
        s_md.bar[bar] = clampi(percent, 0, 100);
        if (msg) rsx_host_ui_fold_ascii(msg, s_md.bar_msg[bar], sizeof s_md.bar_msg[bar], 0);
    }
    UNLOCK();
}

/* ---------------------------------------------------------------------------
 * Trophies: the Settings menu's Trophies page and the notice when one unlocks
 * -------------------------------------------------------------------------*/
void rsx_host_ui_trophy_set(const char* title, const rsx_trophy* t, int n)
{
    if (n > RSX_UI_TROPHY_MAX) n = RSX_UI_TROPHY_MAX;
    if (n < 0) n = 0;
    LOCK();
    snprintf(s_tr.title, sizeof s_tr.title, "%s", title ? title : "");
    for (int i = 0; i < n; i++) s_tr.t[i] = t[i];
    s_tr.n = n;
    if (s_tr.sel >= n) s_tr.sel = n ? n - 1 : 0;
    UNLOCK();
}

void rsx_host_ui_trophy_unlocked(int id, long long when, int notify)
{
    LOCK();
    for (int i = 0; i < s_tr.n; i++)
        if (s_tr.t[i].id == id) {
            s_tr.t[i].when = when ? when : 1;
            if (notify && s_tr.pop_n < N_OF(s_tr.pop)) { s_tr.pop[s_tr.pop_n] = i; s_tr.pop_n = s_tr.pop_n + 1; }
            break;
        }
    UNLOCK();
}

void rsx_host_ui_trophy_icon(int id, const unsigned char* px, int w, int h)
{
    if (id < 0 || id >= RSX_UI_TROPHY_MAX || !px || w <= 0 || h <= 0) return;
    const int C = RSX_UI_TROPHY_CELL, cols = RSX_UI_SHEET_W / C;
    const int cx = (id % cols) * C, cy = RSX_UI_TROPHY_SHEET_Y + (id / cols) * C;
    if (cy + C > RSX_UI_SHEET_H) return;
    LOCK();
    for (int y = 0; y < C; y++) {
        const int sy0 = y * h / C, sy1 = (y + 1) * h / C > sy0 ? (y + 1) * h / C : sy0 + 1;
        for (int x = 0; x < C; x++) {
            const int sx0 = x * w / C, sx1 = (x + 1) * w / C > sx0 ? (x + 1) * w / C : sx0 + 1;
            unsigned acc[4] = { 0, 0, 0, 0 }, cnt = 0;
            for (int yy = sy0; yy < sy1 && yy < h; yy++)
                for (int xx = sx0; xx < sx1 && xx < w; xx++) {
                    const unsigned char* p = px + ((size_t)yy * w + xx) * 4;
                    acc[0] += p[0]; acc[1] += p[1]; acc[2] += p[2]; acc[3] += p[3]; cnt++;
                }
            if (!cnt) cnt = 1;
            unsigned char* d = s_sheet + ((size_t)(cy + y) * RSX_UI_SHEET_W + cx + x) * 4;
            const unsigned a = acc[3] / cnt;   /* over the panel's colour */
            d[0] = (unsigned char)((acc[0] / cnt) * a / 255 + 16 * (255 - a) / 255);
            d[1] = (unsigned char)((acc[1] / cnt) * a / 255 + 18 * (255 - a) / 255);
            d[2] = (unsigned char)((acc[2] / cnt) * a / 255 + 26 * (255 - a) / 255);
            d[3] = 255;
        }
    }
    s_tr.has_icon[id] = 1;
    SDL_MemoryBarrierRelease();
    s_sheet_gen++;
    UNLOCK();
}

static uint32_t tr_grade_color(int g)
{
    return g == 1 ? rgba(186, 214, 240, 255) : g == 2 ? rgba(240, 192, 64, 255)
         : g == 3 ? rgba(200, 204, 214, 255) : rgba(212, 132, 62, 255);
}
static const char* tr_grade_name(int g)
{
    return g == 1 ? "Platinum" : g == 2 ? "Gold" : g == 3 ? "Silver" : g == 4 ? "Bronze" : "";
}

/* A trophy's icon at (x, y), side s; dimmed while locked. Under the lock. */
static void tr_icon(ui_out* o, int i, float x, float y, float s, int locked, int show)
{
    const rsx_ui_font* f = o->f;
    const int id = s_tr.t[i].id;
    if (show && id >= 0 && id < RSX_UI_TROPHY_MAX && s_tr.has_icon[id]) {
        const int C = RSX_UI_TROPHY_CELL, cols = RSX_UI_SHEET_W / C;
        const float ax = (float)((id % cols) * C), ay = (float)(f->atlas_h + RSX_UI_TROPHY_SHEET_Y + (id / cols) * C);
        quad(o, x, y, x + s, y + s, (ax + 0.5f) / o->aw, (ay + 0.5f) / o->ah, (ax + C - 0.5f) / o->aw, (ay + C - 0.5f) / o->ah,
             locked ? rgba(95, 95, 105, 255) : rgba(255, 255, 255, 255));
    } else {
        rect(o, x, y, x + s, y + s, rgba(34, 38, 52, 255));
        const char* q = "?";
        text(o, x + (s - text_w(f, q)) * 0.5f, y + (s - (float)f->line_h) * 0.5f, q, rgba(150, 150, 165, 255));
    }
    rect(o, x, y + s - (float)f->px * 0.14f, x + s, y + s, tr_grade_color(s_tr.t[i].grade));   /* the grade, as a stripe */
}

/* The notice: top right, slides in, stays 5 s, fades. */
static void tr_popup(ui_out* o, int sw, int sh)
{
    (void)sh;
    const rsx_ui_font* f = o->f;
    const float px = (float)f->px, lh = (float)f->line_h;
    LOCK();
    if (!s_tr.pop_n) { UNLOCK(); return; }
    const unsigned long long t = now_ms();
    if (!s_tr.pop_t0) s_tr.pop_t0 = t;
    const unsigned long long age = t - s_tr.pop_t0;
    const unsigned long long life = 5600;
    if (age >= life) {   /* the next one */
        for (int k = 1; k < s_tr.pop_n; k++) s_tr.pop[k - 1] = s_tr.pop[k];
        s_tr.pop_n = s_tr.pop_n - 1;
        s_tr.pop_t0 = s_tr.pop_n ? t : 0;
        UNLOCK();
        return;
    }
    const int i = s_tr.pop[0];
    const rsx_trophy* tr = &s_tr.t[i];
    char head[64], name[160];
    snprintf(head, sizeof head, "%s trophy unlocked", tr_grade_name(tr->grade));
    const float isz = lh * 2.3f, pad = px * 0.6f;
    float tw = text_w(f, head);
    const float maxw = (float)sw * 0.42f;
    fit_text(f, tr->name, maxw, name, sizeof name);
    if (text_w(f, name) > tw) tw = text_w(f, name);
    const float pw = pad + isz + pad + tw + pad * 1.4f, ph = isz + pad * 2.0f;
    float slide = 0.0f, alpha = 1.0f;
    if (age < 280) { const float k = 1.0f - (float)age / 280.0f; slide = k * k * (pw + px); }
    if (age > life - 450) alpha = (float)(life - age) / 450.0f;
    const float x1 = (float)sw - px * 0.8f + slide, x0 = x1 - pw, y0 = px * 0.8f;
    const int a = (int)(alpha * 255.0f);
    rect(o, x0, y0, x1, y0 + ph, rgba(16, 18, 26, (int)(alpha * 236.0f)));
    rect(o, x0, y0, x0 + px * 0.16f, y0 + ph, (tr_grade_color(tr->grade) & 0x00FFFFFFu) | ((uint32_t)a << 24));
    {   /* the icon, faded with the panel */
        const int id = tr->id;
        if (id >= 0 && id < RSX_UI_TROPHY_MAX && s_tr.has_icon[id]) {
            const int C = RSX_UI_TROPHY_CELL, cols = RSX_UI_SHEET_W / C;
            const float ax = (float)((id % cols) * C), ay = (float)(f->atlas_h + RSX_UI_TROPHY_SHEET_Y + (id / cols) * C);
            quad(o, x0 + pad, y0 + pad, x0 + pad + isz, y0 + pad + isz, (ax + 0.5f) / o->aw, (ay + 0.5f) / o->ah,
                 (ax + C - 0.5f) / o->aw, (ay + C - 0.5f) / o->ah, rgba(255, 255, 255, a));
        } else rect(o, x0 + pad, y0 + pad, x0 + pad + isz, y0 + pad + isz, (tr_grade_color(tr->grade) & 0x00FFFFFFu) | ((uint32_t)a << 24));
    }
    const float tx = x0 + pad + isz + pad;
    const float ty = y0 + pad + (isz - lh * 2.0f) * 0.5f;
    text(o, tx, ty, head, (tr_grade_color(tr->grade) & 0x00FFFFFFu) | ((uint32_t)a << 24));
    text(o, tx, ty + lh, name, rgba(240, 240, 245, a));
    UNLOCK();
}

/* display_check's notice: top centre (the FPS counter takes the left, trophies the right), 12 s, fades. */
static void note_popup(ui_out* o, int sw, int sh)
{
    (void)sh;
    if (!s_note.on) return;
    const rsx_ui_font* f = o->f;
    const float px = (float)f->px, lh = (float)f->line_h;
    LOCK();
    const unsigned long long t = now_ms();
    if (!s_note.t0) s_note.t0 = t;
    const unsigned long long age = t - s_note.t0, life = 12000;
    if (age >= life) { s_note.on = 0; UNLOCK(); return; }
    const float pad = px * 0.6f, maxw = (float)sw * 0.6f;
    char l1[160], l2[160];
    fit_text(f, s_note.l1, maxw, l1, sizeof l1);
    fit_text(f, s_note.l2, maxw, l2, sizeof l2);
    float tw = text_w(f, s_note.head);
    if (text_w(f, l1) > tw) tw = text_w(f, l1);
    if (text_w(f, l2) > tw) tw = text_w(f, l2);
    const float pw = pad * 2.4f + tw, ph = lh * 3.0f + pad * 2.0f;
    float alpha = 1.0f;
    if (age > life - 600) alpha = (float)(life - age) / 600.0f;
    const int a = (int)(alpha * 255.0f);
    const float x0 = ((float)sw - pw) * 0.5f, y0 = px * 0.8f;
    rect(o, x0, y0, x0 + pw, y0 + ph, rgba(16, 18, 26, (int)(alpha * 236.0f)));
    rect(o, x0, y0, x0 + px * 0.16f, y0 + ph, rgba(242, 140, 40, a));
    text(o, x0 + pad * 1.4f, y0 + pad, s_note.head, rgba(242, 140, 40, a));
    text(o, x0 + pad * 1.4f, y0 + pad + lh, l1, rgba(240, 240, 245, a));
    text(o, x0 + pad * 1.4f, y0 + pad + lh * 2.0f, l2, rgba(200, 200, 210, a));
    UNLOCK();
}

/* The Trophies page, in the menu's content area [x0, x1) x [y, y1). */
static void tr_page(ui_out* o, float x0, float x1, float y, float y1, float pad)
{
    const rsx_ui_font* f = o->f;
    const float px = (float)f->px, lh = (float)f->line_h;
    const uint32_t white = rgba(235, 235, 240, 255), grey = rgba(150, 150, 160, 255), accent = rgba(242, 140, 40, 255);
    LOCK();
    const int n = s_tr.n;
    if (!n) {
        UNLOCK();
        text(o, x0 + pad, y + lh * 0.5f, "No trophy set: the disc's PS3_GAME\\TROPDIR is missing from the game folder.", grey);
        return;
    }
    int got = 0, all[5] = { 0 }, gotg[5] = { 0 }, pts = 0, pts_all = 0;
    static const int k_pts[5] = { 0, 180, 90, 30, 15 };   /* the console's weights for the progress */
    for (int i = 0; i < n; i++) {
        const int g = s_tr.t[i].grade >= 1 && s_tr.t[i].grade <= 4 ? s_tr.t[i].grade : 0;
        all[g]++; pts_all += g == 1 ? 0 : k_pts[g];
        if (s_tr.t[i].when) { got++; gotg[g]++; pts += g == 1 ? 0 : k_pts[g]; }
    }
    const int pct = pts_all ? pts * 100 / pts_all : got * 100 / n;
    char b[200];
    /* Title, count and progress */
    snprintf(b, sizeof b, "%d of %d unlocked   %d%%", got, n, pct);
    const float bw = text_w(f, b);
    char title[128]; fit_text(f, s_tr.title, x1 - x0 - pad * 3.0f - bw, title, sizeof title);
    text(o, x0 + pad, y, title, white);
    text(o, x1 - pad - bw, y, b, accent);
    y += lh * 1.15f;
    rect(o, x0 + pad, y, x1 - pad, y + px * 0.32f, rgba(40, 44, 58, 255));
    rect(o, x0 + pad, y, x0 + pad + (x1 - x0 - pad * 2.0f) * (float)pct / 100.0f, y + px * 0.32f, accent);
    y += px * 0.6f;
    {   /* per grade */
        float gx = x0 + pad;
        for (int g = 1; g <= 4; g++) {
            snprintf(b, sizeof b, "%s %d/%d", tr_grade_name(g), gotg[g], all[g]);
            rect(o, gx, y + lh * 0.3f, gx + px * 0.5f, y + lh * 0.3f + px * 0.5f, tr_grade_color(g));
            text(o, gx + px * 0.8f, y, b, grey);
            gx += px * 0.8f + text_w(f, b) + px * 1.6f;
        }
    }
    y += lh * 1.35f;
    /* The list */
    const float row_h = lh * 2.25f, isz = row_h - px * 0.45f;
    int vis = (int)((y1 - y) / row_h);
    if (vis < 1) vis = 1;
    s_tr.vis = vis;
    if (s_tr.sel >= n) s_tr.sel = n - 1;
    if (s_tr.top > s_tr.sel) s_tr.top = s_tr.sel;
    if (s_tr.sel >= s_tr.top + vis) s_tr.top = s_tr.sel - vis + 1;
    if (s_tr.top > n - vis) s_tr.top = n - vis > 0 ? n - vis : 0;
    for (int r = 0; r < vis && s_tr.top + r < n; r++) {
        const int i = s_tr.top + r;
        const rsx_trophy* t = &s_tr.t[i];
        const float ry = y + r * row_h;
        const int locked = !t->when, secret = locked && t->hidden && !s_tr.show_hidden;
        if (i == s_tr.sel) rect(o, x0 + pad * 0.5f, ry, x1 - pad * 0.5f - px * 0.6f, ry + row_h - px * 0.1f, rgba(242, 140, 40, 60));
        tr_icon(o, i, x0 + pad, ry + px * 0.18f, isz, locked, !secret);
        const float tx = x0 + pad + isz + px * 0.8f, right = x1 - pad - px * 0.6f;
        const char* gname = tr_grade_name(t->grade);
        const float gw = text_w(f, gname);
        char nm[160], dt[300], when[48];
        fit_text(f, secret ? "Hidden trophy" : t->name, right - tx - gw - px, nm, sizeof nm);
        text(o, tx, ry + px * 0.12f, nm, locked ? rgba(175, 175, 185, 255) : white);
        text(o, right - gw, ry + px * 0.12f, gname, tr_grade_color(t->grade));
        if (t->when > 1) {
            const time_t tt = (time_t)t->when;
            struct tm lt;
#ifdef _WIN32
            localtime_s(&lt, &tt);
#else
            localtime_r(&tt, &lt);
#endif
            strftime(when, sizeof when, "%Y-%m-%d", &lt);
        } else snprintf(when, sizeof when, "%s", locked ? "Locked" : "Unlocked");
        const float ww = text_w(f, when);
        fit_text(f, secret ? "Its details show once it is unlocked." : t->detail, right - tx - ww - px, dt, sizeof dt);
        text(o, tx, ry + px * 0.12f + lh, dt, grey);
        text(o, right - ww, ry + px * 0.12f + lh, when, locked ? rgba(110, 110, 120, 255) : accent);
    }
    if (n > vis) {   /* scroll bar */
        const float sx = x1 - pad * 0.5f - px * 0.35f, h = y1 - y;
        rect(o, sx, y, sx + px * 0.25f, y1, rgba(40, 44, 58, 255));
        rect(o, sx, y + h * (float)s_tr.top / (float)n, sx + px * 0.25f, y + h * (float)(s_tr.top + vis) / (float)n, accent);
    }
    UNLOCK();
}

#include "rsx_perf_graph.h"

int rsx_host_ui_build(const rsx_ui_font* f, int sw, int sh, rsx_ui_vtx* out, int cap)
{
    if (!f || !f->pixels || sw <= 0 || sh <= 0) return 0;
    ui_out o = { out, 0, cap, f, 1.0f, 1.0f };
    { int aw, ah; rsx_host_ui_atlas_size(f, &aw, &ah); o.aw = (float)aw; o.ah = (float)ah; }
    rsx_host_options opt; rsx_host_ui_options(&opt);
    const float px = (float)f->px, lh = (float)f->line_h;

    if (sv_up()) { sv_build(&o, sw, sh); return o.n; }
    /* Photo mode: its panel alone -- no FPS counter or notices over the shot. */
    if (rsx_photo_active()) { hit_scale(); return rsx_photo_build(f, o.aw, o.ah, sw, sh, out, cap, 0); }
    if (!s_open) md_build(&o, sw, sh, opt.fps);   /* first: the FPS counter and the notices stay on top */
    if (opt.fps && !s_open) racit_perf_overlay(&o, f);
    if (!s_open) { tr_popup(&o, sw, sh); note_popup(&o, sw, sh);
                   o.n += rsx_photo_build(f, o.aw, o.ah, sw, sh, out + o.n, cap - o.n, 0);   /* its notices */
                   return o.n; }

    /* Dim the game, then a centred panel. */
    rect(&o, 0, 0, (float)sw, (float)sh, rgba(0, 0, 0, 120));
    const char *ok = ui_btn(UB_OK), *back = ui_btn(UB_BACK), *page = ui_btn(UB_PAGE);
    char l1[128], l2[128];
#ifdef __ANDROID__
    if (tr_shown()) snprintf(l1, sizeof l1, "Up/Down  scroll     %s  %s the hidden trophies' details", ok, s_tr.show_hidden ? "hide" : "show");
    else snprintf(l1, sizeof l1, "Up/Down  choose     Left/Right  change     %s  select", ok);
    snprintf(l2, sizeof l2, "%s / tap a tab  page     %s  close", page, back);
#else
    const int kbm_row = s_sel >= 0 && s_sel < N_ROWS && (k_rows[s_sel].id == R_KBM || k_rows[s_sel].id == R_MSENS || k_rows[s_sel].id == R_MINV);
    if (tr_shown()) snprintf(l1, sizeof l1, "Up/Down  scroll     Enter / %s  %s the hidden trophies' details", ok, s_tr.show_hidden ? "hide" : "show");
    else if (kbm_row) snprintf(l1, sizeof l1, "%s", "Click in the game to turn the camera with the mouse; F1 opens this menu");
    else snprintf(l1, sizeof l1, "Up/Down  choose     Left/Right  change     Enter / %s  select", ok);
    snprintf(l2, sizeof l2, "Tab / %s  page     Esc / %s  close     F11  fullscreen", page, back);
#endif
    /* Spacing, in lines; squeezed (never the text) when the screen is short. */
    float row_k = 1.30f, head_k = 1.45f, title_k = 1.9f, foot_k = 2.6f;
    const float pad = px * 1.1f;
    float units = title_k + foot_k;
    units += rows_height(head_k, row_k);   /* the longest page: switching pages does not move the panel */
    const float avail = (float)sh * 0.96f - pad * 1.5f;
    if (units * lh > avail) {
        const float k = avail / (units * lh) < 0.78f ? 0.78f : avail / (units * lh);
        row_k *= k; head_k *= k; title_k *= k; foot_k *= k;
    }
    const float row_h = lh * row_k, head_h = lh * head_k;
    const float content_h = rows_height(head_h, row_h);
    const float title_h = lh * title_k, foot_h = lh * foot_k;
    float pw = px * 30.0f;
    { const float need = (text_w(f, l1) > text_w(f, l2) ? text_w(f, l1) : text_w(f, l2)) + pad * 2.0f;
      if (pw < need) pw = need; }
    if (tr_shown()) {   /* both footers of the Trophies page: the panel stays put when it changes */
        for (int k = 0; k < 2; k++) {
            char both[128];
            snprintf(both, sizeof both, "Up/Down  scroll     Enter / %s  %s the hidden trophies' details", ok, k ? "hide" : "show");
            if (pw < text_w(f, both) + pad * 2.0f) pw = text_w(f, both) + pad * 2.0f;
        }
    }
    {   /* the title and every page tab */
        float need = pad * 2.0f + text_w(f, "Settings") + px * 1.6f;
        for (int k = 0; k < N_PAGES; k++) need += text_w(f, k_page_names[k]) + px * 1.4f;
        if (pw < need) pw = need;
    }
    if (pw > sw * 0.96f) pw = sw * 0.96f;
    const float ph = pad + title_h + content_h + foot_h + pad * 0.5f;
    const float x0 = ((float)sw - pw) * 0.5f, y0 = ((float)sh - ph) * 0.5f, x1 = x0 + pw;
    rect(&o, x0, y0, x1, y0 + ph, rgba(16, 18, 26, 236));
    rect(&o, x0, y0, x1, y0 + px * 0.18f, rgba(242, 140, 40, 255));            /* accent bar */
    text(&o, x0 + pad, y0 + pad * 0.6f, "Settings", rgba(255, 178, 80, 255));
    {   /* the page tabs */
        const char* const* tabs = k_page_names;
        float tx = x0 + pad + text_w(f, "Settings") + px * 1.6f;
        const float ty = y0 + pad * 0.6f;
        LOCK(); s_hit.ty0 = (int)(ty - px * 0.2f); s_hit.ty1 = (int)(ty + lh + px * 0.2f); UNLOCK();
        for (int k = 0; k < N_PAGES; k++) {
            const float tw = text_w(f, tabs[k]);
            if (k == s_page) {
                rect(&o, tx - px * 0.4f, ty - px * 0.15f, tx + tw + px * 0.4f, ty + lh + px * 0.05f, rgba(242, 140, 40, 230));
                text(&o, tx, ty, tabs[k], rgba(20, 16, 10, 255));
            } else text(&o, tx, ty, tabs[k], rgba(200, 200, 210, 255));
            LOCK(); s_hit.tx0[k] = (int)(tx - px * 0.4f); s_hit.tx1[k] = (int)(tx + tw + px * 0.4f); UNLOCK();
            tx += tw + px * 1.4f;
        }
        const char* sub = "Changes apply at once and are saved";
        if (tx + text_w(f, sub) < x1 - pad)
            text(&o, x1 - pad - text_w(f, sub), y0 + pad * 0.6f, sub, rgba(150, 150, 160, 255));
    }

    float y = y0 + pad + title_h;
    const float foot_y = y + content_h;   /* the footer stays put on a shorter page */
    LOCK(); s_hit.x0 = (int)x0; s_hit.x1 = (int)x1; s_hit.n = tr_shown() ? 0 : N_ROWS; UNLOCK();
    if (tr_shown()) tr_page(&o, x0, x1, y, foot_y - lh * 0.3f, pad);
    char val[96];
    for (int i = 0; i < N_ROWS && !tr_shown(); i++) {
        const int kind = k_rows[i].kind;
        const float h = kind == K_HEAD ? head_h : kind == K_GAP ? row_h * 0.5f : row_h;
        LOCK(); if (i < 32) { s_hit.y0[i] = (int)y; s_hit.y1[i] = (int)(y + h); } UNLOCK();
        if (kind == K_HEAD) {
            text(&o, x0 + pad, y + (h - lh) * 0.75f, k_rows[i].label, rgba(242, 140, 40, 255));
            rect(&o, x0 + pad, y + h - px * 0.12f, x1 - pad, y + h - px * 0.06f, rgba(242, 140, 40, 90));
        } else if (kind != K_GAP) {
            const int en = row_enabled(i, &opt), sel = (i == s_sel);
            const float ty = y + (h - lh) * 0.5f;
            if (sel) rect(&o, x0 + pad * 0.5f, y + px * 0.06f, x1 - pad * 0.5f, y + h - px * 0.06f, rgba(242, 140, 40, 230));
            const uint32_t lc = sel ? rgba(20, 16, 10, 255) : en ? rgba(235, 235, 240, 255) : rgba(110, 110, 120, 255);
            const uint32_t vc = sel ? rgba(20, 16, 10, 255) : en ? rgba(255, 205, 140, 255) : rgba(110, 110, 120, 255);
            text(&o, x0 + pad, ty, k_rows[i].label, lc);
            value_text(k_rows[i].id, &opt, val, sizeof val);
            if (val[0]) {
                float vw = text_w(f, val), vx = x1 - pad - vw;
                if (kind == K_OPT && sel) {
                    const float aw = text_w(f, ">");
                    text(&o, x1 - pad - aw, ty, ">", vc);
                    vx -= aw + px * 0.6f;
                    text(&o, vx - px * 0.6f - text_w(f, "<"), ty, "<", vc);
                }
                text(&o, vx, ty, val, vc);
            }
        }
        y += h;
    }
    text(&o, x0 + (pw - text_w(f, l1)) * 0.5f, foot_y + foot_h * 0.17f, l1, rgba(150, 150, 160, 255));
    text(&o, x0 + (pw - text_w(f, l2)) * 0.5f, foot_y + foot_h * 0.17f + lh, l2, rgba(150, 150, 160, 255));

    hit_scale();
    tr_popup(&o, sw, sh);
    note_popup(&o, sw, sh);
    return o.n;
}

/* ---------------------------------------------------------------------------
 * Test hook (RACACIT_UI_FILE)
 * -------------------------------------------------------------------------*/
static char s_shot_req[512];
/* "burst <n> <dir>": the next n presented frames, <dir>/b<k>_<host us>_<flip>.ppm
 * (host microseconds at the present, the game's flip count) -- how far a moving
 * object travels from one frame to the next. */
static char s_burst_dir[480];
static int s_burst_n, s_burst_k;

int rsx_host_ui_take_shot(char* out, int n)
{
    LOCK();
    int r = s_shot_req[0] != 0;
    if (r) { snprintf(out, (size_t)n, "%s", s_shot_req); s_shot_req[0] = 0; }
    else if (s_burst_n > 0) {
        extern unsigned long long ps3_qpc_us(void);
        extern unsigned cellGcm_flip_request_count(void);
        snprintf(out, (size_t)n, "%s/b%04d_%llu_%u.ppm", s_burst_dir, s_burst_k++, ps3_qpc_us(), cellGcm_flip_request_count());
        s_burst_n--; r = 1;
    }
    UNLOCK();
    return r;
}

static volatile int s_menu_req;
void rsx_host_ui_request_menu(void) { s_menu_req = 1; }

void rsx_host_ui_poll_script(void)
{
    if (s_menu_req) { s_menu_req = 0; if (!s_open) { s_menu_src = "Select held"; open_menu(1); } }
    rsx_photo_pump();
    static const char* path = (const char*)-1;
    if (path == (const char*)-1) path = getenv("RACACIT_UI_FILE");
    if (!path || !*path) return;
    static unsigned long long next;
    const unsigned long long t = now_ms();
    if (t < next) return;
    next = t + 50;
    FILE* f = fopen(path, "rb");
    if (!f) return;
    char first[600] = "", rest[8192]; size_t nrest = 0;
    if (!fgets(first, sizeof first, f)) first[0] = 0;
    nrest = fread(rest, 1, sizeof rest - 1, f);
    fclose(f);
    if (!first[0]) return;
    if ((f = fopen(path, "wb"))) { fwrite(rest, 1, nrest, f); fclose(f); }
    char cmd[16] = "", arg[580] = "";
    if (sscanf(first, "%15s %579[^\r\n]", cmd, arg) < 1) return;
    SDL_Event e; memset(&e, 0, sizeof e);
    if (!strcmp(cmd, "key")) {
        static const struct { const char* n; SDL_Keycode k; } keys[] = {
            { "F1", SDLK_F1 }, { "F11", SDLK_F11 }, { "ESC", SDLK_ESCAPE }, { "UP", SDLK_UP }, { "DOWN", SDLK_DOWN },
            { "LEFT", SDLK_LEFT }, { "RIGHT", SDLK_RIGHT }, { "ENTER", SDLK_RETURN }, { "TAB", SDLK_TAB },
            { "PGUP", SDLK_PAGEUP }, { "PGDN", SDLK_PAGEDOWN },
            { "F2", SDLK_F2 }, { "P", SDLK_p }, { "H", SDLK_h }, { "R", SDLK_r } };   /* photo mode */
        for (int i = 0; i < N_OF(keys); i++)
            if (!strcmp(arg, keys[i].n)) { e.type = SDL_KEYDOWN; e.key.keysym.sym = keys[i].k; rsx_host_ui_event(&e); }
    } else if (!strcmp(cmd, "pad")) {
        static const struct { const char* n; int b; } pads[] = {
            { "GUIDE", SDL_CONTROLLER_BUTTON_GUIDE }, { "A", SDL_CONTROLLER_BUTTON_A }, { "B", SDL_CONTROLLER_BUTTON_B },
            { "Y", SDL_CONTROLLER_BUTTON_Y }, { "X", SDL_CONTROLLER_BUTTON_X },
            { "START", SDL_CONTROLLER_BUTTON_START }, { "UP", SDL_CONTROLLER_BUTTON_DPAD_UP },
            { "DOWN", SDL_CONTROLLER_BUTTON_DPAD_DOWN }, { "LEFT", SDL_CONTROLLER_BUTTON_DPAD_LEFT },
            { "RIGHT", SDL_CONTROLLER_BUTTON_DPAD_RIGHT }, { "LB", SDL_CONTROLLER_BUTTON_LEFTSHOULDER },
            { "RB", SDL_CONTROLLER_BUTTON_RIGHTSHOULDER } };
        for (int i = 0; i < N_OF(pads); i++)
            if (!strcmp(arg, pads[i].n)) { e.type = SDL_CONTROLLERBUTTONDOWN; e.cbutton.which = -1;
                                           e.cbutton.button = (Uint8)pads[i].b; rsx_host_ui_event(&e); }
    } else if (!strcmp(cmd, "shot")) {
        LOCK(); snprintf(s_shot_req, sizeof s_shot_req, "%s", arg); UNLOCK();
    } else if (!strcmp(cmd, "burst")) {
        int bn = 0; char dir[480] = "";
        if (sscanf(arg, "%d %479s", &bn, dir) == 2) { LOCK(); snprintf(s_burst_dir, sizeof s_burst_dir, "%s", dir); s_burst_n = bn; s_burst_k = 0; UNLOCK(); }
    } else if (!strcmp(cmd, "hold")) {
        /* "hold <ms> <key>": a key (SDL name) or Mouse1-5 held for the game. */
        int ms = 0, nn = 0;
        if (sscanf(arg, "%d %n", &ms, &nn) >= 1 && arg[nn]) {
            const char* name = arg + nn;
            int key = -1;
            if (!SDL_strncasecmp(name, "Mouse", 5) && name[5] >= '1' && name[5] <= '5' && !name[6]) key = 512 + (name[5] - '0');
            else { const SDL_Scancode sc = SDL_GetScancodeFromName(name); if (sc != SDL_SCANCODE_UNKNOWN) key = (int)sc; }
            if (key >= 0) {
                LOCK();
                int slot = 0;
                for (int i = 0; i < TEST_KEYS; i++) if (!s_tkey[i].until || s_tkey[i].key == key) { slot = i; break; }
                s_tkey[slot].key = key; s_tkey[slot].until = t + (unsigned long long)(ms > 0 ? ms : 1);
                s_tkey_n++;
                UNLOCK();
            } else fprintf(stderr, "[ui script] hold: unknown key \"%s\"%c", name, 10);
        }
    } else if (!strcmp(cmd, "mouse")) {
        /* "mouse <dx> <dy>": camera motion as from a captured mouse. */
        int dx = 0, dy = 0;
        if (sscanf(arg, "%d %d", &dx, &dy) == 2) { LOCK(); s_mdx += dx; s_mdy += dy; s_mtest = 1; UNLOCK(); }
    } else if (!strcmp(cmd, "msaa")) {
        /* "msaa on|off": RACACIT_MSAA for this session, not saved -- before and
         * after at one spot. */
        __atomic_store_n(&g_racacit_msaa, !strcmp(arg, "on") || !strcmp(arg, "1"), __ATOMIC_RELAXED);
    } else if (!strcmp(cmd, "wait")) {
        next = t + (unsigned long long)atoi(arg);
    } else if (!strcmp(cmd, "dialog")) {
        /* "dialog <type, hex> <text>": a message dialog as the title opens one (no callback). */
        extern int cellMsgDialog_test_open(unsigned type, const char* text);
        unsigned type = 0; int nn = 0;
        if (sscanf(arg, "%x %n", &type, &nn) >= 1) cellMsgDialog_test_open(type, arg + nn);
    }
}

#else  /* no SDL: options from the environment only, no menu */

static rsx_host_options s_opt;
void rsx_host_ui_load_options(void)
{
    s_opt.res_scale = 1.0f; s_opt.keep_aspect = 1; s_opt.discord = 1;
    { const char* v = getenv("RACACIT_DS_SPEAKER"); s_opt.ds_speaker = !(v && *v == '0'); }
    { const char* v = getenv("RACACIT_DS_SPK_VOL"); int p = v && *v ? atoi(v) : 49; s_opt.ds_volume = p < 0 ? 0 : p > 100 ? 100 : p; }
    { const char* v = getenv("RACACIT_DS_HAPTIC_VOL"); int p = v && *v ? atoi(v) : 50; s_opt.ds_haptic_vol = p < 0 ? 0 : p > 100 ? 100 : p; }
    { const char* v = getenv("RACACIT_DS_RUMBLE"); int p = v && *v ? atoi(v) : 100; s_opt.ds_rumble = p < 0 ? 0 : p > 100 ? 100 : p; }
    { const char* v = getenv("RACACIT_DS_HAPTICS"); s_opt.ds_haptics = !(v && *v == '0'); }
    { const char* v = getenv("RACACIT_DS_TRIGGERS"); s_opt.ds_triggers = !(v && *v == '0'); }
    { const char* v = getenv("RACACIT_DS_TRIG_STR"); int p = v && *v ? atoi(v) : 100; s_opt.ds_trig_str = p < 10 ? 10 : p > 100 ? 100 : p; }
    { const char* v = getenv("RACACIT_DS_SWAP"); s_opt.ds_swap = !(v && *v == '0'); }
    { const char* v = getenv("RACACIT_DS_LIGHT"); s_opt.ds_lightbar = !(v && *v == '0'); }
    { const char* v = getenv("RACACIT_DS_MOTION"); s_opt.ds_motion = !(v && *v == '0'); }
    { const char* v = getenv("RACACIT_SWAP_SHOULDERS"); s_opt.shoulder_swap = v && *v == '1'; }
    { const char* v = getenv("RACACIT_DUALSENSE_PLUS"); s_opt.ds_plus = v && *v == '1'; }
    { const char* v = getenv("RACACIT_KBM"); s_opt.kbm = !(v && *v == '0'); }
    { const char* v = getenv("RACACIT_MOUSE_SENS"); s_opt.mouse_sens = v && atof(v) > 0.0 ? (int)(atof(v) * 100.0 + 0.5) : 100; }
    { const char* v = getenv("RACACIT_MOUSE_INVERT_Y"); s_opt.mouse_invert = v && *v == '1'; }
    { const char* v = getenv("RACACIT_FOV"); int p = v && *v ? atoi(v) : 100; s_opt.fov = p < 75 ? 75 : p > 150 ? 150 : p; }
    { const char* v = getenv("RACACIT_CAM_DIST"); int p = v && *v ? atoi(v) : 100; s_opt.cam_dist = p < 50 ? 50 : p > 200 ? 200 : p; }
}
void rsx_host_ui_options(rsx_host_options* out)
{
    *out = s_opt;
    if (!out->ds_plus) out->ds_speaker = out->ds_haptics = out->ds_triggers = out->ds_swap = out->ds_lightbar = out->ds_motion = 0;
}
void rsx_host_ui_attach(struct SDL_Window* w, float a, float r) { (void)w; (void)a; (void)r; }
void rsx_host_ui_initial_window(int* w, int* h, unsigned* f) { *w = 1280; *h = 720; *f = 0; }
int  rsx_host_ui_event(const union SDL_Event* e) { (void)e; return 0; }
int  rsx_host_ui_capturing(void) { return 0; }
int  rsx_host_ui_pumps_events(void) { return 0; }
void rsx_host_ui_request_menu(void) {}
void rsx_host_ui_photo_opened(int open) { (void)open; }
void rsx_host_ui_set_cheats(const rsx_cheat_api* api) { (void)api; }
int  rsx_host_ui_visible(void) { return 0; }
void rsx_host_ui_on_present(void) {}
int  rsx_host_ui_font_for(rsx_ui_font* f, int w, int h) { (void)f; (void)w; (void)h; return 0; }
int  rsx_host_ui_build(const rsx_ui_font* f, int sw, int sh, rsx_ui_vtx* out, int cap)
{ (void)f; (void)sw; (void)sh; (void)out; (void)cap; return 0; }
void rsx_host_ui_poll_script(void) {}
int  rsx_host_ui_take_shot(char* out, int n) { (void)out; (void)n; return 0; }
int  rsx_host_ui_save_pick(int s, rsx_save_entry* e, int n, int a, int i, int (*d)(const char*))
{ (void)s; (void)e; (void)n; (void)a; (void)i; (void)d; return RSX_SAVE_PICK_UNAVAILABLE; }
int  rsx_host_ui_modal(void) { return 0; }
int  rsx_host_ui_msg_open(unsigned type, const char* text, int ask) { (void)type; (void)text; (void)ask; return 0; }
int  rsx_host_ui_msg_answer(int id, int* button) { (void)id; (void)button; return 0; }
void rsx_host_ui_msg_close(int id) { (void)id; }
void rsx_host_ui_msg_progress(int id, int bar, int percent, const char* msg) { (void)id; (void)bar; (void)percent; (void)msg; }
volatile int g_racacit_kbm_on;
int  rsx_host_ui_mouse_take(int* dx, int* dy, int* wheel, unsigned* buttons) { *dx = *dy = *wheel = 0; *buttons = 0; return 0; }
int  rsx_host_ui_test_key(int key) { (void)key; return 0; }
unsigned rsx_host_ui_sheet(unsigned char* out) { (void)out; return 0; }
void rsx_host_ui_atlas_size(const rsx_ui_font* f, int* w, int* h) { *w = f->atlas_w; *h = f->atlas_h; }
void rsx_host_ui_trophy_set(const char* t, const rsx_trophy* tr, int n) { (void)t; (void)tr; (void)n; }
void rsx_host_ui_trophy_unlocked(int id, long long when, int notify) { (void)id; (void)when; (void)notify; }
void rsx_host_ui_trophy_icon(int id, const unsigned char* px, int w, int h) { (void)id; (void)px; (void)w; (void)h; }

#endif
