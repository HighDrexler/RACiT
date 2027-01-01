/* The end of every frame, on the main game thread, before the game's own limiter (func_007631F8, through stubs.cpp
 * nexus_varstep). That limiter, in the 60 fps mode ([0xF91404] = 1), waits until 0.9 of a step has passed since the time
 * it left at 0xE7DD90, so a frame's work is what has passed since then. Here:
 *   - the frame's work and its target, for Android's performance hints (android_companion.cpp hint_tick)
 *   - the temperature limit's lower, even frame rate (thermal_gov.cpp g_racacit_thermal_fps)
 *   - RACACIT_CADENCE=40 (launcher: "Even 40 fps"): an even 40 fps while the game cannot hold 60, on a 120 Hz screen
 *     (three refreshes a frame instead of two, three, four)
 *   - the companion's snapshot (nexus_state.cpp)
 *   - with SPU_JOB_TIMES=1, "[waits]" every 10 s: the main thread's waits for SPU jobs, by the job that finished last
 *     when each one ended, i.e. the jobs whose speed the frame hangs on
 * The holds only add to the game's own wait, and only in play and the menus: loads and movies keep their own pace. The
 * game's clock then hands over steps of the held length (stubs.cpp nexus_clock_smooth asks nexus_frame_step).
 * The same as A Crack in Time's (stubs.cpp racacit_cadence40, racacit_thermal_hold), around this game's limiter.
 * NEXUS_HOLD_FPS=<n>: hold n fps from the start (a test, any platform). */
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "nexus_state.h"

extern "C" uint8_t* vm_base;
extern "C" uint64_t ppu_timebase_now(void);

#ifdef __ANDROID__
extern "C" {
extern volatile unsigned g_racacit_frame_work_us, g_racacit_frame_target_us;   /* android_companion.cpp */
extern volatile float g_racacit_display_hz;
extern volatile int g_racacit_thermal_fps;                                     /* thermal_gov.cpp */
volatile int g_racacit_cadence40 = 0;                                          /* rsx_be_proxy.c paces the presents to it */
}
#else
static volatile unsigned g_racacit_frame_work_us, g_racacit_frame_target_us;
static volatile float g_racacit_display_hz;
static volatile int g_racacit_thermal_fps, g_racacit_cadence40;
#endif

static const double TB_HZ = 79800000.0;
static double s_step = 1.0 / 60.0;      /* seconds a held frame lasts; 1/60 while nothing is held */
extern "C" double nexus_frame_step(void) { return s_step; }

static uint32_t rd32(uint32_t a) { uint32_t v; memcpy(&v, vm_base + a, 4); return __builtin_bswap32(v); }

/* Waits until a period after the last held frame. A frame later than that starts a new schedule from now. */
static uint64_t s_due;
static void hold(double fps)
{
    const uint64_t period = (uint64_t)(TB_HZ / fps);
    uint64_t t = ppu_timebase_now();
    if (s_due > t && s_due - t <= period) {
        while (t < s_due) {
            const uint64_t left_us = (uint64_t)((double)(s_due - t) * 1e6 / TB_HZ);
            if (left_us > 200) std::this_thread::sleep_for(std::chrono::microseconds(left_us - 100));
            t = ppu_timebase_now();
        }
        s_due += period;
    } else s_due = t + period;
}

/* Should this frame be held to 40? `work` and `frame` in ms (0 unknown): the frame's own work, and from the last frame's
 * end to this one's (waits included). */
static bool cadence40(double work, double frame)
{
    static int mode = -1;
    if (mode < 0) { const char* e = getenv("RACACIT_CADENCE"); mode = e && *e ? atoi(e) : 0; }
    if (mode != 40) return false;
    static bool on; static int calm; static double ema; static uint64_t log_tb; static unsigned quiet;
    const float hz = g_racacit_display_hz;
    auto say = [&](const char* what) {                 /* a line a switch, at most one every 2 s (the rest counted) */
        const uint64_t now = ppu_timebase_now();
        if (now - log_tb >= (uint64_t)(2 * TB_HZ)) {
            fprintf(stderr, "[cadence] even 40 fps %s (frames averaging %.1f ms, screen %.0f Hz)%s%c", what, ema, (double)hz,
                    quiet ? " (+ switches not logged)" : "", 10);
            log_tb = now; quiet = 0;
        } else quiet++;
    };
    if (!(hz > 110.0f && hz < 130.0f)) {
        if (on) { on = false; say("off: the screen is not at 120 Hz"); }
        return false;
    }
    const double sample = on ? work : frame;
    if (sample > 0.0 && sample < 200.0) ema = ema > 0.0 ? ema + (sample - ema) / 16.0 : sample;
    if (!on) {
        if (ema > 18.0) { on = true; calm = 0; say("on"); }
    } else if (work > 0.0 && work < 14.5) {
        if (++calm >= 45) { on = false; ema = work; say("off: 60 is held again"); }
    } else calm = 0;
    return on;
}

/* ---- the main thread's job waits ------------------------------------------- */
#if defined(__ANDROID__) && defined(__aarch64__)
extern "C" { extern unsigned long g_racacit_halt_n[3]; extern volatile int g_racacit_halt_us; }   /* spu_channels.c */
#endif
extern "C" { extern volatile uint32_t g_spu_last_job; }   /* spu_drain.c, kept with SPU_JOB_TIMES=1 */
static struct { uint32_t job, n; uint64_t ticks, max; } s_wait[24];
static int s_nwait, s_waits_on = -1;
static unsigned s_wait_frames;
static thread_local bool t_main;                          /* the thread nexus_frame_end runs on */
extern "C" void nexus_job_wait_done(uint64_t ticks)       /* main thread only */
{
    if (s_waits_on < 0) { const char* e = getenv("SPU_JOB_TIMES"); s_waits_on = e && *e && *e != '0'; }
    if (!s_waits_on || ticks < 798) return;               /* under 10 us it was done already */
    const uint32_t job = __atomic_load_n(&g_spu_last_job, __ATOMIC_ACQUIRE);
    int k = 0;
    while (k < s_nwait && s_wait[k].job != job) k++;
    if (k == (int)(sizeof s_wait / sizeof *s_wait)) return;
    if (k == s_nwait) { s_wait[k] = { job, 0, 0, 0 }; s_nwait++; }
    s_wait[k].n++; s_wait[k].ticks += ticks;
    if (ticks > s_wait[k].max) s_wait[k].max = ticks;
}
/* The main thread's waits that are not on one job: 0 the job queue's spins, 1 the visibility counts. */
static struct { unsigned n; uint64_t ticks, max; } s_side[2];
extern "C" void nexus_side_wait_done(int kind, uint64_t ticks)      /* main thread only */
{
    if (s_waits_on <= 0) return;
    s_side[kind].n++; s_side[kind].ticks += ticks;
    if (ticks > s_side[kind].max) s_side[kind].max = ticks;
}
#ifndef __ANDROID__
extern "C" { volatile int g_racacit_qspin; void ppu_spin_hint(void); }
static uint64_t s_qspin_t0;
extern "C" void racacit_queue_spin(void)                  /* these three: Android's in android_host.inc */
{
    if (t_main && !g_racacit_qspin) { g_racacit_qspin = 1; s_qspin_t0 = ppu_timebase_now(); }
    ppu_spin_hint();
}
extern "C" void racacit_queue_spin_over(void)
{
    if (!t_main) return;
    g_racacit_qspin = 0;
    nexus_side_wait_done(0, ppu_timebase_now() - s_qspin_t0);
}
extern "C" void racacit_count_wait(int phase)
{
    static uint64_t t0;
    if (!t_main || (phase == 2 && !t0)) return;
    if (phase == 1) { if (!t0) t0 = ppu_timebase_now() | 1u; return; }
    nexus_side_wait_done(1, ppu_timebase_now() - t0);
    t0 = 0;
}
extern "C" void racacit_fence_wait(int phase)             /* Android's: android_host.inc */
{
    static thread_local uint64_t t0;
    if (!t_main || s_waits_on == 0) return;
    if (phase == 0) t0 = ppu_timebase_now();
    else if (phase == 2) nexus_job_wait_done(ppu_timebase_now() - t0);
}
#endif
static void waits_report(uint64_t now)
{
    static uint64_t last;
    s_wait_frames++;
    if (s_waits_on <= 0) return;
    if (!last) last = now;
    if (now - last < (uint64_t)(10 * TB_HZ)) return;
    char line[1100]; uint64_t all = 0; unsigned n = 0;
    for (int i = 0; i < s_nwait; i++) { all += s_wait[i].ticks; n += s_wait[i].n; }
    const double f = s_wait_frames ? s_wait_frames : 1;
    int o = snprintf(line, sizeof line, "[waits] %u frames: the main thread waited %.1f times and %.2f ms a frame for SPU jobs; last job:",
                     s_wait_frames, n / f, (double)all * 1e3 / TB_HZ / f);
    for (int r = 0; r < 8 && o < (int)sizeof line - 80; r++) {
        int b = -1;
        for (int i = 0; i < s_nwait; i++) if (s_wait[i].n && (b < 0 || s_wait[i].ticks > s_wait[b].ticks)) b = i;
        if (b < 0) break;
        o += snprintf(line + o, sizeof line - (size_t)o, " %08x %.1f x %.0f us (max %.0f);", s_wait[b].job, s_wait[b].n / f,
                      (double)s_wait[b].ticks * 1e6 / TB_HZ / s_wait[b].n, (double)s_wait[b].max * 1e6 / TB_HZ);
        s_wait[b].n = 0;
    }
    if (o < (int)sizeof line - 160)
        snprintf(line + o, sizeof line - (size_t)o, " | job queue spins %.1f and %.2f ms a frame (max %.1f); visibility counts %.1f and %.2f ms a frame (max %.1f)",
                 s_side[0].n / f, (double)s_side[0].ticks * 1e3 / TB_HZ / f, (double)s_side[0].max * 1e3 / TB_HZ,
                 s_side[1].n / f, (double)s_side[1].ticks * 1e3 / TB_HZ / f, (double)s_side[1].max * 1e3 / TB_HZ);
    s_side[0] = s_side[1] = {};
    fprintf(stderr, "%s%c", line, 10);
#if defined(__ANDROID__) && defined(__aarch64__)
    { static unsigned long h0[3];        /* the queue lane's waits (spu_channels.c spu_lr_halt) */
      unsigned long h[3]; for (int i = 0; i < 3; i++) h[i] = __atomic_load_n(&g_racacit_halt_n[i], __ATOMIC_RELAXED);
      fprintf(stderr, "[halt] the queue lane's waits a frame: %.1f ended awake, %.1f asleep, %.1f ran out (%d us)%c",
              (h[0] - h0[0]) / f, (h[1] - h0[1]) / f, (h[2] - h0[2]) / f, g_racacit_halt_us, 10);
      for (int i = 0; i < 3; i++) h0[i] = h[i]; }
#endif
    s_nwait = 0; s_wait_frames = 0; last = now;
}

extern "C" void nexus_frame_end(void)
{
    if (!vm_base) return;
    t_main = true;
    nexus_state_sample();
    const uint64_t now = ppu_timebase_now();
    waits_report(now);
    const uint64_t left = (uint64_t)rd32(0x00E7DD90u) << 32 | rd32(0x00E7DD94u);     /* when the last frame's limiter let go */
    static uint64_t last_entry;
    double work = 0.0, frame = 0.0;
    if (left && now > left && now - left < (uint64_t)TB_HZ) {
        work = (double)(now - left) * 1e3 / TB_HZ;
        g_racacit_frame_work_us = (unsigned)(work * 1e3);
    }
    if (last_entry && now > last_entry) frame = (double)(now - last_entry) * 1e3 / TB_HZ;
    last_entry = now;

    const uint32_t mode = rd32(0x00F91404u);           /* 1: the 60 fps mode (NEXUS_FPS=30 leaves the game's own 30) */
    const uint32_t sm = rd32(0x00F940E4u);
    const unsigned state = sm && sm < 0x40000000u ? vm_base[sm] << 8 | vm_base[sm + 1] : 0;
    const bool play = (state == 2 || state == 6) && !nexus_state_movie();
    static int test = -1;
    if (test < 0) { const char* e = getenv("NEXUS_HOLD_FPS"); test = e && *e ? atoi(e) : 0; if (test < 10 || test > 60) test = 0; }
    int fps = __atomic_load_n(&g_racacit_thermal_fps, __ATOMIC_ACQUIRE);
    if (test && (fps <= 0 || test < fps)) fps = test;
    if (mode != 1u && fps >= 30) fps = 0;              /* the game's own 30 is already as slow */
    if (!play) fps = 0;
    bool c40 = false;
    if (play && mode == 1u && fps <= 0) { c40 = cadence40(work, frame); if (c40) fps = 40; }
    g_racacit_cadence40 = c40;
    g_racacit_frame_target_us = fps > 0 ? 1000000u / (unsigned)fps : mode == 1u ? 16667u : 33333u;
    s_step = fps > 0 ? 1.0 / fps : 1.0 / 60.0;
    if (fps > 0) hold((double)fps); else s_due = 0;
}
