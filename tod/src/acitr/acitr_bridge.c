/*
 * Tools of Destruction on Android: A Crack in Time's Android renderer under ToD's runtime (2026-12-13).
 *
 * What is here:
 *   - tod_acitr_on(): RSX_RENDERER=acit|tod (Android default acit: ToD's own Android renderer drops draws and
 *     draws characters black,.
 *   - acitr_route_*: what ToD's draw engine, Vulkan engine and cellGcmSys.c hand over when it is on
 *     (ps3recomp/libs/video/rsx_acitr_route.h), turned into this renderer's calls, plus ToD's per-frame
 *     bookkeeping its own engine did at each present (frame counters, the draws of the frame).
 *   - the names this renderer takes from A Crack in Time's runtime, acitr_-prefixed: forwarded to ToD's
 *     runtime where it has them, written here where it does not (A Crack in Time's in-game Settings menu,
 *     photo mode are not used: ToD has its own options and photo mode is Windows-only; the touch controls
 *     are libs/input/touch_controls.c, fed by src/android/tod_touch.cpp).
 *
 * Compiled like the rest of src/acitr/ (acitr_names.h force-included), so A Crack in Time's headers declare
 * the prefixed names; each name forwarded to ToD's runtime is #undef'd right before its forwarder.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sched.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#endif
#include <SDL2/SDL.h>
#include "libs/video/rsx_draw_engine.h"
#include "libs/video/rsx_vulkan_backend.h"
#include "libs/video/rsx_host_ui.h"
#include "libs/video/rsx_photo.h"
#include "libs/input/touch_controls.h"
#include "../../ps3recomp/libs/video/rsx_acitr_route.h"

/* ---- the switch ---- */

static int s_on = -1;
int tod_acitr_on(void)
{
    if (s_on < 0) {
        const char* e = getenv("RSX_RENDERER");
#ifdef __ANDROID__
        s_on = !(e && (!strcmp(e, "tod") || !strcmp(e, "0")));
#else
        s_on = e && !strcmp(e, "acit");
#endif
        fprintf(stderr, "[acitr] renderer: %s (RSX_RENDERER=%s)\n",
                s_on ? "A Crack in Time's Android renderer" : "Tools of Destruction's own", e ? e : "unset");
    }
    return s_on;
}

/* ---- ToD's settings as A Crack in Time's host options ----
 * Its backend reads rsx_host_ui_options() for the present (vsync, aspect, upscale), texture filtering and the
 * start-time choices (internal resolution, texture quality, MSAA). ToD's own settings: RSX_VSYNC, RSX_SCALE,
 * RSX_ANISO / g_rsx_aniso (its Options page), applied at the pump when g_rsx_display_reload is raised. */
static rsx_host_options s_opt;
static int s_opt_ready;

#ifdef __ANDROID__
extern int g_rsx_aniso;                  /* rsx_vulkan_engine.c (Android): the Options page's filtering */
#endif
extern volatile int g_rsx_display_reload;   /* rsx_draw_engine.c: the Options page changed display rows */

static int env_int(const char* name, int dflt)
{
    const char* e = getenv(name);
    return (e && *e) ? atoi(e) : dflt;
}

static void opt_vsync_aniso(void)
{
    const char* v = getenv("RSX_VSYNC");
    s_opt.vsync = (v && *v == '1') ? RSX_UI_VSYNC_FIFO : RSX_UI_VSYNC_MAILBOX;   /* unset: A Crack in Time's default */
#ifdef __ANDROID__
    s_opt.aniso = g_rsx_aniso > 0 ? g_rsx_aniso : env_int("RSX_ANISO", 4);
#else
    s_opt.aniso = env_int("RSX_ANISO", 16);
#endif
}

static void opt_load(void)
{
    if (s_opt_ready) return;
    memset(&s_opt, 0, sizeof s_opt);
#ifdef __ANDROID__
    s_opt.display_mode = RSX_UI_DISPLAY_BORDERLESS;
#else
    s_opt.display_mode = RSX_UI_DISPLAY_WINDOWED;
#endif
    s_opt.keep_aspect = 1;
    s_opt.upscale = RSX_UI_UPSCALE_BILINEAR;
    { const char* s = getenv("RSX_SCALE"); const float k = (s && *s) ? (float)atof(s) : 1.0f;
      s_opt.res_scale = (k >= 0.5f && k <= 4.0f) ? k : 1.0f; }
    s_opt.trilinear = 1;
    s_opt.bloom = 1;
    s_opt.msaa = 0;              /* off on Android, as in A Crack in Time's APK */
    s_opt.present_pace = 0;      /* ToD's own flip pacer holds the frames (rsx_draw_engine.c rsx_flip_pace) */
    s_opt.tex_quality = 0;
    opt_vsync_aniso();
    s_opt.gen = 1;
    s_opt_ready = 1;
}

void rsx_host_ui_load_options(void) { opt_load(); }
void rsx_host_ui_options(rsx_host_options* out) { opt_load(); *out = s_opt; }
void rsx_host_ui_attach(struct SDL_Window* win, float max_aniso, float res_scale_active) { (void)win; (void)max_aniso; (void)res_scale_active; }
void rsx_host_ui_initial_window(int* w, int* h, unsigned* sdl_flags) { (void)w; (void)h; (void)sdl_flags; }
int  rsx_host_ui_event(const union SDL_Event* e) { (void)e; return 0; }
int  rsx_host_ui_visible(void) { return 0; }
void rsx_host_ui_on_present(void) { }
int  rsx_host_ui_font_for(rsx_ui_font* f, int screen_w, int screen_h) { (void)f; (void)screen_w; (void)screen_h; return 0; }
int  rsx_host_ui_build(const rsx_ui_font* f, int sw, int sh, rsx_ui_vtx* out, int cap) { (void)f; (void)sw; (void)sh; (void)out; (void)cap; return 0; }
unsigned rsx_host_ui_sheet(unsigned char* out) { (void)out; return 0; }
void rsx_host_ui_atlas_size(const rsx_ui_font* f, int* w, int* h) { (void)f; if (w) *w = 64; if (h) *h = 64; }
void rsx_host_ui_poll_script(void) { }
int  rsx_host_ui_take_shot(char* out, int n) { (void)out; (void)n; return 0; }

int  rsx_photo_enabled(void) { return 0; }
int  rsx_photo_active(void) { return 0; }
void rsx_photo_set_view(const int view[4], const int crop[4]) { (void)view; (void)crop; }
int  rsx_photo_pass(float par[24], int gw, int gh, int crop[4]) { (void)par; (void)gw; (void)gh; (void)crop; return 0; }
int  rsx_photo_take_request(void) { return 0; }
void rsx_photo_save(const unsigned char* rgba, int w, int h, int stride, const int crop[4]) { (void)rgba; (void)w; (void)h; (void)stride; (void)crop; }
int  rsx_photo_build(const rsx_ui_font* f, float atlas_w, float atlas_h, int sw, int sh, rsx_ui_vtx* out, int cap, int for_capture)
{ (void)f; (void)atlas_w; (void)atlas_h; (void)sw; (void)sh; (void)out; (void)cap; (void)for_capture; return 0; }

/* Touch controls (2026-12-19): libs/input/touch_controls.c is built in (the same file as A Crack in Time's); the
 * pad side is src/android/tod_touch.cpp. ToD on Android has no in-game settings menu, so nothing captures the touches
 * the way A Crack in Time's menu does. */
int  rsx_host_ui_capturing(void) { return 0; }

/* ---- A Crack in Time's runtime helpers ToD's runtime does not have ---- */

void ps3_samp_only_tid(unsigned long tid) { (void)tid; }               /* its sampling profiler */
void ps3_tl(char ev, uint32_t a, uint32_t b) { (void)ev; (void)a; (void)b; }   /* its timeline log */
int  racacit_few_cpus(void) { return 0; }
unsigned racacit_spin_count(unsigned legacy, unsigned ns) { (void)ns; return legacy; }
/* Its thresholds for the 40 fps cadence and the thermal limiter: neither exists in ToD. */
volatile int g_racacit_cadence40;
volatile unsigned g_racacit_thermal_period_us;

void ps3_yield(void)
{
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
}

/* The Vulkan backend's pipeline-build threads: named, and the background ones made nicer. A Crack in Time
 * also moves them onto its own core sets; ToD's CPU policy (src/android/tod_android.cpp) has none for them. */
void racacit_place_helper(const char* name, int background)
{
#if defined(__linux__)
    if (name) prctl(PR_SET_NAME, name, 0, 0, 0);
    if (background) setpriority(PRIO_PROCESS, (id_t)gettid(), 10);
#else
    (void)name; (void)background;
#endif
}

/* 2026-12-28 (the 0.6.1 renderer): a pipeline-build thread while a draw waits for its work: the mid cores alone (fast), else the
 * small ones too. The waiting thread's own core is idle then, and the picture stands until the build is done. */
void racacit_helper_cores(int tid, int fast)
{
#ifdef __ANDROID__
    extern void tod_helper_cores(int tid, int fast);   /* src/android/tod_cpus.cpp */
    tod_helper_cores(tid, fast);
#else
    (void)tid; (void)fast;
#endif
}

unsigned long long ps3_ms_now(void)
{
#ifdef _WIN32
    return (unsigned long long)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000ull + (unsigned long long)ts.tv_nsec / 1000000ull;
#endif
}

/* ---- forwarded to ToD's runtime ---- */

#undef cellGcmGetCurrentDisplayBufferId
u32 cellGcmGetCurrentDisplayBufferId(void);
u32 acitr_cellGcmGetCurrentDisplayBufferId(void) { return cellGcmGetCurrentDisplayBufferId(); }

#undef cellGcmResolveIO
u32 cellGcmResolveIO(u32 offset);
u32 acitr_cellGcmResolveIO(u32 offset) { return cellGcmResolveIO(offset); }
/* A Crack in Time's gcm_io_offset_to_ea is its IO table lookup, which is ToD's cellGcmResolveIO. */
u32 acitr_gcm_io_offset_to_ea(u32 io) { return cellGcmResolveIO(io); }

#undef cellGcmResolveLocated
u32 cellGcmResolveLocated(int local, u32 offset);
u32 acitr_cellGcmResolveLocated(int local, u32 offset) { return cellGcmResolveLocated(local, offset); }

#undef cellGcm_flip_request_count
u32 cellGcm_flip_request_count(void);
u32 acitr_cellGcm_flip_request_count(void) { return cellGcm_flip_request_count(); }

#undef cellGcm_display_buffer_info
int cellGcm_display_buffer_info(u32 id, u32* offset, u32* pitch, u32* width, u32* height);
int acitr_cellGcm_display_buffer_info(u32 id, u32* offset, u32* pitch, u32* width, u32* height)
{ return cellGcm_display_buffer_info(id, offset, pitch, width, height); }

/* ToD's walks its display buffers through rsx_draw_engine_set_display_buffer, which comes back here. */
#undef cellGcm_replay_display_buffers_to_engine
void cellGcm_replay_display_buffers_to_engine(void);
void acitr_cellGcm_replay_display_buffers_to_engine(void) { cellGcm_replay_display_buffers_to_engine(); }

#undef ps3_qpc_us
unsigned long long ps3_qpc_us(void);
unsigned long long acitr_ps3_qpc_us(void) { return ps3_qpc_us(); }

#undef ps3_ms
void ps3_ms(const char* key);
void acitr_ps3_ms(const char* key) { ps3_ms(key); }

/* A Crack in Time's renderer declares vm_write32(uint32_t, uint32_t), ToD's runtime defines it with a 64-bit
 * address: on arm64 a 32-bit argument's upper half is not defined, so the call goes through this. */
#undef vm_write32
void vm_write32(uint64_t addr, uint32_t v);
void acitr_vm_write32(uint32_t addr, uint32_t v) { vm_write32((uint64_t)addr, v); }

/* ---- the backend ---- */

static int s_active;

static void set_default(const char* name, const char* value)
{
    if (getenv(name)) return;
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 0);
#endif
}

int acitr_route_backend_init(uint32_t width, uint32_t height, const char* title)
{
    /* What A Crack in Time's game/main.cpp sets before its renderer starts, with ToD's cache folder. */
    set_default("PS3RECOMP_VK_GUEST_PROGRAMS", "1");
    set_default("PS3RECOMP_RSX_ENGINE", "dispatch");
    {   const char* hl = getenv("PS3RECOMP_VULKAN_HEADLESS");
        if (!hl || !*hl) hl = getenv("PS3RECOMP_D3D12_HEADLESS");
        const int headless = hl && *hl && *hl != '0';
        set_default("PS3RECOMP_VK_WINDOW", headless ? "0" : "1"); }
#ifdef __ANDROID__
    set_default("PS3RECOMP_VK_FULLSCREEN", "1");
#endif
    /* Its page-protection write watch is on (RACACIT_NO_WRITE_WATCH=1: off, everything hashed): ToD's runtime
     * brackets its kernel writes into guest memory and its own mprotect of guest pages (acitr_route_ww_*,
     * below), and vm_watch_init starts it before any guest thread runs. */
#ifdef _WIN32
    _mkdir("cache");
#else
    mkdir("cache", 0755);
#endif
    set_default("RSX_SHADER_CACHE", "cache/acitr_shadercache.bin");
    set_default("RSX_PIPELINE_CACHE", "cache/acitr_pipelinecache.bin");
    set_default("RSX_PIPELINE_LIST", "cache/acitr_pipelinelist.bin");
    set_default("RSX_PROGRAM_LIST", "cache/acitr_programlist.bin");
    opt_load();

    const int rc = rsx_vulkan_backend_init(width, height, title);
    s_active = rc == 0 && rsx_draw_engine_enabled();
    fprintf(stderr, "[acitr] A Crack in Time's renderer: %s (%ux%u, internal x%.2f, anisotropy %d, vsync mode %d)\n",
            s_active ? "up" : "FAILED", width, height, (double)s_opt.res_scale, s_opt.aniso, s_opt.vsync);
    if (!s_active) return -1;
    cellGcm_replay_display_buffers_to_engine();   /* any the title registered before the renderer came up */
    return 0;
}

void acitr_route_backend_shutdown(void)
{
    if (!s_active) return;
    rsx_vulkan_backend_shutdown();
    s_active = 0;
}

int acitr_route_backend_active(void) { return s_active; }

int acitr_route_pump(void)
{
    if (g_rsx_display_reload) {
        g_rsx_display_reload = 0;
        const int old_vsync = s_opt.vsync, old_aniso = s_opt.aniso;
        opt_vsync_aniso();
        if (s_opt.vsync != old_vsync) s_opt.swap_gen++;
        if (s_opt.aniso != old_aniso) s_opt.sampler_gen++;
        s_opt.gen++;
        fprintf(stderr, "[acitr] settings: vsync mode %d, anisotropy %d\n", s_opt.vsync, s_opt.aniso);
    }
    return rsx_vulkan_backend_pump_messages();
}

/* ---- the draw engine ---- */

int acitr_route_enabled(void) { return s_active && rsx_draw_engine_enabled(); }

int acitr_route_fifo_flip(uint32_t buffer_id);
/* The RSX driver's flip method: this renderer would present on it by itself (its sink_flip), without ToD's
 * pacing and frame counters; ToD's engine presented it as a FIFO flip, so does this. */
void acitr_route_method(uint32_t method, uint32_t arg)
{
    if ((method & 0xFFFCu) == 0xE944u) { acitr_route_fifo_flip(arg); return; }
    rsx_draw_engine_method(method, arg);
}

/* As A Crack in Time's FIFO walker hands packets over (cellGcmSys.c): a run of subchannel-0 methods in one
 * call, except the ones with effects of their own there (reference, semaphores, report), which go word by word. */
static int acitr_special(uint32_t m)
{
    return m > 0x1FFCu || m == 0x50u || m == 0x1A8u || m == 0x1800u || (m >= 0x1D6Cu && m <= 0x1D74u);
}

/* How many words of a run starting at method m come before its first special one (count if none): one
 * comparison per special method instead of one test per word. ToD's fast FIFO walker already leaves every
 * special method to its slow path, so its runs (~485,000 words a frame in Metropolis, most of them
 * transform constants) have none; the per-word test was ~5% of the render thread. */
static uint32_t acitr_plain_words(uint32_t m, uint32_t count, int incr)
{
    if (!incr) return acitr_special(m) ? 0u : count;
    if (m > 0x1FFCu) return 0u;
    static const uint32_t sp[] = { 0x50u, 0x1A8u, 0x1800u, 0x1D6Cu, 0x1D70u, 0x1D74u, 0x2000u };   /* ascending */
    const uint64_t end = (uint64_t)m + (uint64_t)count * 4u;
    for (unsigned k = 0; k < sizeof sp / sizeof sp[0]; k++)
        if (sp[k] >= m) return sp[k] < end ? (sp[k] - m) >> 2 : count;
    return count;
}

void acitr_route_method_run(uint32_t method, uint32_t count, int incr, const uint8_t* be)
{
    if (!count) return;
    if ((method >> 13) & 7u) {           /* another subchannel: one by one, the engine sorts them */
        for (uint32_t i = 0; i < count; i++) {
            const uint8_t* p = be + i * 4u;
            rsx_draw_engine_method(incr ? method + i * 4u : method,
                                   ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]);
        }
        return;
    }
    uint32_t i = 0;
    while (i < count) {
        const uint32_t mi = incr ? method + i * 4u : method;
        const uint32_t n = acitr_plain_words(mi, count - i, incr);
        if (n) rsx_draw_engine_methods(mi, be + i * 4u, n, incr);
        i += n;
        if (i < count) {
            const uint8_t* p = be + i * 4u;
            acitr_route_method(incr ? method + i * 4u : method,
                                   ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]);
            i++;
        }
    }
}

void acitr_route_set_display_buffer(uint32_t id, uint32_t location, uint32_t offset, uint32_t pitch,
                                    uint32_t width, uint32_t height)
{
    rsx_draw_engine_set_display_buffer(id, location, offset, pitch, width, height);
}

void acitr_route_flush(void) { rsx_draw_engine_flush(); }

/* ToD's engine at each present (rsx_draw_engine.c eng_present_impl / its end): the PPU's frame counter, the
 * present count the rest of the port reads (input, timers, audio, logs: g_rsx_engine_frame) and the frame's
 * draws (g_rsx_frame_draws). */
extern uint32_t g_rsx_engine_frame;
extern volatile uint32_t g_ppu_frame_counter;
extern volatile unsigned g_rsx_frame_draws;
static uint32_t s_frames;
static int s_fifo_flips;
void rsx_draw_engine_pace_flip(void);   /* ToD's rsx_draw_engine.c: its flip pacer (GCM_FLIP_PACE_HZ, 60 Hz) */

static void present(uint32_t buffer_id)
{
    { extern void dt_diag_report(unsigned); static unsigned n; dt_diag_report(++n); }   /* TOD_DT_DIAG: every present (0.3.8) */
    rsx_draw_engine_pace_flip();
    rsx_draw_engine_present_buffer(buffer_id);
    g_rsx_frame_draws = rsx_draw_engine_guest_draws();
    g_ppu_frame_counter = s_frames + 1u;
    s_frames++;
    g_rsx_engine_frame = s_frames;
}

/* A title that flips through its FIFO presents there, in order with its draws; the host clock's presents are
 * then ignored, as ToD's own engine does (eng_host_present_allowed: a late host present would show a later
 * frame's half-drawn buffer). */
void acitr_route_host_present(int has_id, uint32_t buffer_id)
{
    if (!s_active || s_fifo_flips) return;
    present(has_id ? (buffer_id & 7u) : (cellGcmGetCurrentDisplayBufferId() & 7u));
}

int acitr_route_fifo_flip(uint32_t buffer_id)
{
    if (!s_active) return 0;
    if (!s_fifo_flips++) fprintf(stderr, "[acitr] the title flips through its FIFO: host presents ignored from now on\n");
    present(buffer_id & 7u);
    return 1;
}

uint32_t acitr_route_guest_draws(void) { return rsx_draw_engine_guest_draws(); }
uint32_t acitr_route_readback_center(void) { return rsx_draw_engine_readback_center(); }

void acitr_route_set_guest_memory(void* reader, void* user)
{
    rsx_draw_engine_set_guest_memory((rsx_vertex_guest_ptr_fn)reader, user);
}

void rsx_draw_engine_seed_state(const u32* regs, u32 nregs, const u32* vp, u32 nvp,
                                const u32* constants, u32 nconst_words);   /* acitr_engine.c */
void acitr_route_seed_state(const uint32_t* regs, uint32_t nregs, const uint32_t* vp, uint32_t nvp,
                            const uint32_t* constants, uint32_t nconst_words)
{
    rsx_draw_engine_seed_state(regs, nregs, vp, nvp, constants, nconst_words);
}

/* ---- the 2D copy ---- */

int acitr_route_blit_pitched(uint32_t src_loc, uint32_t src_off, uint32_t src_pitch, uint32_t sx, uint32_t sy,
                             uint32_t sw, uint32_t sh, uint32_t dst_loc, uint32_t dst_off, uint32_t dst_pitch,
                             uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh)
{
    return rsx_draw_engine_blit_pitched(src_loc, src_off, src_pitch, sx, sy, sw, sh,
                                        dst_loc, dst_off, dst_pitch, dx, dy, dw, dh);
}

void acitr_route_guest_read(uint32_t location, uint32_t offset, uint32_t pitch, uint32_t w, uint32_t h)
{
    rsx_draw_engine_guest_read(location, offset, pitch, w, h);
}

void acitr_route_guest_wrote(uint32_t location, uint32_t offset, uint32_t pitch, uint32_t w, uint32_t h)
{
    rsx_draw_engine_guest_wrote(location, offset, pitch, w, h);
}

/* ---- the write watch (libs/video/rsx_writewatch.c) ---- */

#include "libs/video/rsx_writewatch.h"

/* vm_watch_init (ToD's runtime/platform/vm_watch.c, called by main once the guest space is mapped and the
 * vectored-handler shim has its SIGSEGV handler): the watch's SIGSEGV handler goes in front of the shim and
 * hands on every fault that is not one of its pages. Before any guest thread runs, so no kernel write into
 * guest memory can start unbracketed while the watch comes up. */
void acitr_route_ww_init(void)
{
    if (tod_acitr_on()) rsx_ww_on();
}

void acitr_route_ww_write_begin(const void* host, size_t len)
{
    if (tod_acitr_on()) rsx_ww_host_write_begin(host, len);
}

void acitr_route_ww_write_end(const void* host, size_t len)
{
    if (tod_acitr_on()) rsx_ww_host_write_end(host, len);
}

void acitr_route_ww_prot_begin(const void* host, size_t len)
{
    if (tod_acitr_on()) rsx_ww_prot_begin(host, len);
}

void acitr_route_ww_prot_end(const void* host, size_t len, int success)
{
    if (tod_acitr_on()) rsx_ww_prot_end(host, len, success);
}
