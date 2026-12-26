/* The sleeping rule of a waiting lwcond thread (tools/ps3recomp/runtime/ppu/lwc_quiet.h), against a model of the game's
 * file threads: lock, while (nothing to do) wait, unlock.   test_lwc_quiet [seconds] [seed]
 * Build: any C compiler, -I tools/ps3recomp/runtime/ppu */
#include <stdio.h>
#include <stdlib.h>
#include "lwc_quiet.h"
static uint64_t r = 88172645463325252ull;
static uint64_t rnd(void) { r ^= r << 13; r ^= r >> 7; r ^= r << 17; return r; }
static int fails;
#define OK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", #c, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
/* One thread; work comes every ~period us; a share `lost` (of 1000) of it with no signal. Returns looks a second, and the
 * longest and mean time unsignalled work lay there. */
static void run(double secs, double period, int lost, int on, double* looks, double* worst, double* mean, double* late_sig)
{
    struct lwc_quiet q = { 0 }; int lock, cv = 0x1000; uint32_t gen = 0;
    double t = 0, end = secs * 1e6, next = period; int sig = (int)(rnd() % 1000) >= lost;
    long n = 0, nl = 0; double sum = 0; *worst = *late_sig = 0;
    while (t < end) {
        /* the thread holds the lock here; nothing to do: it waits */
        const uint32_t us = on ? lwc_quiet_begin(&q, &lock, cv, gen, 2000) : 2000;
        OK(us >= 2000 && us <= 32000, "slice %u", us);
        gen++;                                                      /* the wait lets the lock go */
        if (rnd() % 3 == 0) gen += (uint32_t)(rnd() % 5);           /* other threads used it meanwhile */
        const double wake = t + us;
        if (next <= wake && sig) {                                  /* signalled: up at once */
            t = next; if (on) lwc_quiet_woken(&q);
        } else { t = wake; n++; if (on) lwc_quiet_looked(&q, &lock, cv, gen); }
        if (next <= t) {                                            /* work there: unlock, do it, lock */
            const double w = t - next;
            if (!sig) { nl++; sum += w; if (w > *worst) *worst = w; } else if (w > *late_sig) *late_sig = w;
            gen++; t += 50; if (rnd() & 1) gen++;
            next = t + period * (0.2 + 1.6 * (double)(rnd() % 1000) / 1000.0); sig = (int)(rnd() % 1000) >= lost;
        }
    }
    *looks = n / secs; *mean = nl ? sum / nl : 0;
}
int main(int argc, char** argv)
{
    const double secs = argc > 1 ? atof(argv[1]) : 600; if (argc > 2) r ^= (uint64_t)atoll(argv[2]) * 0x9E3779B97F4A7C15ull;
    double l0, l1, w, m, s;
    run(secs, 1e12, 0, 0, &l0, &w, &m, &s); run(secs, 1e12, 0, 1, &l1, &w, &m, &s);
    printf("idle thread: %.0f looks a second before, %.1f now\n", l0, l1); OK(l0 > 499 && l1 < 32, "%f", l1);
    run(secs, 20000, 0, 1, &l1, &w, &m, &s); printf("signalled work every 20 ms: %.0f looks a second, signalled work waited %.0f us at most\n", l1, s); OK(s == 0, "a signal waited");
    run(secs, 20000, 1000, 0, &l0, &w, &m, &s); printf("work never signalled, every 20 ms, before: waited %.1f ms mean, %.1f at most\n", m / 1e3, w / 1e3);
    const double m0 = m;
    run(secs, 20000, 1000, 1, &l1, &w, &m, &s); printf("                                      now: waited %.1f ms mean, %.1f at most, %.0f looks a second\n", m / 1e3, w / 1e3, l1);
    OK(m < m0 * 2.5 && w <= 32000, "mean %f", m);
    run(secs, 500000, 1000, 1, &l1, &w, &m, &s); printf("work never signalled, twice a second: waited %.1f ms mean, %.1f at most\n", m / 1e3, w / 1e3); OK(w <= 32000, "%f", w);
    /* another lwcond, another lock, a release in between: never counted as an empty look */
    struct lwc_quiet q = { 0 }; int a, b;
    for (int i = 0; i < 10; i++) { lwc_quiet_begin(&q, &a, 4, (uint32_t)i, 2000); lwc_quiet_looked(&q, &a, 4, (uint32_t)i + 1u); }
    OK(q.n == 9, "n %u", q.n); OK(lwc_quiet_begin(&q, &a, 8, 10, 2000) == 2000, "other lwcond");
    q = (struct lwc_quiet){ 0 }; lwc_quiet_looked(&q, &a, 4, 7); OK(lwc_quiet_begin(&q, &b, 4, 7, 2000) == 2000, "other lock");
    lwc_quiet_looked(&q, &a, 4, 7); OK(lwc_quiet_begin(&q, &a, 4, 8, 2000) == 2000, "released meanwhile");
    lwc_quiet_looked(&q, &a, 4, 7); OK(lwc_quiet_begin(&q, &a, 4, 7, 2000) == 4000, "first empty look");
    OK(lwc_quiet_begin(&q, &a, 4, 7, 2000) == 2000, "a wait that did not end by itself starts over");
    printf(fails ? "%d FAILED\n" : "ok\n", fails); return fails != 0;
}
