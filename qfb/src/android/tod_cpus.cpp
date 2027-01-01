/*
 * tod_cpus.cpp (RACiT Android 0.3.21, 2026-12-15) -- which core each of the game's threads runs on.
 *
 * Until 0.3.20 every game thread could run on any of the fast cores (tod_android.cpp cpu_policy, A Crack in Time's first
 * step only). On the Thor the scheduler then put an SPU job lane or the render thread on the fastest core as well, and the
 * game's main thread sat behind it: in the four gameplay recordings of 15/12 (simpleperf, Metropolis start) the main thread
 * was off its core 21-28 % of the time while other threads held that core 20-26 %, in blocks of up to 15-28 ms, with the
 * mid cores about half idle. This file is the rest of A Crack in Time's placement (game/main.cpp android_cpu_policy,
 * racacit_swap_poll), written for this game's own waits. Parts, each a bit of TOD_PERF:
 *
 *    1  PLACE  the fastest core is kept for the main thread: every other thread loses it (needs four other fast cores), while
 *              the main thread is busy: in a movie it runs a fifth of the time, and the rest were 5 fps slower without that core.
 *    2  HELP   the helper threads (file streaming, the sound mixer, the pad, the companion) go to the small cores.
 *    4  RAW    the two raw collision SPU threads spin 300 us instead of 40 before they park (spu_channels.c).
 *    8  PACE   the sound mixer reads the game's blocks evenly by the clock, not in the device's bursts (cellAudio.c).
 *   16  LEND   while the main thread waits for an SPU job for longer than TOD_LEND_US (120), the lane that runs the job gets
 *              the fastest core and the main thread waits on a small one.
 *   32  PIN    the main thread on the fastest core only (without it the scheduler may move it to a mid core).
 *   64  SPILL  the game's other busy threads (job lanes, render threads, raw SPUs) may also run on the small cores, not only
 *              on the mid ones (2026-12-19; lost on the Thor: 30 fps against 34, the lanes ran slower on the small cores;
 *              lost on an emulated 1+3+3 too: 29.7 against 32.2 without it).
 *   (PLACE, LEND and PIN also apply on phones with three mid cores, 1+3+4: Snapdragon 8 Gen 1 / 888 / 865, Dimensity
 *              9000-9200, Tensor; before 0.3.27 those shared all four fast cores among every thread: on the Thor with
 *              TOD_CPU_HIDE=0x40, 21 fps then, 32 now.)
 *
 *  128  RAWLITTLE  the two raw collision SPU threads run on the small cores and spin 300 us before they park (testing:
 *              the main thread waits for their replies in short hand-offs; on the mid cores they queue behind the lanes;
 *              lost on the Thor: 31 fps against 34).
 *
 *  256  PRIO       the threads the main thread waits on (the SPURS job lanes, the raw collision SPUs) run at a higher
 *              priority (nice TOD_PRIO_LANE, default -4) and the pipelined ones (FIFO walker, Vulkan recorder, SPURS audio)
 *              at TOD_PRIO_OTHER (default 0): in the Thor profile the lanes waited ~450 ms a second for a mid core while
 *              those ran, and the main thread waited ~8 ms a frame for their jobs. A nice the system refuses is skipped.
 *              Lost on the Thor (0.3.27): 34 fps against 38; the lanes waited half as long, but the walker and the SPURS
 *              audio thread starved (audio waited 308 ms a second, sound gaps).
 *
 *  512  LIGHT      (default since 0.3.29) the light threads that wake often may also run on the small cores: the game's
 *              other PPU threads (the sound stream and synth tick threads among them; they share the name "ppu main"),
 *              the SPURS audio kernel and the SPURS kernel. In the Thor's 0.3.28 play run each did 1-35 ms of work a second
 *              but waited 70-213 ms for a mid core behind the job lanes, the walker and the audio synth, and the sound gaps
 *              came in those windows (level streaming). The scheduler still moves one that gets busy to a mid core.
 *
 * 1024  AUDIO      (default since 0.3.32) the SPURS audio thread (the game's sound synth, not its kernel) at nice TOD_PRIO_AUDIO
 *              (default -4), ahead of the job lanes and the walker on the mid cores. In the 0.3.29 play run it did 450-580 ms
 *              of work a second and waited 146-278 ms for a mid core; the sound gaps came in the same steps. Off again
 *              (nice 0) when a TOD_PERF_AB step leaves it out, so one run compares both. The owner's 0.3.31 fights
 *              (2026-12-20, Metropolis streets, 25-50 fps): the synth did 560-585 ms a second and waited 270-300 ms for
 *              a core, the game finished 98-130 of the 187.5 sound blocks a second and the late writer stretched the
 *              sound 69-97 % of the time. The step line gives "stretched %" and "finished blocks/s" for each setting.
 *
 * 2048  HALT       (2026-12-28, default) the main thread's waits for SPU jobs halt its core (WFE) on the cache line the answer is
 *              written to instead of asking for it some ten million times a second: a third of the main thread's time was
 *              reading the clock in these waits, at full power on the fastest core, next to the SPU lanes it waits for. Any
 *              write to the line ends the halt at once, the kernel's event stream after ~100 us in any case. The thread
 *              still counts as running (its core stays its own and at speed), so its CPU share does not change: compare
 *              cycles (simpleperf stat -e cpu-cycles) and heat. "[perf-ab] halts" counts them.
 *
 * 4096  LONG       (2026-12-28) LEND only at the places whose waits last TOD_LEND_LONG (900) us or more on average. A lend moves
 *              two threads there and back: 0.2-0.3 ms of the main thread's time, for a job that then runs about a third
 *              faster, so a wait of half a millisecond costs more than it gives.
 * 8192  NAP        (testing) the main thread is not moved: it sleeps TOD_LEND_NAP (40) us at a time on the fastest core while the
 *              lane runs there.
 *
 * TOD_CPU_HIDE=<mask> (testing): those cores count as absent and no game thread runs on them, so another phone's layout can
 * be tried on this one (on the Thor, 0x40 = 1 fast + 3 mid + 3 small).
 *
 * TOD_PERF=<sum> chooses them (default below); TOD_CPUS=0 turns 1, 2, 16 and the fast-core set off altogether.
 * TOD_PERF_AB=<sum>,<sum>,... steps through them TOD_PERF_AB_S (6) seconds each, over and over, and logs a "[perf-ab]" line
 * at the end of every step: frames a second, and for the busy threads the time on a core and the time spent waiting for one.
 * TOD_PERF_STATS=1 logs the same without stepping.
 */
#include "ppu_recomp.h"
#include "tod_android.h"
#include "qfb_release.h"   /* QfB: the two job-wait functions of this release (QFB_FN_JOB_TICK / _DONE) */

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

extern "C" {
unsigned cellGcm_flip_request_count(void);
extern volatile int  g_spu_raw_pause_us;     /* spu_channels.c: -1 = the environment's / the default */
extern volatile int  g_audio_pace_clock;     /* cellAudio.c */
extern volatile long g_spurs_lane_tid[6];    /* cellSpurs.c: host thread of each lane of the graphics instance */
int spurs_lane_job(int lane, int* running);  /* spurs_policy.c: the job module on the lane (-1: none) */
void audio_gap_totals(unsigned long long* gaps, unsigned long long* blocks, unsigned* dry);   /* cellAudio.c (AUDIO_GAPS) */
void audio_lw_totals(unsigned long long* stretched, unsigned long long* steps, unsigned* finished);   /* cellAudio.c (late writer) */
}

enum { P_PLACE = 1, P_HELP = 2, P_RAW = 4, P_PACE = 8, P_LEND = 16, P_PIN = 32, P_SPILL = 64, P_RAWLITTLE = 128, P_PRIO = 256,
       P_LIGHT = 512, P_AUDIO = 1024, P_HALT = 2048, P_LONG = 4096, P_NAP = 8192 };
static int s_prio_lane = -4, s_prio_other = 0;   /* PRIO: TOD_PRIO_LANE / TOD_PRIO_OTHER */
static int s_prio_audio = -4, s_audio_was;       /* AUDIO: TOD_PRIO_AUDIO; the bit was on in an earlier sweep */
/* The Thor, 15/12, Metropolis start, all in one run (5 s steps, six rounds): 0 = 27.1 fps, 1 = 35.3, 11 = 34.4, 27 = 35.4,
 * 43 = 34.8, 15 = 32.7 (the long spin takes mid-core time the job lanes need: off). Sound gaps in 5 s: 9 without PACE, 4 with
 * only PLACE, none with PACE. */
/* LONG on: Quest for Booty's large fight on the Thor, 2026-12-28 (runs/p_qfbab, one run, 8 s steps taken in turn, heat rising): 1563 = 43.4,
 * 39.7, 39.6, 44.0 fps; + HALT 52.9, 45.1, 42.1; + LONG 45.4, 45.5, 48.0, 48.0; + NAP 46.2, 43.3, 37.7, 39.8. HALT and LONG together: not
 * measured. TOD_PERF = 1563 in qfb.ini: as before. (Tools of Destruction: no gain from any of them.) */
static const int kDefaultBits = P_PLACE | P_HELP | P_PACE | P_LEND | P_LIGHT | P_AUDIO | P_LONG;

static cpu_set_t s_all, s_fast, s_mid, s_little, s_one;   /* every core, the fast ones, those without the fastest, the small ones, the fastest */
static int s_top = -1, s_can_place, s_can_place3, s_have_little, s_few;
static unsigned long s_hide;                /* TOD_CPU_HIDE */
static long s_main_tid;
static volatile int s_bits;
static volatile int s_busy = 1;             /* the main thread needs the fastest core (main_busy) */
static bool placed(void) { return (s_bits & P_PLACE) && s_busy; }
/* the cores the game's busy threads (not the main thread, not the helpers) may use now */
static void others_set(cpu_set_t* out)
{
    *out = ((s_bits & P_SPILL) && s_have_little) ? s_all : s_fast;
    if (placed()) CPU_CLR(s_top, out);
    if (CPU_COUNT(out) == 0) *out = s_all;
}
/* placement needs four mid cores, or three and some small ones */
static int place_mask(int bits)
{
    if (s_can_place || s_can_place3) return bits;
    return bits & ~(P_PLACE | P_LEND | P_PIN);
}
static volatile long s_lent_tid;            /* the lane that has the fastest core now (0 = none): the sweep leaves it alone */

static void set_aff(long tid, const cpu_set_t* set) { sched_setaffinity((pid_t)tid, sizeof *set, set); }
static const cpu_set_t* main_set(void) { return (s_bits & P_PIN) ? &s_one : &s_fast; }

/* Each core's capacity decides: fast = at least half the fastest core's. */
static void sets_init(void)
{
    long cap[32]; long top = 0; int n = 0;
    for (int c = 0; c < 32; c++) {
        char path[96]; long v = 0;
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpu_capacity", c);
        FILE* f = fopen(path, "r");
        if (!f) break;
        if (fscanf(f, "%ld", &v) != 1) v = 0;
        fclose(f);
        if (c < 64 && ((s_hide >> c) & 1ul)) v = 0;   /* TOD_CPU_HIDE: not there */
        cap[c] = v; n = c + 1;
        if (v >= top) { top = v; s_top = c; }
    }
    CPU_ZERO(&s_all); CPU_ZERO(&s_fast); CPU_ZERO(&s_mid); CPU_ZERO(&s_little);
    for (int c = 0; c < n; c++) if (cap[c]) CPU_SET(c, &s_all);
    CPU_ZERO(&s_one);
    if (s_top >= 0) CPU_SET(s_top, &s_one);
    if (!top) { s_top = -1; return; }
    int nfast = 0, nmid = 0, nlittle = 0;
    for (int c = 0; c < n; c++) {
        if (cap[c] * 2 < top) { if (cap[c]) { CPU_SET(c, &s_little); nlittle++; } continue; }
        CPU_SET(c, &s_fast); nfast++;
        if (c != s_top) { CPU_SET(c, &s_mid); nmid++; }
    }
    s_have_little = nlittle > 0;
    /* The rest of the game is about two and a half fast cores of work in seven busy threads: with under four fast cores
     * besides the fastest it would be crowded, so there they share it (A Crack in Time's rule). */
    s_can_place = nmid >= 4;
    s_can_place3 = nmid >= 3 && nlittle >= 2;   /* 1+3+4: the main thread still gets the fastest core to itself */
    const int ncores = CPU_COUNT(&s_all);
    if (nfast < ncores && nfast >= 4) set_aff(0, &s_fast);   /* new threads take their creator's set */
    else if (nfast < ncores) { s_few = 1; s_have_little = 0; }   /* few fast cores: only the main thread stays on them */
    else if (s_hide) set_aff(0, &s_all);
    printf("[android] cpus: %d fast of %d (%d mid, %d small%s), the fastest is cpu%d%s\n", nfast, ncores, nmid, nlittle,
           s_hide ? ", some hidden by TOD_CPU_HIDE" : "", s_top,
           s_can_place ? ", which the main thread can have to itself" : s_can_place3 ? ", which the main thread can have to itself (three mid cores for the rest)" :
           s_few ? " (the main thread on the fast ones, the rest anywhere)" : "");
}

/* A pipeline-build thread of the renderer (src/acitr/acitr_bridge.c): the mid cores alone while a draw waits for its work, else
 * every core but the fastest. Sets the sweep below leaves as they are. */
extern "C" void tod_helper_cores(int tid, int fast)
{
    if (!s_can_place && !s_can_place3) return;
    cpu_set_t set = s_mid;
    if (!fast && s_have_little) CPU_OR(&set, &s_mid, &s_little);
    set_aff(tid, &set);
}

/* the main thread's waits (below) */
static volatile int s_wait_on;              /* anything to do here at all (the lending, or the figures) */
static ppu_context* s_main_ctx;
static volatile uint64_t s_t0;                       /* the wait under way, in timer ticks (0 = none) */
static uint32_t s_site;
static unsigned s_polls; static int s_checked, s_lent = -1, s_lends; static volatile int s_main_off;
static uint64_t s_lend_after = 120, s_tps = 19200000;
static inline uint64_t ticks(void) { uint64_t v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }

/* ---- the sweep: every thread's set, as the bits say ---------------------------------------------------------------- */
static bool comm_of(long tid, char out[32])
{
    char path[64]; snprintf(path, sizeof path, "/proc/self/task/%ld/comm", tid);
    out[0] = 0;
    FILE* f = fopen(path, "r");
    if (!f) return false;
    if (!fgets(out, 32, f)) out[0] = 0;
    fclose(f);
    out[strcspn(out, "\n")] = 0;
    return out[0] != 0;
}
static bool is_helper(const char* comm)
{
    static const char* const k[] = { "fios", "cellAudio", "cellPad", "companion", "ds_haptics", "Bink IO" };
    for (const char* p : k) if (!strncmp(comm, p, strlen(p))) return true;
    return false;
}
/* LIGHT: short, frequent wakers that need a core soon rather than a fast one (the main thread never comes here) */
static bool is_light(const char* comm)
{
    static const char* const k[] = { "ppu main", "spurs audio ker", "spurs kernel" };
    for (const char* p : k) if (!strncmp(comm, p, strlen(p))) return true;
    return false;
}
/* PRIO: the nice a thread of this name gets, or 99 for "leave it" */
static int prio_of(const char* comm)
{
    if (!strncmp(comm, "spurs lane", 10) || !strncmp(comm, "raw spu", 7)) return s_prio_lane;
    if (!strncmp(comm, "rsx walker", 10) || !strncmp(comm, "spurs audio", 11)) return s_prio_other;
    return 99;
}
static void nice_to(long tid, const char* comm, int want);
static void prio_set(long tid, const char* comm)
{
    const int want = prio_of(comm);
    if (want == 99) return;
    nice_to(tid, comm, want);
}
/* AUDIO: the SPURS audio synth thread only ("spurs audio", not "spurs audio ker") */
static bool is_audio_synth(const char* comm) { return !strncmp(comm, "spurs audio", 11) && strncmp(comm, "spurs audio ker", 15) != 0; }
static void nice_to(long tid, const char* comm, int want)
{
    errno = 0;
    const int now = getpriority(PRIO_PROCESS, (id_t)tid);
    if (errno == 0 && now != want && setpriority(PRIO_PROCESS, (id_t)tid, want) != 0) {
        static int s_told;
        if (!s_told++) printf("[android] TOD_PERF PRIO: nice %d refused for \"%s\" (%s)\n", want, comm, strerror(errno));
    }
}
static bool has_all(const cpu_set_t* m, const cpu_set_t* of)
{
    for (int c = 0; c < 32; c++) if (CPU_ISSET(c, of) && !CPU_ISSET(c, m)) return false;
    return true;
}
static void sweep(int bits)
{
    DIR* d = opendir("/proc/self/task");
    if (!d) return;
    const long self = (long)gettid();
    /* a wait that never ended (the game left the loop another way) must not leave the main thread on the small cores */
    { const uint64_t t0 = s_t0; if (s_main_off && (!t0 || ticks() - t0 > s_tps / 4)) set_aff(s_main_tid, main_set());
      if (const long l = s_lent_tid) if (!t0 || ticks() - t0 > s_tps / 4) { cpu_set_t o; others_set(&o); set_aff(l, &o); } }
    while (struct dirent* e = readdir(d)) {
        const long tid = atol(e->d_name);
        if (tid <= 0 || tid == s_main_tid || tid == self || tid == s_lent_tid) continue;
        cpu_set_t m; CPU_ZERO(&m);
        if (sched_getaffinity((pid_t)tid, sizeof m, &m) != 0) continue;
        if (bits & P_PRIO) { char pc[32]; if (comm_of(tid, pc)) prio_set(tid, pc); }
        else if ((bits & P_AUDIO) || s_audio_was) { char pc[32]; if (comm_of(tid, pc) && is_audio_synth(pc)) nice_to(tid, pc, (bits & P_AUDIO) ? s_prio_audio : 0); }
        if (s_few) {   /* a thread the main thread made has its set: back to any core */
            if (CPU_EQUAL(&m, &s_fast) || (s_hide && !has_all(&s_all, &m))) set_aff(tid, &s_all);
            continue;
        }
        cpu_set_t want = m; char comm[32];
        const bool on_little = s_have_little && CPU_EQUAL(&m, &s_little);
        if ((bits & P_RAWLITTLE) && s_have_little && comm_of(tid, comm) && !strncmp(comm, "raw spu", 7)) {
            if (!on_little) set_aff(tid, &s_little);
            continue;
        }
        if (s_have_little && (on_little || (bits & P_HELP)) && comm_of(tid, comm) && is_helper(comm)) {
            if (bits & P_HELP) { if (!on_little) set_aff(tid, &s_little); continue; }
            want = s_fast;
        }
        if ((bits & P_LIGHT) && s_have_little && (CPU_EQUAL(&m, &s_fast) || CPU_EQUAL(&m, &s_mid)) && comm_of(tid, comm) && is_light(comm))
            want = s_all;   /* placement below takes the fastest core away again */
        /* SPILL: a game thread (its creator's fast set, or that without the fastest core) gets every core, as the process's
         * other threads have; placement below takes the fastest one away again */
        if ((bits & P_SPILL) && s_have_little && (CPU_EQUAL(&m, &s_fast) || CPU_EQUAL(&m, &s_mid))) want = s_all;
        if (s_can_place || s_can_place3) {
            if ((bits & P_PLACE) && s_busy) { CPU_CLR(s_top, &want); if (CPU_COUNT(&want) == 0) want = s_mid; }
            else if (has_all(&want, &s_mid)) CPU_SET(s_top, &want);
        }
        if (s_hide) { cpu_set_t in; CPU_AND(&in, &want, &s_all); want = CPU_COUNT(&in) ? in : s_all; }
        if (!CPU_EQUAL(&want, &m) && tid != s_lent_tid) set_aff(tid, &want);
    }
    closedir(d);
    s_audio_was = (bits & P_AUDIO) != 0;
}

/* ---- the main thread's waits for SPU jobs --------------------------------------------------------------------------
 * The game's job library waits in one shape everywhere: "done yet?" (ToD func_007E5AA8, r3 = 1 when it is) and, while it is
 * not, a tick that only counts and reads the time (ToD func_005AC4F8). Quest for Booty has both, the same code
 * (tools/qfb_match.py; US 0x6C3FB8 / 0x493AF0, EU 0x6C40D0 / 0x493C70: qfb_release.h QFB_HEX_JOB_DONE / _TICK). Both are
 * lifted functions, renamed at configure time
 * (CMakeLists.txt), so the waits can be seen, and the lane whose job ends them can be given the fastest core. Which job
 * that is, is learnt: the module on a lane at the moment a wait of the same place ended. */
struct Site {
    uint32_t lr; unsigned n, lent; uint64_t sum;
    uint64_t mean;              /* LONG: of the last waits (1/16 each), in ticks */
    unsigned ends; struct { int job; unsigned n; } hit[10];
};
static Site s_sites[24];
static unsigned s_lend_n; static uint64_t s_lend_cost;
static uint64_t s_lend_long = 900; static long s_nap_us = 40;   /* TOD_LEND_LONG, TOD_LEND_NAP */

static Site* site_of(uint32_t lr)
{
    for (Site& s : s_sites) { if (s.lr == lr) return &s; if (!s.lr) { s.lr = lr; return &s; } }
    return nullptr;
}
static int hit_pct(const Site* s, int job)
{
    if (!s || s->ends < 16 || job < 0) return 0;
    for (const auto& h : s->hit) if (h.n && h.job == job) return (int)(h.n * 100u / s->ends);
    return 0;
}
static void lane_back(void)
{
    if (s_lent < 0) return;
    const long tid = g_spurs_lane_tid[s_lent];
    if (tid) { cpu_set_t o; others_set(&o); set_aff(tid, &o); }
    s_lent = -1; s_lent_tid = 0;
}
static void lend_end(void)
{
    const uint64_t a = ticks();
    lane_back();
    if (s_main_off) {
        set_aff(0, &s_one);          /* straight to the fastest core: a move into a wider set may land on any of them */
        if (!(s_bits & P_PIN)) set_aff(0, &s_fast);
        s_main_off = 0;
    }
    s_lend_cost += ticks() - a;
}
static void lend_try(const Site* s)
{
    int best = -1, bp = 39;
    for (int l = 0; l < 6; l++) {
        int running = 0;
        if (!g_spurs_lane_tid[l]) continue;
        const int job = spurs_lane_job(l, &running);
        if (!running) continue;
        const int p = hit_pct(s, job);
        if (p > bp) { bp = p; best = l; }
    }
    if (best < 0) return;
    const uint64_t a = ticks();
    if (!s_main_off && !(s_bits & P_NAP)) { set_aff(0, &s_little); s_main_off = 1; }
    s_lent = best; s_lent_tid = g_spurs_lane_tid[best];
    set_aff(g_spurs_lane_tid[best], &s_one);
    s_lends++; s_lend_n++;
    s_lend_cost += ticks() - a;
}
/* HALT. halt_arm watches the line of p (load exclusive), halt_now stops the core until that line is written, an interrupt
 * comes or the event stream ticks. The answer has to be looked at in between: a write before halt_arm is seen by that look, one
 * after it ends the halt. HWCAP_EVTSTRM: without the event stream nothing would bound the halt but the next interrupt. */
static bool s_halt_ok = (getauxval(AT_HWCAP) & (1ul << 2)) != 0;
static unsigned s_halts;
static inline bool halt_on(void) { return s_halt_ok && (s_bits & P_HALT) && (s_lent < 0 || s_main_off); }   /* (not on the core the lane was lent) */
static inline void halt_arm(const void* p)
{
    uint32_t v;
    __asm__ volatile("ldaxr %w0, [%1]" : "=&r"(v) : "r"((uintptr_t)p & ~(uintptr_t)3) : "memory");
}
static inline void halt_off(void) { __asm__ volatile("clrex" ::: "memory"); }
static inline void halt_now(void) { __asm__ volatile("wfe" ::: "memory"); s_halts++; }
static bool claim_main(ppu_context* ctx)
{
    static __thread int t_main = -1;
    if (t_main < 0) t_main = (long)gettid() == s_main_tid;
    if (t_main) s_main_ctx = ctx;
    return t_main != 0;
}
static void wait_tick(uint32_t site)
{
    const uint64_t t = ticks();
    if (!s_t0 || site != s_site) {
        if (s_main_off || s_lent >= 0) lend_end();
        s_t0 = t; s_site = site; s_polls = 0; s_lends = 0; s_checked = 0;
        return;
    }
    s_polls++;
    if (!s_checked || !(s_bits & P_LEND) || !s_have_little) return;   /* (LEND is off where placement is not allowed: place_mask) */
    const bool often = halt_on();      /* a halt between two looks: every one of them, not one in eight */
    if (s_lent >= 0 && (often || !s_main_off || (s_polls & 7) == 0)) {
        int running = 0; const int job = spurs_lane_job(s_lent, &running);
        if (!running || hit_pct(site_of(site), job) < 40) lane_back();
        else if (!s_main_off) {   /* NAP */
            static bool s_slack; if (!s_slack) { s_slack = true; prctl(PR_SET_TIMERSLACK, 1, 0, 0, 0); }
            const struct timespec d = { 0, s_nap_us * 1000 };
            clock_nanosleep(CLOCK_MONOTONIC, 0, &d, nullptr);
        }
    }
    if (s_lent < 0 && s_lends < 3 && t - s_t0 > s_lend_after * s_tps / 1000000u && (often || (s_polls & 7) == 1)) {
        Site* s = site_of(site);
        if (s && !((s_bits & P_LONG) && s->mean < s_lend_long * s_tps / 1000000u)) { lend_try(s); if (s_lent >= 0) s->lent++; }
    }
}
static void wait_done(void)
{
    const uint64_t d = ticks() - s_t0;
    s_t0 = 0;
    if (Site* s = site_of(s_site)) {
        s->n++; s->sum += d;
        s->mean += (d >> 4) - (s->mean >> 4);
        if (s->ends >= 4096) { s->ends /= 2; for (auto& h : s->hit) h.n /= 2; }
        s->ends++;
        int seen[6], ns = 0;
        for (int l = 0; l < 6; l++) {
            int running = 0; const int job = g_spurs_lane_tid[l] ? spurs_lane_job(l, &running) : -1;
            bool dup = job < 0;
            for (int k = 0; k < ns; k++) if (seen[k] == job) dup = true;
            if (dup) continue;
            seen[ns++] = job;
            int low = 0; bool done = false;
            for (int k = 0; k < 10 && !done; k++) {
                if (s->hit[k].n && s->hit[k].job == job) { s->hit[k].n++; done = true; }
                else if (s->hit[k].n < s->hit[low].n) low = k;
            }
            if (!done) { s->hit[low].job = job; s->hit[low].n = 1; }
        }
    }
    if (s_main_off || s_lent >= 0) lend_end();
}

void QFB_FN_JOB_TICK_LIFTED(ppu_context* ctx);
void QFB_FN_JOB_DONE_LIFTED(ppu_context* ctx);
void QFB_FN_JOB_TICK(ppu_context* ctx)
{
    if (s_wait_on && (ctx == s_main_ctx || (!s_main_ctx && claim_main(ctx)))) wait_tick((uint32_t)ctx->lr);
    QFB_FN_JOB_TICK_LIFTED(ctx);
}
/* r3 -> [r3 + 4] = the job queue's header; "done" is decided by its halfwords at 0x10..0x1F (the lanes' tags), all in one
 * line, which the lane that ends the job writes. Halted only from the second look of a wait on, with nothing but a tick
 * between the looks and the same header both times, so no other work of the loop is held up. */
static uint32_t s_halt_q; static unsigned s_halt_polls;
void QFB_FN_JOB_DONE(ppu_context* ctx)
{
    if (!(s_t0 && ctx == s_main_ctx)) { QFB_FN_JOB_DONE_LIFTED(ctx); return; }
    const uint32_t q = halt_on() ? vm_read32((uint32_t)ctx->gpr[3] + 4u) : 0;
    const bool arm = q >= 0x10000u && s_checked && q == s_halt_q && s_polls == s_halt_polls + 1u;
    s_halt_q = q; s_halt_polls = s_polls;
    if (arm) halt_arm(vm_base + q + 0x10u);
    QFB_FN_JOB_DONE_LIFTED(ctx);
    if (ctx->gpr[3] & 0xFF) { if (arm) halt_off(); wait_done(); }
    else { s_checked = 1; if (arm) halt_now(); }
}

/* ---- RACiT Android 0.3.39: the main thread's two long job waits (US only) ------------------------------------------
 * Not every wait for a job goes through the tick above. In the 0.3.38 play profile (qprof1, 2026-12-21, 23-26 fps) the main
 * thread spent ~6 ms a frame in func_004FA508 (polls a byte at r3 until it is 4; 229 waits in 10 s, mean 6.4 ms, p50 5 ms)
 * and ~3.4 ms in func_004A8DF0 (polls a job slot's word until it is 3 or 4), spinning on the fastest core while the job it
 * waited for ran on a mid one: jobmod_c3d55ec10679 (a transform loop, 91-95 % of its samples inside those waits, always on
 * one lane, starting 0.3-0.6 ms after the wait began) and jobmod_0e9b352c5302 (two lanes). LEND never saw either. Both are
 * renamed in the lift (CMakeLists.txt, QFB_LONG_WAITS; chunk 002); here the wait runs first, with the tick's lending (site =
 * the function's address + 1, which no return address can be: they show in "[perf-ab] waits for jobs" as 004FA509 and
 * 004A8DF1), and then the lifted function, which finds the status done and returns what it always did. Its own report of a
 * wait over ~1 s is left to it: the wait here gives up after 2 s and hands over.
 * QFB_JOBWAIT=0: straight to the lifted functions. QFB_JOBWAIT_AB_S=<s>: these two lend only in odd <s>-second periods
 * ("[jobwait-ab] period N on|off flips F t T" at each start); either way "[perf-ab] long job waits" (TOD_PERF_STATS) gives
 * each one's mean wait with the core lent and without. LEND off (TOD_PERF without 16) still waits here, without lending. */
#if defined(QFB_LONG_WAITS)
void func_004FA508_lifted(ppu_context* ctx);
void func_004A8DF0_lifted(ppu_context* ctx);
struct LongWait { unsigned n[2]; uint64_t sum[2]; };   /* [0] not lent, [1] lent; written by the main thread only */
static LongWait s_lw[2];
static int s_lw_on = -1;
static uint64_t s_lw_per, s_lw_last = ~0ull;           /* A/B period in ticks (0 = none), the period last seen */
static bool lw_enabled(void)
{
    if (__builtin_expect(s_lw_on < 0, 0)) {
        const char* e = getenv("QFB_JOBWAIT"); s_lw_on = !(e && *e == '0');
        const char* a = getenv("QFB_JOBWAIT_AB_S");
        s_lw_per = a && atof(a) > 0 ? (uint64_t)(atof(a) * (double)s_tps) : 0;
        printf("[android] long job waits (func_004FA508, func_004A8DF0): %s%s\n",
               !s_lw_on ? "off (QFB_JOBWAIT=0)" : (s_bits & P_LEND) ? "waited here, the core lent" : "waited here, LEND off",
               s_lw_on && s_lw_per ? ", lending only in odd periods (QFB_JOBWAIT_AB_S)" : "");
    }
    return s_lw_on != 0;
}
static bool lw_period_on(void)
{
    if (!s_lw_per) return true;
    const uint64_t t = ticks(), per = t / s_lw_per;
    const bool on = (per & 1) != 0;
    if (per != s_lw_last) {
        s_lw_last = per;
        fprintf(stderr, "[jobwait-ab] period %llu %s flips %u t %.3f\n", (unsigned long long)per, on ? "on" : "off",
                cellGcm_flip_request_count(), (double)t / (double)s_tps);
    }
    return on;
}
/* The wait: the status polled with a spin hint, the tick's bookkeeping every 16 polls (it lends once the wait is older than
 * TOD_LEND_US and a lane runs the job this site has ended on before), wait_done at the end (figures, learning, core back). */
template <class Done> static void long_wait(int which, uint32_t site, const void* word, Done done)
{
    const bool lend = lw_period_on();
    s_t0 = 0;
    wait_tick(site);                       /* a new wait: s_t0 = now (a lend left over from an unfinished wait ends here) */
    s_checked = lend;                      /* not done yet: from the next tick on it may lend (an off period only counts) */
    const uint64_t t0 = s_t0, cap = 2 * s_tps;
    bool ok = false;
    for (;;) {
        for (int i = 0; i < 16; i++) {
            const bool h = halt_on();
            if (h) halt_arm(word);
            if (done()) { if (h) halt_off(); ok = true; break; }
            if (h) { halt_now(); break; }      /* up to ~100 us have gone by: the tick next */
            __asm__ volatile("yield" ::: "memory");
        }
        if (ok || ticks() - t0 > cap) break;
        wait_tick(site);
    }
    const int lent = s_lends > 0;
    if (ok) {
        __atomic_add_fetch(&s_lw[which].n[lent], 1u, __ATOMIC_RELAXED);
        __atomic_add_fetch(&s_lw[which].sum[lent], ticks() - t0, __ATOMIC_RELAXED);
        wait_done();
    } else {                               /* 2 s: the lifted function takes over (and reports it) */
        s_t0 = 0;
        if (s_main_off || s_lent >= 0) lend_end();
    }
}
static inline bool lw_main(ppu_context* ctx)
{
    return s_wait_on && lw_enabled() && (ctx == s_main_ctx || (!s_main_ctx && claim_main(ctx)));
}
/* func_004FA508: r29 = r3; until the byte at r3 is 4: the spin hint func_0048E658 (256 x "or r31,r31,r31"), the timebase,
 * func_007233F4 once ~1 s has gone by. Returns r3 = 1. */
void func_004FA508(ppu_context* ctx)
{
    const uint32_t ea = (uint32_t)ctx->gpr[3];
    if (ea && vm_read8(ea) != 4 && lw_main(ctx)) {
        const uint8_t* b = vm_base + ea;
        long_wait(0, 0x004FA509u, b, [b] { return __atomic_load_n(b, __ATOMIC_ACQUIRE) == 4; });
    }
    func_004FA508_lifted(ctx);
}
/* func_004A8DF0(r3 = job, r4 = slot): r9 = [r2+0x4F78]; 0 unless [r9+0x28] > r3 (unsigned) and r4 <= 0x1F; the slot word
 * w = [[r9 + r3*4] + r4*128]: 0 when w == 0, else polled (the timebase, 20 x 4 "or r31,r31,r31") until it is 4 or 3,
 * func_007233F4 once ~1 s has gone by; returns w. The same address is worked out here, and only a slot the lifted function
 * would wait on is waited on. */
void func_004A8DF0(ppu_context* ctx)
{
    const uint32_t r3 = (uint32_t)ctx->gpr[3], r4 = (uint32_t)ctx->gpr[4];
    const uint32_t r9 = vm_read32((uint32_t)ctx->gpr[2] + 0x4F78u);
    if (r9 && vm_read32(r9 + 0x28u) > r3 && r4 <= 0x1Fu) {
        const uint32_t ea = vm_read32(r9 + (r3 << 2)) + (r4 << 7);
        const uint32_t w = vm_read32(ea);
        if (w != 0 && w != 3 && w != 4 && !(ea & 3u) && lw_main(ctx)) {
            const uint32_t* p = (const uint32_t*)(vm_base + ea);
            long_wait(1, 0x004A8DF1u, p, [p] { const uint32_t v = __builtin_bswap32(__atomic_load_n(p, __ATOMIC_ACQUIRE)); return v == 3 || v == 4; });
        }
    }
    func_004A8DF0_lifted(ctx);
}
static void lw_report(unsigned flips)
{
    if (s_lw_on <= 0) return;
    char line[400]; int o = snprintf(line, sizeof line, "[perf-ab] long job waits, ms a frame (a frame's count; mean wait with the core lent / without, ms (count)):");
    static const char* const name[2] = { "004FA508", "004A8DF0" };
    for (int w = 0; w < 2; w++) {
        unsigned n[2]; double ms[2];
        for (int k = 0; k < 2; k++) {
            n[k] = __atomic_exchange_n(&s_lw[w].n[k], 0u, __ATOMIC_RELAXED);
            ms[k] = (double)__atomic_exchange_n(&s_lw[w].sum[k], (uint64_t)0, __ATOMIC_RELAXED) * 1000.0 / (double)s_tps;
        }
        o += snprintf(line + o, sizeof line - (size_t)o, " %s %.2f (%.1f; lent %.2f (%u), not %.2f (%u)),", name[w],
                      (ms[0] + ms[1]) / flips, (double)(n[0] + n[1]) / flips, n[1] ? ms[1] / n[1] : 0.0, n[1], n[0] ? ms[0] / n[0] : 0.0, n[0]);
        if (o >= (int)sizeof line) break;
    }
    fprintf(stderr, "%s\n", line);
}
#else
static void lw_report(unsigned) {}
#endif

/* ---- the placement thread: the sweep, the steps of the comparison, the figures ------------------------------------- */
struct Seen { long tid; char comm[20]; unsigned long long run, wait; };
static bool busy_name(const char* c)
{
    static const char* const k[] = { "ppu main", "spurs lane", "spurs audio", "raw spu", "rsx", "cellAudio" };
    for (const char* p : k) if (!strncmp(c, p, strlen(p))) return true;
    return false;
}
static int snapshot(Seen* v, int cap)
{
    int n = 0;
    DIR* d = opendir("/proc/self/task");
    if (!d) return 0;
    while (struct dirent* e = readdir(d)) {
        const long tid = atol(e->d_name); char comm[32];
        if (tid <= 0 || n >= cap || !comm_of(tid, comm) || !busy_name(comm)) continue;
        char path[64]; snprintf(path, sizeof path, "/proc/self/task/%ld/schedstat", tid);
        FILE* f = fopen(path, "r");
        if (!f) continue;
        unsigned long long r = 0, w = 0;
        if (fscanf(f, "%llu %llu", &r, &w) == 2) {
            v[n].tid = tid; snprintf(v[n].comm, sizeof v[n].comm, "%s", comm); v[n].run = r; v[n].wait = w; n++;
        }
        fclose(f);
    }
    closedir(d);
    return n;
}
static double up_s(void) { struct timespec t; clock_gettime(CLOCK_BOOTTIME, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }   /* as /proc/uptime */
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
/* Before each sweep: the share of the time since the last one that the main thread ran. In a level it is 80-95 % (its waits for
 * SPU jobs poll), in a movie or on the title screen about 20 %.
 * 2026-12-28: the time it spent ready to run but waiting for one counts too. Without it there was a trap (both games, since
 * 0.3.21; seen in Cobalia: 33 fps, "ppu main 475/498", 15 ms a frame "spent moving"): one dip under 45 % opened the fastest core
 * to the job lanes, a lent lane then stayed on it, the main thread queued behind it, ran 45-49 % of the time and so never came
 * back over 60 %. */
static void main_busy(void)
{
    static unsigned long long r0; static double t0;
    char path[64]; snprintf(path, sizeof path, "/proc/self/task/%ld/schedstat", s_main_tid);
    unsigned long long r = 0, w = 0;
    FILE* f = fopen(path, "r");
    if (!f) return;
    const int ok = fscanf(f, "%llu %llu", &r, &w) == 2;
    fclose(f);
    static int s_old = -1;   /* TOD_BUSY_RUN=1: the running time only, as before (for a comparison) */
    if (s_old < 0) { const char* e = getenv("TOD_BUSY_RUN"); s_old = e && *e == '1'; }
    if (!s_old) r += w;
    const double t = now_s();
    if (ok != 1 || t - t0 < 0.1) return;
    if (t0 > 0) {
        const double share = (double)(r - r0) * 1e-9 / (t - t0);
        const int was = s_busy;
        if (share < 0.45) s_busy = 0; else if (share > 0.6) s_busy = 1;
        static int s_told;
        if (s_busy != was && s_told < 40) { s_told++; fprintf(stderr, "[cpus] main thread wants %.0f %% of a core: the fastest one is %s\n", share * 100, s_busy ? "its own" : "everyone's"); }
    }
    r0 = r; t0 = t;
}
static void bits_apply(int bits)
{
    bits = place_mask(bits);
    s_bits = bits;
    g_spu_raw_pause_us = (bits & (P_RAW | P_RAWLITTLE)) ? 300 : -1;
    g_audio_pace_clock = (bits & P_PACE) ? 1 : 0;
    if (s_top >= 0 && !s_main_off) set_aff(s_main_tid, main_set());
    sweep(bits);
}
static void report(int step, int bits, const Seen* a, int na, double secs, unsigned flips)
{
    static Seen b[24];
    const int nb = snapshot(b, 24);
    char line[900]; int o = snprintf(line, sizeof line, "[perf-ab] step %d TOD_PERF %d (up %.1f): %u flips in %.2f s = %.1f fps | ms a second on a core / waiting for one:",
                                     step, bits, up_s(), flips, secs, flips / secs);
    for (int i = 0; i < nb && o < 820; i++)
        for (int j = 0; j < na; j++) if (a[j].tid == b[i].tid) {
            const double r = (double)(b[i].run - a[j].run) / 1e6 / secs, w = (double)(b[i].wait - a[j].wait) / 1e6 / secs;
            if (r + w >= 5) o += snprintf(line + o, sizeof line - (size_t)o, " %s %.0f/%.0f,", b[i].comm, r, w);
            break;
        }
    static unsigned long long g0, b0; static unsigned d0;
    unsigned long long g1, b1; unsigned d1;
    audio_gap_totals(&g1, &b1, &d1);
    static unsigned long long s0, n0; static unsigned f0;
    unsigned long long s1, n1; unsigned f1;
    audio_lw_totals(&s1, &n1, &f1);
    if (s1 < s0 || n1 < n0) { s0 = s1; n0 = n1; }   /* the stretcher was reset */
    fprintf(stderr, "%s sound gaps %llu (%llu blocks), queue empty %u, stretched %.0f%%, game finished %.1f blocks/s\n", line, g1 - g0, b1 - b0, d1 - d0,
            n1 > n0 ? 100.0 * (double)(s1 - s0) / (double)(n1 - n0) : 0.0, secs > 0 ? (double)(f1 - f0) / secs : 0.0);
    g0 = g1; b0 = b1; d0 = d1; s0 = s1; n0 = n1; f0 = f1;
}
static void report_waits(unsigned flips)
{
    if (!flips) flips = 1;
    char line[900]; int o = snprintf(line, sizeof line, "[perf-ab] waits for jobs, ms a frame (a frame's count; job module at the end):");
    double all = 0;
    for (Site& s : s_sites) {
        if (!s.lr) break;
        const unsigned n = __atomic_exchange_n(&s.n, 0u, __ATOMIC_RELAXED), lent = __atomic_exchange_n(&s.lent, 0u, __ATOMIC_RELAXED);
        const double ms = (double)__atomic_exchange_n(&s.sum, (uint64_t)0, __ATOMIC_RELAXED) * 1000.0 / (double)s_tps / flips;
        all += ms;
        if (ms < 0.05 || o > 800) continue;
        int b = 0; for (int k = 1; k < 10; k++) if (s.hit[k].n > s.hit[b].n) b = k;
        o += snprintf(line + o, sizeof line - (size_t)o, " %08X %.2f (%.1f; %d %d%%%s),", s.lr, ms, (double)n / flips, s.hit[b].job,
                      s.ends ? (int)(s.hit[b].n * 100u / s.ends) : 0, lent ? ", lent" : "");
    }
    const unsigned ln = __atomic_exchange_n(&s_lend_n, 0u, __ATOMIC_RELAXED);
    const double lc = (double)__atomic_exchange_n(&s_lend_cost, (uint64_t)0, __ATOMIC_RELAXED) * 1000.0 / (double)s_tps / flips;
    fprintf(stderr, "%s all %.2f", line, all);
    if (const unsigned h = __atomic_exchange_n(&s_halts, 0u, __ATOMIC_RELAXED)) fprintf(stderr, "; halts %.0f a frame", (double)h / flips);
    if (ln) fprintf(stderr, "; core lent %.1f times a frame, %.2f ms a frame spent moving", (double)ln / flips, lc);
    fprintf(stderr, "\n");
    lw_report(flips);
}
static void* cpus_thread(void*)
{
    prctl(PR_SET_NAME, "tod cpus", 0, 0, 0);
    if (s_have_little) set_aff(0, &s_little);
    setpriority(PRIO_PROCESS, (id_t)gettid(), 10);
    int steps[16], n = 0;
    if (const char* e = getenv("TOD_PERF_AB"))
        while (n < 16) {
            char* end = nullptr; const long v = strtol(e, &end, 0);
            if (end == e) break;
            steps[n++] = (int)v;
            for (e = end; *e == ',' || *e == ' '; e++) {}
        }
    const char* es = getenv("TOD_PERF_AB_S");
    const double secs = es && atof(es) >= 1 ? atof(es) : 6;
    const bool stats = n > 0 || getenv("TOD_PERF_STATS") != nullptr;
    if (n == 0) { steps[0] = s_bits; n = 1; }
    static Seen a[24];
    const double t00 = now_s();
    for (int step = 0;; step++) {
        const int bits = steps[step % n];
        bits_apply(bits);
        const int na = stats ? snapshot(a, 24) : 0;
        const double t0 = now_s(); const unsigned f0 = cellGcm_flip_request_count();
        for (;;) {
            /* threads come and go (a level load starts a few): often in the first minute, then once a second */
            usleep(now_s() - t00 < 60 ? 250000 : 1000000);
            const double t = now_s();
            if (t - t0 >= secs - 0.05) break;
            main_busy();
            sweep(s_bits);
        }
        if (!stats) continue;
        const unsigned f = cellGcm_flip_request_count() - f0;
        report(step, bits, a, na, now_s() - t0, f);
        report_waits(f);
    }
    return nullptr;
}

static void settings_read(void)
{
    const char* e = getenv("TOD_CPUS");
    const bool off = e && *e == '0';
    if (const char* h = getenv("TOD_CPU_HIDE")) s_hide = strtoul(h, nullptr, 0);
    if (!off) sets_init();
    const char* p = getenv("TOD_PERF");
    int bits = p && *p ? (int)strtol(p, nullptr, 0) : kDefaultBits;
    if (off) bits &= ~(P_PLACE | P_HELP | P_LEND | P_PIN);
    if (const char* u = getenv("TOD_LEND_LONG")) if (atoi(u) >= 0) s_lend_long = (uint64_t)atoi(u);
    if (const char* u = getenv("TOD_LEND_NAP")) if (atoi(u) > 0 && atoi(u) < 1000) s_nap_us = atoi(u);
    if (const char* u = getenv("TOD_LEND_US")) if (atoi(u) > 0) s_lend_after = (uint64_t)atoi(u);
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(s_tps));
    if (!s_tps) s_tps = 19200000;
    bits = place_mask(bits);
    s_bits = bits;
    g_spu_raw_pause_us = (bits & (P_RAW | P_RAWLITTLE)) ? 300 : -1;
    g_audio_pace_clock = (bits & P_PACE) ? 1 : 0;
    const bool stats = getenv("TOD_PERF_AB") || getenv("TOD_PERF_STATS");
    s_wait_on = (bits & (P_LEND | P_HALT)) || stats;
    if (stats) setenv("AUDIO_GAPS", "40", 0);   /* counts them; 40 of them logged one by one */
    printf("[android] TOD_PERF %d:%s%s%s%s%s%s\n", bits, bits & P_PLACE ? " fastest core for the main thread," : "",
           bits & P_HELP ? " helpers on the small cores," : "", bits & P_RAW ? " long collision spin," : "",
           bits & P_PACE ? " sound read by the clock," : "", bits & P_LEND ? " core lent to the awaited job," : "", bits & P_PIN ? " main thread pinned," : "");
    if (bits & P_HALT) printf("[android] TOD_PERF: the main thread's waits for jobs %s\n", s_halt_ok ? "halt its core" : "poll (no event stream here)");
    if (bits & P_LIGHT) printf("[android] TOD_PERF: light threads (other PPU threads, SPURS kernels) may use the small cores too\n");
    if (bits & P_SPILL) printf("[android] TOD_PERF: the other busy threads may use the small cores too\n");
    if (bits & P_RAWLITTLE) printf("[android] TOD_PERF: raw collision SPUs on the small cores, long spin\n");
    if (const char* v = getenv("TOD_PRIO_LANE")) s_prio_lane = atoi(v);
    if (const char* v = getenv("TOD_PRIO_OTHER")) s_prio_other = atoi(v);
    if (const char* v = getenv("TOD_PRIO_AUDIO")) s_prio_audio = atoi(v);
    if (bits & P_AUDIO) printf("[android] TOD_PERF: the SPURS audio synth thread at nice %d\n", s_prio_audio);
    if (bits & P_PRIO) printf("[android] TOD_PERF: job lanes and collision SPUs at nice %d, walker / recorder / audio at %d\n", s_prio_lane, s_prio_other);
}

/* On the guest's main thread, after tod.ini (0.3.21's first build read the switches before it: they never arrived). */
void tod_cpus_start(void)
{
    settings_read();
    s_main_tid = (long)gettid();
    prctl(PR_SET_NAME, "ppu main", 0, 0, 0);
    if (s_top >= 0) set_aff(0, &s_fast);
    if (s_top < 0 && !getenv("TOD_PERF_AB") && !getenv("TOD_PERF_STATS")) return;   /* TOD_CPUS=0: nothing to keep up */
    pthread_t t; pthread_attr_t at;
    pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_create(&t, &at, cpus_thread, nullptr);
    pthread_attr_destroy(&at);
}
