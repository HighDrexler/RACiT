/* thermal_ctl.h -- the temperature limit's controller (0.2.0.43): pure arithmetic, no OS calls, so the same code
 * runs in the game (game/thermal_gov.cpp, Android) and in the PC test against a heat model of the AYN Thor
 * (tests/test_thermal_ctl.cpp).
 *
 * Why it exists (measured on the Thor 2026-12-02..04, out/thor_ab_20261108/thermal and ab_0205): in heavy scenes
 * the hottest CPU sensor (cpu-1-9, the X3 running the PPU main thread) sits at the chip's own hardware limiter,
 * ~94-96 C, with the CPU average at 86-89 C and the GPU at 76-81 C, on every build, fan and performance mode tried.
 * Nothing in software throttles before 108 C and Android's thermal HAL is not ready, so the game has to hold its
 * own temperature. A 30 fps cap alone cut CPU time 16% but power only 7% and left the X3 at the limiter: every
 * cluster stays at its top clock while any of its threads is busy, and core swap filled the X3's idle time with
 * lane work.
 *
 * What it does, from the cheapest action to the most visible, driven by one number per sensor group (u, 0..1):
 *   1. u_cpu above 0.15: core swap off (no lane work moved onto the top core); the caller also stops the ADPF
 *      hints asking for more clock while any limit is active.
 *   2. u_cpu 0 .. CLAMP_SHARE: a per-thread clock ceiling (uclamp.max) on the game's threads, 1024 (none) down to
 *      clamp_floor. A lower clock also lowers the voltage, so it saves the most power for the speed it costs.
 *      Only when the kernel accepted it (clamp_ok); otherwise u_cpu goes straight to step 3.
 *   2b. (0.2.1, top_share > 0: the game can move it) the next top_share of u_cpu: the fastest core left idle --
 *      the PPU main thread and every other thread off it (thermal_gov.cpp racacit_top_core_off, main.cpp). Thor,
 *      2026-12-05 (thermal/coremap_20261205.txt): a busy loop on the X3 alone takes its sensor cpu-1-9 from 53 to
 *      87-89 C within 3 s at ~4 W for the whole device; one mid core busy at 2.7 GHz reaches 75 C. In the game the
 *      X3 sat at 93-96 C at 37 fps (8.9 W) AND at the 20 fps cadence (6.1 W, the X3 only 28% busy): the cadence
 *      cut power but not the hot spot, which comes from the X3 itself running at 3.19 GHz. Held at least top_hold
 *      seconds (60, doubled on each bounce up to 240) and until any cadence has let go, so the main thread does not
 *      hop on and off.
 *   3. the rest: an even frame cadence below what the game makes -- 40, 30, 24, 20 fps on a 120 Hz screen (3, 4,
 *      5, 6 refreshes a frame), 30 and 20 at 60 Hz -- never below fps_min. The GPU sensor drives only this step
 *      (a CPU clock ceiling does not cool the GPU).
 * u rises with the temperature above the limit (fast, faster again above limit + 4 C) and falls slowly once it is
 * 2 C under it, so it settles a little under the limit and does not hunt. */
#pragma once
#include <math.h>

struct ThermalCtl {
    /* settings */
    float limit_c = 80.0f;      /* the temperature to stay under, hottest CPU sensor and hottest GPU sensor */
    int fps_min = 20;           /* the lowest even cadence it may use */
    int clamp_floor = 400;      /* the lowest uclamp.max it sets (1024 = the fastest core's full speed; 400 asks the
                                 * top core for ~1.55 GHz of 3.19 on the Thor) */
    float top_share = 0.0f;     /* step 2b's part of u_cpu; 0 = no such step (the caller sets it when it can) */
    /* state */
    float ema_cpu = NAN, ema_gpu = NAN;
    float u_cpu = 0.0f, u_gpu = 0.0f;
    int pace_idx = 0;           /* index into the ladder: 0 = no cadence held */
    float since_change = 1e9f;  /* seconds since the cadence last changed */
    float since_up = 1e9f;      /* seconds since it last stepped faster */
    float up_wait = 10.0f;      /* seconds a cadence is held before a step faster (doubles on each bounce) */
    int swap_off = 0;
    float since_top = 1e9f;     /* seconds since top_off last changed */
    float top_hold = 60.0f;     /* seconds top_off is held at least (doubles on each bounce; 30 in 0.2.0.44) */
    /* outputs */
    int top_off = 0;            /* 1 = leave the fastest core idle (step 2b) */
    int uclamp_max = 1024;
    int pace_fps = 0;           /* 0 = none */
    int level = 0;              /* 0..1000, max(u_cpu, u_gpu) */
};

static const int THERMAL_CLAMP_SHARE_PERMILLE = 600, THERMAL_CLAMP_TOP = 832;

static inline int thermal_ladder(float hz, int fps_min, int out[5])
{
    static const int k120[] = { 40, 30, 24, 20 }, k60[] = { 30, 20 };
    const int* l = hz >= 100.0f ? k120 : k60;
    const int nl = hz >= 100.0f ? 4 : 2;
    int n = 0;
    out[n++] = 0;
    for (int i = 0; i < nl; i++) if (l[i] >= fps_min) out[n++] = l[i];
    return n;   /* entries, the first being "none" */
}

static inline float thermal_u_step(float u, float t, float limit, float dt)
{
    if (isnan(t)) return u > 0.0f ? u - 0.05f * dt : 0.0f;   /* sensor lost: let go, slowly */
    const float err = t - limit;
    if (err > 0.0f) {
        u += 0.025f * err * dt;                 /* +5 C: 0.125 a second */
        if (err > 4.0f) u += 0.20f * dt;        /* past limit + 4: 0.05 more every 250 ms */
    } else if (err < -2.0f) {
        u -= 0.006f * (-err - 2.0f) * dt;       /* 10 C under: 0.048 a second */
    }
    return u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u;
}

/* One step: dt seconds since the last, the hottest CPU and GPU sensors in C (NAN = not read), the screen's refresh
 * rate, whether the kernel accepted a clock ceiling. Fills uclamp_max, top_off, pace_fps, swap_off and level. */
static inline void thermal_step(ThermalCtl* c, float dt, float t_cpu, float t_gpu, float hz, int clamp_ok)
{
    if (dt <= 0.0f) dt = 0.25f;
    if (dt > 2.0f) dt = 2.0f;
    const float a = dt / 0.5f > 1.0f ? 1.0f : dt / 0.5f;   /* ~0.5 s smoothing: the X3 sensor flaps +-2 C */
    if (!isnan(t_cpu)) c->ema_cpu = isnan(c->ema_cpu) ? t_cpu : c->ema_cpu + (t_cpu - c->ema_cpu) * a;
    if (!isnan(t_gpu)) c->ema_gpu = isnan(c->ema_gpu) ? t_gpu : c->ema_gpu + (t_gpu - c->ema_gpu) * a;
    c->u_cpu = thermal_u_step(c->u_cpu, isnan(t_cpu) ? NAN : c->ema_cpu, c->limit_c, dt);
    c->u_gpu = thermal_u_step(c->u_gpu, isnan(t_gpu) ? NAN : c->ema_gpu, c->limit_c, dt);

    const float share = clamp_ok ? THERMAL_CLAMP_SHARE_PERMILLE / 1000.0f : 0.0f;
    if (clamp_ok && c->u_cpu > 0.0f) {
        /* From THERMAL_CLAMP_TOP down: the kernel asks for 1.25x a thread's clamped load in clock (schedutil's
         * and WALT's headroom), so a ceiling above ~820 does not lower the top core's clock at all. */
        const float f = c->u_cpu / share > 1.0f ? 1.0f : c->u_cpu / share;
        int v = THERMAL_CLAMP_TOP - (int)((THERMAL_CLAMP_TOP - c->clamp_floor) * f + 0.5f);
        v = (v + 8) / 16 * 16;
        c->uclamp_max = v > THERMAL_CLAMP_TOP ? THERMAL_CLAMP_TOP : v < c->clamp_floor ? c->clamp_floor : v;
    } else c->uclamp_max = 1024;

    /* 2b: the fastest core idle once u_cpu is past the ceiling's part. Back only when u_cpu is down to the
     * ceiling's part again and top_hold has passed; a return followed within 60 s by another move = the core
     * heats again at once there, so the next hold is twice as long (up to 4 minutes); 3 calm minutes forget it. */
    const float ts = c->top_share > 0.0f ? (c->top_share > 0.9f - share ? 0.9f - share : c->top_share) : 0.0f;
    c->since_top += dt;
    if (ts > 0.0f) {
        if (!c->top_off && c->u_cpu > share + 0.02f) {
            if (c->since_top < 60.0f) c->top_hold = c->top_hold * 2.0f > 240.0f ? 240.0f : c->top_hold * 2.0f;
            c->top_off = 1; c->since_top = 0.0f;
        } else if (c->top_off && c->u_cpu <= share && c->since_top >= c->top_hold && c->pace_idx == 0) {
            /* (0.2.0.45: and only once any cadence has let go -- the full frame rate back on the mid cores first.
             * Thor T044_D1masks: back on the X3 after 30 s at 68 C, at 88.7 C again 25 s later) */
            c->top_off = 0; c->since_top = 0.0f;
        }
        if (!c->top_off && c->since_top > 180.0f) c->top_hold = 60.0f;
    } else c->top_off = 0;

    if (c->u_cpu >= 0.15f || c->top_off) c->swap_off = 1;
    else if (c->u_cpu < 0.05f) c->swap_off = 0;

    /* the cadence's part of u_cpu: what is left after the ceiling's (clamp_ok) and step 2b's */
    const float pre = share + ts;
    const float p_cpu = pre > 0.0f ? (c->u_cpu > pre ? (c->u_cpu - pre) / (1.0f - pre) : 0.0f) : c->u_cpu;
    const float p = p_cpu > c->u_gpu ? p_cpu : c->u_gpu;
    int ladder[5];
    const int n = thermal_ladder(hz, c->fps_min, ladder);
    /* p 0..0.02: none; then the n-1 cadences in equal parts of the rest */
    int want = 0;
    if (p > 0.02f && n > 1) {
        want = 1 + (int)((p - 0.02f) / (0.98f / (float)(n - 1)));
        if (want > n - 1) want = n - 1;
    }
    if (c->pace_idx >= n) c->pace_idx = n - 1;   /* the screen's rate changed */
    c->since_change += dt;
    c->since_up += dt;
    if (want > c->pace_idx && c->since_change >= 1.5f) {
        /* one step slower at a time, 1.5 s apart. Back down within 45 s of a step up = the faster cadence is
         * too hot here (on a 60 Hz screen 30 fps can be too hot and 20 too cool): wait twice as long before the
         * next try, up to 2 minutes, so the frame rate does not swap every few seconds. */
        if (c->since_up < 45.0f) c->up_wait = c->up_wait * 2.0f > 120.0f ? 120.0f : c->up_wait * 2.0f;
        c->pace_idx++; c->since_change = 0.0f;
    } else if (want < c->pace_idx && c->since_change >= c->up_wait) {
        /* one step faster only when p is clearly under this step's share (0.08 of hysteresis) */
        const float lo = c->pace_idx <= 1 ? 0.02f : 0.02f + (c->pace_idx - 1) * (0.98f / (float)(n - 1));
        if (p < lo - 0.08f || (c->pace_idx == 1 && p <= 0.0f)) { c->pace_idx--; c->since_change = 0.0f; c->since_up = 0.0f; }
    }
    if (c->since_change > 180.0f) c->up_wait = 10.0f;   /* three calm minutes: forget the bounces */
    c->pace_fps = ladder[c->pace_idx];
    const float u = c->u_cpu > c->u_gpu ? c->u_cpu : c->u_gpu;
    c->level = (int)(u * 1000.0f + 0.5f);
}
