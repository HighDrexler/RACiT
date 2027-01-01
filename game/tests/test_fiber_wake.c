/* racacit_fiber_wake.h (Android 0.5.3) with real threads: is a wake ever lost?
 *
 * A "fiber" here is a counter. Writers post work to it exactly as spu_coherency.c does (the event, a full
 * fence, the sleeper count, spu_ch_wake's call); whoever resumes it takes the event and does the work. The
 * lane runs the real racacit_fiber_lane_wait, the main thread the real wait/idle/service steps. The net
 * that would hide a lost wake (the sleeps' own time limit) can be taken away: with NO_TIMEOUT the lane
 * sleeps without end, so one lost wake stops the test, which says so.
 * The third round (0.6.1) is the main thread halting between its fibers' steps, racacit_fibers_halt: the WFE is a wait
 * without end on an event register of its own, which an SEV sets (and, as the hardware's monitor does, a write to the
 * waited-for word), so a lost wake stops that too.
 * Windows (WaitOnAddress = futex) or Linux/Android.
 *   zig cc -O2 test_fiber_wake.c -I../../tools/ps3recomp/runtime/spu
 *   test_fiber_wake [seconds a round] [1 = the lean schedule, RACACIT_WAKE_LEAN]
 * -DBREAK=1, 3, 4, 5 plants a mistake that has to be found; others go into a copy of the header (-DHDR). */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <pthread.h>
#ifdef _WIN32
#include <windows.h>
static void fwait(volatile int* w, int v, unsigned ns);
typedef BOOL (WINAPI* woa_t)(volatile VOID*, PVOID, SIZE_T, DWORD); typedef VOID (WINAPI* wba_t)(PVOID);
static woa_t p_woa; static wba_t p_wba;
static void fwake(volatile int* w) { p_wba((void*)w); }
static unsigned long long now_ns(void) { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return (unsigned long long)((double)c.QuadPart * 1e9 / (double)f.QuadPart); }
#else
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <time.h>
#include <limits.h>
static void fwait(volatile int* w, int v, unsigned ns);
static void fwake(volatile int* w) { syscall(SYS_futex, w, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0); }
static unsigned long long now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (unsigned long long)t.tv_sec * 1000000000ull + (unsigned long long)t.tv_nsec; }
#endif
#ifndef BREAK
#define BREAK 0
#endif
typedef struct { volatile int event; volatile int posted; int taken; } spu_context;
typedef struct racacit_fiber {
    spu_context* volatile ctx; volatile int state, published, poll, wseq, nap; volatile unsigned long long parked_at;
    pthread_t irq_owner; volatile int finish;
} racacit_fiber;
enum { RACACIT_NFIBERS = 4 };
static racacit_fiber s_fib[RACACIT_NFIBERS];
static spu_context s_ctx[RACACIT_NFIBERS];
static __thread int t_fib_kind = -1, t_main;
static volatile unsigned long long s_fib_serviced;
static volatile int s_fib_main_idle;
static volatile long s_sleepers[RACACIT_NFIBERS];
static volatile long n_sleep, n_wake, n_lane, n_main, n_calls_main;
static int s_no_timeout = 1; static volatile int s_quit;
static unsigned long long racacit_lane_clock(void) { return now_ns() / 10ull; }
#define RFW_TICKS(us) ((unsigned long long)(us) * 100ull)
static int racacit_ctx_wait_ready(const spu_context* c) { return c->event; }
static int racacit_ctx_line_changed(const spu_context* c) { (void)c; return 0; }
#define RACACIT_FIBER_K(f, i) __atomic_fetch_add(&n_sleep, 1, __ATOMIC_RELAXED)
#define RFW_IS_MAIN() t_main
#define RFW_FUTEX_WAIT(w, v, ns) fwait(w, v, ns)
#define RFW_FUTEX_WAKE(w) (__atomic_fetch_add(&n_wake, 1, __ATOMIC_RELAXED), t_main ? (void)__atomic_fetch_add(&n_calls_main, 1, __ATOMIC_RELAXED) : (void)0, fwake(w))
#if BREAK == 1   /* the lane does not count itself: writers never come */
#define RFW_SLEEP_ENTER(c) ((void)0)
#define RFW_SLEEP_LEAVE(c) ((void)0)
#else
#define RFW_SLEEP_ENTER(c) __atomic_fetch_add(&s_sleepers[(c) - s_ctx], 1, __ATOMIC_SEQ_CST)
#define RFW_SLEEP_LEAVE(c) __atomic_fetch_sub(&s_sleepers[(c) - s_ctx], 1, __ATOMIC_SEQ_CST)
#endif
static void run_slice(racacit_fiber* f)
{
    spu_context* c = f->ctx;
    while (__atomic_exchange_n(&c->event, 0, __ATOMIC_SEQ_CST)) c->taken = __atomic_load_n(&c->posted, __ATOMIC_SEQ_CST);
    f->parked_at = racacit_lane_clock();
}
static void resume(racacit_fiber* f);
#define RFW_LANE_RUN(f, away) do { (void)(away); __atomic_fetch_add(&n_lane, 1, __ATOMIC_RELAXED); resume(f); } while (0)
/* the main thread's event register */
static volatile int s_event_reg; static volatile long n_halt, n_sev;
#define RFW_SEV() (__atomic_fetch_add(&n_sev, 1, __ATOMIC_RELAXED), __atomic_store_n(&s_event_reg, 1, __ATOMIC_SEQ_CST))
static int test_halt(const volatile uint32_t* w, uint32_t seen)
{
    if (__atomic_load_n(w, __ATOMIC_ACQUIRE) != seen) return 1;
    __atomic_fetch_add(&n_halt, 1, __ATOMIC_RELAXED);
    while (!__atomic_exchange_n(&s_event_reg, 0, __ATOMIC_SEQ_CST)) if (s_quit) break;
    return 0;
}
#define RFW_HALT(w, seen) test_halt(w, seen)
#ifdef HDR   /* a copy with a planted mistake */
#include HDR
#else
#include "racacit_fiber_wake.h"
#endif
static void fwait(volatile int* w, int v, unsigned ns)
{
#if BREAK == 3   /* the sleep does not compare the word */
    v = *w;
#endif
#ifdef _WIN32
    p_woa((void*)w, &v, sizeof v, s_no_timeout ? INFINITE : (ns + 999999) / 1000000);
#else
    const struct timespec ts = { ns / 1000000000u, ns % 1000000000u };
    syscall(SYS_futex, w, FUTEX_WAIT_PRIVATE, v, s_no_timeout ? NULL : &ts, NULL, 0);
#endif
}
static void resume(racacit_fiber* f)
{
    run_slice(f);
    if (__atomic_load_n(&f->finish, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&f->state, 3, __ATOMIC_SEQ_CST);
#if BREAK != 4   /* a finish nobody hears of */
        racacit_fiber_signal(f);
#endif
    } else __atomic_store_n(&f->state, 1, __ATOMIC_RELEASE);
}
/* spu_coherency.c + spu_ch_wake: the event, a fence, the sleeper count, the wake */
static void post(int i)
{
    spu_context* c = &s_ctx[i];
    __atomic_add_fetch(&c->posted, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&c->event, 1, __ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_racacit_main_halt, __ATOMIC_RELAXED) && racacit_fiber_halt_wake(c)) return;
    if (!s_sleepers[i]) return;
    racacit_fiber_wake_by_write(c);
}
static uint32_t xr(uint64_t* s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return (uint32_t)(*s >> 20); }
static void burn(unsigned ns) { const unsigned long long t = now_ns(); while (now_ns() - t < ns) { } }
static void service(void)
{
    __atomic_store_n(&s_fib_serviced, racacit_lane_clock(), __ATOMIC_RELAXED);
    if (s_fib_main_idle) __atomic_store_n(&s_fib_main_idle, 0, __ATOMIC_SEQ_CST);
    for (int i = 0; i < RACACIT_NFIBERS; i++) {
        racacit_fiber* f = &s_fib[i];
        if (!__atomic_load_n(&f->published, __ATOMIC_ACQUIRE) || __atomic_load_n(&f->state, __ATOMIC_ACQUIRE) != 1 || !racacit_fiber_due(f)) continue;
        int e = 1; if (!__atomic_compare_exchange_n(&f->state, &e, 2, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        t_fib_kind = i & 1; __atomic_fetch_add(&n_main, 1, __ATOMIC_RELAXED); resume(f); t_fib_kind = -1;
    }
}
static volatile long s_jobs;
static void* lane(void* a)
{
    const int i = (int)(intptr_t)a; racacit_fiber* f = &s_fib[i];
    while (!s_quit) {
        f->finish = 0; f->published = 0; f->poll = 0; f->ctx = &s_ctx[i]; f->state = 2;
        resume(f);
        __atomic_store_n(&f->published, 1, __ATOMIC_RELEASE);
        racacit_fiber_lane_wait(f, &s_ctx[i]);
        __atomic_store_n(&f->published, 0, __ATOMIC_RELEASE); __atomic_store_n(&f->ctx, (spu_context*)0, __ATOMIC_RELEASE);
        __atomic_fetch_add(&s_jobs, 1, __ATOMIC_RELAXED);
    }
    return 0;
}
static int s_mode;
/* a partner lane: posts, waits until its post was taken, posts again */
static volatile unsigned long long s_rounds[RACACIT_NFIBERS];
static volatile uint32_t s_word;   /* what the main thread waits for: both partners' rounds */
static void* writer(void* a)
{
    const int i = (int)(intptr_t)a; uint64_t s = 1234567 + 991 * (unsigned)i;
    while (!s_quit) {
        const int want = s_ctx[i].posted + 1;
        if (xr(&s) % 64 == 0) __atomic_store_n(&s_fib[i].finish, 1, __ATOMIC_RELEASE);
        post(i);
        while (!s_quit && __atomic_load_n(&s_ctx[i].taken, __ATOMIC_ACQUIRE) < want) { }
        s_rounds[i]++;
        __atomic_fetch_add(&s_word, 1, __ATOMIC_SEQ_CST);
        if (s_mode == 2) __atomic_store_n(&s_event_reg, 1, __ATOMIC_SEQ_CST);   /* the monitor */
        burn(xr(&s) % (xr(&s) % 8 ? 3000 : 200000));
    }
    return 0;
}
static void* mainthr(void* a)
{
    (void)a; t_main = 1; uint64_t s = 42;
    while (s_mode == 2 && !s_quit) {   /* a wait on the fibers, as racacit_wait_poll makes it; then game code */
        const uint32_t want = s_word + 1 + xr(&s) % 20;
        uint32_t last = s_word - 1;
        while (!s_quit && (int32_t)(s_word - want) < 0) {
            service();
            const uint32_t w = s_word;
            if (w == last) racacit_fibers_halt(&s_word, w);
            last = w;
        }
        burn(xr(&s) % 3000);
    }
    while (!s_quit) {
        if (s_mode) {   /* 1: runs the fibers for a while, then its wait idles (racacit_fibers_main_away) */
            const unsigned long long t = now_ns(), l = xr(&s) % 40000;
            while (now_ns() - t < l) service();
        }
#if BREAK == 5   /* the main thread says it is away after it has looked, not before */
        for (int i = 0; i < RACACIT_NFIBERS; i++) if (s_fib[i].published && s_fib[i].state == 1 && racacit_fiber_due(&s_fib[i])) racacit_fiber_signal(&s_fib[i]);
        burn(200); __atomic_store_n(&s_fib_main_idle, 1, __ATOMIC_SEQ_CST);
#else
        racacit_fibers_tell_away();
#endif
        /* idle until both partners have got further: nobody but the lanes can help them there */
        const unsigned long long r0 = s_rounds[0], r1 = s_rounds[1];
        const unsigned more = 1 + xr(&s) % 20;
        while (!s_quit && (!s_mode || s_rounds[0] - r0 < more || s_rounds[1] - r1 < more)) { }
    }
    return 0;
}
int main(int argc, char** argv)
{
    const int secs = argc > 1 ? atoi(argv[1]) : 10; int bad = 0;
    s_rfw_lean = argc > 2 && atoi(argv[2]);
#ifdef _WIN32
    { HMODULE m = LoadLibraryA("api-ms-win-core-synch-l1-2-0.dll");
      p_woa = (woa_t)(void*)GetProcAddress(m, "WaitOnAddress"); p_wba = (wba_t)(void*)GetProcAddress(m, "WakeByAddressAll"); }
#endif
    for (s_mode = 0; s_mode < 3; s_mode++) {
        s_quit = 0; s_jobs = 0; n_sleep = n_wake = n_lane = n_main = n_calls_main = n_halt = n_sev = 0; g_racacit_main_halt = 0; s_word = 0;
        memset((void*)s_fib, 0, sizeof s_fib); memset((void*)s_ctx, 0, sizeof s_ctx); memset((void*)s_rounds, 0, sizeof s_rounds); memset((void*)s_sleepers, 0, sizeof s_sleepers);
        s_fib_main_idle = 0;
        pthread_t l[2], w[2], m;
        pthread_create(&m, 0, mainthr, 0);
        for (intptr_t i = 0; i < 2; i++) { pthread_create(&l[i], 0, lane, (void*)i); pthread_create(&w[i], 0, writer, (void*)i); }
        unsigned long long last[2] = { 0, 0 }; int stuck = 0;
        for (int t = 0; t < secs * 4 && !stuck; t++) {
#ifdef _WIN32
            Sleep(250);
#else
            usleep(250000);
#endif
            for (int i = 0; i < 2; i++) { if (t > 1 && s_rounds[i] == last[i]) stuck = 1; last[i] = s_rounds[i]; }
        }
        printf("main thread %s: %llu + %llu rounds, %ld jobs, slices: lane %ld main %ld, sleeps %ld, wakes %ld (%ld by the main thread), halts %ld, events sent %ld%s\n",
               s_mode == 2 ? "serves and halts" : s_mode ? "serves, then idles" : "idles", s_rounds[0], s_rounds[1], s_jobs, n_lane, n_main, n_sleep, n_wake, n_calls_main, n_halt, n_sev, stuck ? "  STUCK: a wake was lost" : "");
        bad |= stuck;
        if (stuck) break;
        s_no_timeout = 0; s_quit = 1;   /* let everybody go: finish the fibers */
        for (int t = 0; t < 200; t++) { for (int i = 0; i < 2; i++) { s_fib[i].finish = 1; post(i); racacit_fiber_signal(&s_fib[i]); }
#ifdef _WIN32
            Sleep(1);
#else
            usleep(1000);
#endif
        }
        for (int i = 0; i < 2; i++) { pthread_join(l[i], 0); pthread_join(w[i], 0); }
        pthread_join(m, 0); s_no_timeout = 1;
    }
    printf(bad ? "FAILED\n" : "all right\n"); fflush(stdout);
    _Exit(bad);
}
