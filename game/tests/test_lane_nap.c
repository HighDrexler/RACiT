/* racacit_lane_nap.h (Android 0.5.3): the idle lanes' growing sleep, against a lane simulated in
 * microseconds. Three things: how often the lane wakes, how late it can be for a write that raises
 * no event, and that the self-check trips when wakes are lost and stays quiet when they are not.
 * PC: zig cc -O2 test_lane_nap.c -I../../tools/ps3recomp/runtime/spu */
#include <stdio.h>
#include <stdlib.h>
#include "racacit_lane_nap.h"
static uint64_t s_rng = 88172645463325252ull;
static uint32_t rnd(uint32_t n) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)((s_rng >> 11) % n); }
static int s_bad;
#define CHECK(c, ...) do { if (!(c)) { s_bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* One lane: jobs come `gap` us apart (random, mean), each runs `len` us. lost = share (per mille) of the
 * kicks that raise no event: the lane finds those only at its bound. loop = us between the end of a wait
 * and the lane's next look at the queue, in which a kick is found without an event as well. */
typedef struct { double wakes_s, late_max, late_mean; int tripped; unsigned long jobs; } result;
static result run(unsigned top, unsigned gap, unsigned len, unsigned lost, double secs, unsigned loop)
{
    static struct racacit_nap zero; struct racacit_nap n = zero;
    result r = { 0 }; double t = 0, sum = 0; unsigned long wakes = 0;
    racacit_nap_job(&n); racacit_nap_job_end(&n);
    double kick = 1 + rnd(2 * gap); int is_lost = rnd(1000) < lost;
    while (t < secs * 1e6) {
        if (kick <= t) {   /* the look at the queue finds a job */
            const double late = t - kick;
            sum += late; if (late > r.late_max) r.late_max = late; r.jobs++;
            if (racacit_nap_job(&n)) { r.tripped = 1; top = 0; }
            t += len; racacit_nap_job_end(&n);
            kick = t + 1 + rnd(2 * gap); is_lost = rnd(1000) < lost;
            continue;
        }
        const unsigned b = racacit_nap_bound(&n, 0x80, 200, top);
        if (kick < t + b && !is_lost) { t = kick; racacit_nap_end(&n, 0x80, b, 0); }
        else { t += b; racacit_nap_end(&n, 0x80, b, 1); }
        wakes++; t += loop;
    }
    r.wakes_s = (double)wakes / secs; r.late_mean = r.jobs ? sum / (double)r.jobs : 0;
    return r;
}
int main(void)
{
    /* the steps */
    { struct racacit_nap n = { 0 };
      CHECK(racacit_nap_bound(&n, 0x80, 200, 4000) == 200, "fresh lane");
      racacit_nap_end(&n, 0x80, 200, 1);
      CHECK(racacit_nap_bound(&n, 0x80, 200, 4000) == 200, "a lane that never ran a job (the sound SPU) keeps 200");
      n = (struct racacit_nap){ 0 }; racacit_nap_job(&n);
      static const unsigned in_job[] = { 200, 400, 800, 1000, 1000 }, idle[] = { 200, 400, 800, 1600, 3200, 4000 };
      for (int i = 0; i < 5; i++) { const unsigned b = racacit_nap_bound(&n, 0x80, 200, 4000); CHECK(b == in_job[i], "in a job, step %d: %u", i, b); racacit_nap_end(&n, 0x80, b, 1); }
      CHECK(racacit_nap_bound(&n, 0x100, 200, 4000) == 200, "another line starts afresh");
      racacit_nap_job_end(&n);
      for (int i = 0; i < 6; i++) { const unsigned b = racacit_nap_bound(&n, 0x80, 200, 4000); CHECK(b == idle[i], "idle, step %d: %u", i, b); racacit_nap_end(&n, 0x80, b, 1); }
      racacit_nap_end(&n, 0x80, 4000, 0);
      CHECK(racacit_nap_bound(&n, 0x80, 200, 4000) == 200, "a write puts it back");
      for (unsigned top = 0; top <= 20000; top += 37) {   /* never below the base, never above the larger of base and top */
          struct racacit_nap m = { 0 }; racacit_nap_job(&m); racacit_nap_job_end(&m);
          for (int i = 0; i < 12; i++) { const unsigned b = racacit_nap_bound(&m, 0, 200, top); CHECK(b >= 200 && b <= (top > 200 ? top : 200), "top %u: %u", top, b); racacit_nap_end(&m, 0, b, 1); }
      } }
    static const struct { const char* what; unsigned gap, len; } S[] = {
        { "quiet scene, a job every 8 ms", 8000, 300 }, { "a job every 2 ms", 2000, 300 }, { "busy, every 300 us", 300, 200 }, { "no jobs", 100000000, 1 } };
    for (unsigned i = 0; i < 4; i++) {
        const result a = run(0, S[i].gap, S[i].len, 0, 60, 10), b = run(4000, S[i].gap, S[i].len, 0, 60, 10);
        printf("%-32s wakes a second %6.0f -> %5.0f   late (max, mean us) %.0f %.2f -> %.0f %.2f%s\n", S[i].what, a.wakes_s, b.wakes_s, a.late_max, a.late_mean, b.late_max, b.late_mean, b.tripped ? "  TRIPPED" : "");
        CHECK(!b.tripped, "the self-check tripped with every wake delivered");
        CHECK(b.late_max <= 12, "a delivered kick was late by %.0f us", b.late_max);
    }
    /* every kick lost, and half of them: the check must end the long sleeps */
    static const unsigned L[] = { 1000, 500, 250 };
    for (unsigned i = 0; i < 3; i++) {
        const result r = run(4000, 8000, 300, L[i], 120, 10);
        printf("%u of 1000 kicks raise no event     tripped %d, late max %.0f us, mean %.0f\n", L[i], r.tripped, r.late_max, r.late_mean);
        CHECK(r.tripped, "wakes lost and nothing noticed"); CHECK(r.late_max <= 4012, "later than the top: %.0f", r.late_max);
    }
    /* one in a thousand is what the loop's own window can do: quiet, for an hour, with a slow loop */
    { const result r = run(4000, 8000, 300, 1, 3600, 40); CHECK(!r.tripped, "tripped by one lost wake in a thousand"); printf("1 of 1000, an hour: tripped %d, %lu jobs\n", r.tripped, r.jobs); }
    printf(s_bad ? "%d FAILED\n" : "all right\n", s_bad);
    return s_bad != 0;
}
