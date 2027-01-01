/* frame60.inc (2026-12-31): code that counts FRAMES as time, above 60 fps. The same file in rac-tod, rac-qfb and
 * rac-nexus (A Crack in Time has its own: stubs.cpp racacit_frame60_at). The engine's Timer counts frames at +0xD0; its
 * clocks at +0x10/+0x40/+0x70/+0xA0 hold dt at +4 and the total at +0x14. tools/frame60.py puts the uses into the lifted
 * code: "every Nth frame" gates and "N frames since the level started" read count - g_f60_skew, a count that moves 60
 * times a second at most; a gate stays shut on the frames between (g_f60_hold); "N frames after a stored count" waits
 * N x g_f60_q8 / 256 frames (the measured rate / 60). With a limit of 60 or less: 0, 0 and 256, the game as it is.
 * f60_tick runs right after the Timer counted a frame (the game's main thread). RACACIT_CLOCK_LOG=1: every 5 s the game
 * clocks against wall time (both must be 1.000 in play), the frame rate and the 60 Hz count. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <chrono>
extern "C" { uint32_t g_f60_skew = 0; int32_t g_f60_hold = 0; uint32_t g_f60_q8 = 256; }
static volatile int s_f60_cap = 0;              /* the frame-rate limit in use; <= 60: all of this rests */
static volatile float s_f60_min_dt = 0.0f;      /* > 0: written to the Timer's shortest step each frame */
static void f60_set_cap(int cap, float min_dt) { s_f60_cap = cap; s_f60_min_dt = min_dt; }
static inline uint32_t f60_be(uint32_t v) { return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24); }
static inline uint32_t f60_rd(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return f60_be(v); }
static inline float f60_rdf(const uint8_t* p) { const uint32_t v = f60_rd(p); float f; memcpy(&f, &v, 4); return f; }
extern "C" void f60_tick(uint32_t timer, uint8_t* vm)
{
    uint8_t* const t = vm + timer;
    static uint32_t last, v60; static double acc, avg = 1.0 / 60.0;
    const uint32_t n = f60_rd(t + 0xD0);
    const double dt = (double)f60_rdf(t + 0x44);
    if (s_f60_min_dt > 0.0f) {
        const float m = s_f60_min_dt; uint32_t b; memcpy(&b, &m, 4); b = f60_be(b);
        if (memcmp(t + 4, &b, 4)) memcpy(t + 4, &b, 4);
    }
    if (s_f60_cap <= 60) {                       /* keep the distance: a count must not jump when the limit changes in play */
        if (n < last) g_f60_skew = 0;
        g_f60_hold = 0; g_f60_q8 = 256; v60 = n - g_f60_skew; acc = 0.0;
    } else {
        if (n < last) { v60 = n; acc = 0.0; g_f60_hold = 0; }     /* a level load starts the count again */
        else if (dt > 0.0 && dt < 1.0) {
            avg += (dt - avg) / 32.0;
            const double q = 256.0 / (60.0 * avg);
            g_f60_q8 = q < 256.0 ? 256u : q > 1024.0 ? 1024u : (uint32_t)(q + 0.5);
            acc += dt;
            /* one step a frame at the most, as at 60: a gate must not jump over its frame */
            if (acc >= 1.0 / 60.0 - 2e-4) { v60++; acc -= 1.0 / 60.0; if (acc > 1.0 / 60.0) acc = 1.0 / 60.0; g_f60_hold = 0; }
            else g_f60_hold = 1;
        }
        g_f60_skew = n - v60;
    }
    last = n;
    static const int log = [] { const char* e = getenv("RACACIT_CLOCK_LOG"); return e && *e == '1'; }();
    if (!log) return;
    static std::chrono::steady_clock::time_point w0; static float c0[4]; static uint32_t n0, v0; static int on;
    const auto w = std::chrono::steady_clock::now();
    const double s = std::chrono::duration<double>(w - w0).count();
    if (on && s < 5.0) return;
    float c[4]; for (int i = 0; i < 4; i++) c[i] = f60_rdf(t + 0x10 + 0x30 * i + 0x14);
    if (on) fprintf(stderr, "[clock] %.1f s: clocks %.4f %.4f %.4f %.4f x wall, %.1f frames/s, 60 Hz count %.1f/s, durations x%.2f, shortest step %.5f%c",
                    s, (c[0] - c0[0]) / s, (c[1] - c0[1]) / s, (c[2] - c0[2]) / s, (c[3] - c0[3]) / s,
                    (double)(n - n0) / s, (double)(v60 - v0) / s, g_f60_q8 / 256.0, (double)f60_rdf(t + 4), 10);
    memcpy(c0, c, sizeof c0); w0 = w; n0 = n; v0 = v60; on = 1;
}
