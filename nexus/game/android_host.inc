/* Android start-up and thread placement: included by main.cpp under __ANDROID__ (RACiT 0.3.43's main.cpp part, its
 * own file here so main.cpp stays close to the Windows one). The measurements quoted below are A Crack in Time's. */
/* ---------------------------------------------------------------------------
 * Android launch
 *
 * Everything lives in the app's external files directory, which needs no
 * storage permission and is reachable over adb / USB file transfer:
 *
 *   <files>/PS3_GAME/PARAM.SFO
 *   <files>/PS3_GAME/USRDIR/EBOOT.elf      (the decrypted EBOOT.ELF)
 *   <files>/PS3_GAME/USRDIR/packed/...     (and built/..., as on the disc)
 *   <files>/dev_hdd0/                      (created by the game's install step)
 *   <files>/env.txt                        optional KEY=VALUE overrides
 *   <files>/log.txt                        written only if <files>/debug exists
 * -----------------------------------------------------------------------*/
static char s_android_eboot[1024];
static FILE* s_android_log;   /* log.txt while the launcher's Logging is on, else null (logcat) */
static pthread_t s_android_log_thread;
static bool s_android_log_started;

/* A line from the log pump itself: written past the pipe it drains, which a
 * write to stderr could fill and block on. */
static void android_log_direct(const char* line)
{
    if (s_android_log) { fputs(line, s_android_log); fputc('\n', s_android_log); }
    else __android_log_write(ANDROID_LOG_INFO, "racacit", line);
}

/* Host threads named after what the runtime says they are, so a profiler,
 * `top -H` and the companion's status page show "PPU main thread" or
 * "spu w2.0" rather than the process name sixty times over. Fed the log
 * lines that announce them: "[hosttid] <tid> <role>" and the pair
 * "[SYS] sys_ppu_thread_create tid=<n> name="<guest name>"" ...
 * "[THREAD <n>] host thread started, ... hosttid=<tid>". */
extern "C" void racacit_perf_thread(unsigned long tid, const char* name);   /* android_companion.cpp */
static cpu_set_t s_cpus_others, s_cpus_fast, s_cpus_little;
static int s_cpus_others_on, s_top_cpu, s_swap_ok, s_spread;
extern "C" { extern int g_racacit_main_core_own; }   /* android_companion.cpp: the main thread has a core of its own */
/* The small cores, for everything else placed there (s_cpus_spare: the file streaming threads, helpers,
 * the audio threads, the main thread's core-swap waits). The SPU lanes stay on the mid cores (s_cpus_others):
 * collision lanes on small cores of their own (v113-android.49, RACACIT_COLL_LITTLE: 30.4 -> 17.9 fps) and
 * lanes spilling onto the small cores (v121-android.63b, RACACIT_SPU_SPILL: ~4% worse twice) measured as
 * losses and were removed (0.2.0.53 cleanup). */
static cpu_set_t s_cpus_spare;
/* The threads "[sched]" reports (racacit_sched_thread): the main thread, the SPU lanes, the render
 * threads and the first SPURS kernel (sound). Filled as they are named, before it reads them. */
static struct { volatile long tid; char name[16]; } s_sched_th[16];
static volatile int s_sched_n;
extern "C" void racacit_profiler_start(const char* files_dir);             /* android_profiler.cpp */
static void android_name_thread(const char* line)
{
    static char s_guest[256][16];   /* guest thread id -> its name */
    unsigned long tid = 0; char name[16] = "";
    const char* p;
    if (!strncmp(line, "[hosttid] ", 10)) {
        char* end; tid = strtoul(line + 10, &end, 10);
        while (*end == ' ') end++;
        unsigned w, s;
        if (sscanf(end, "spurs lane wid=%u spu=%u", &w, &s) == 2) snprintf(name, sizeof name, "spu w%u.%u", w, s);
        else snprintf(name, sizeof name, "%s", end);
    } else if (!strncmp(line, "[SYS] sys_ppu_thread_create tid=", 32)) {
        unsigned g = (unsigned)strtoul(line + 32, NULL, 10);
        if ((p = strstr(line, "name=\"")) && g < 256) {
            p += 6; size_t i = 0;
            while (p[i] && p[i] != '"' && i < 15) { s_guest[g][i] = p[i]; i++; }
            s_guest[g][i] = 0;
        }
        return;
    } else if (!strncmp(line, "[THREAD ", 8) && (p = strstr(line, "hosttid="))) {
        unsigned g = (unsigned)strtoul(line + 8, NULL, 10);
        tid = strtoul(p + 8, NULL, 10);
        if (g < 256 && s_guest[g][0]) snprintf(name, sizeof name, "%s", s_guest[g]);
        else snprintf(name, sizeof name, "ppu thread %u", g);
    }
    if (!tid || !name[0]) return;
    char path[64]; snprintf(path, sizeof path, "/proc/self/task/%lu/comm", tid);
    if (FILE* f = fopen(path, "w")) { fputs(name, f); fclose(f); }
    racacit_perf_thread(tid, name);
    {   /* for "[sched]": the main thread, the lanes, the render threads, the sound kernel */
        static int s_kern_seen;
        const int want = !strncmp(name, "PPU main", 8) || !strncmp(name, "spu w", 5) || !strncmp(name, "rsx", 3) ||
                         (!strcmp(name, "spurs kernel") && !s_kern_seen++);
        const int k = s_sched_n;
        if (want && k < 16) {
            snprintf(s_sched_th[k].name, sizeof s_sched_th[k].name, "%s", name);
            __atomic_store_n(&s_sched_th[k].tid, (long)tid, __ATOMIC_RELEASE);
            __atomic_store_n(&s_sched_n, k + 1, __ATOMIC_RELEASE);
        }
    }
    /* The first SPURS kernel is the sound synthesizer's. It stays on the shared cores: on the top core it keeps up at
     * loud moments, but where the main thread is the limit that costs far more (the moon: 37 fps shared, 33 and 27
     * with it beside or on the top core), and on the small cores it was ~4% worse (0.2.0.39). RACACIT_SOUND_CPU,
     * which chose among those, was removed in the 0.2.0.53 cleanup. */
    /* The game's file-streaming threads (FIOS: "fios mediathread" x7, "fios scheduler" x3) go to
     * the small cores, which no other game thread uses. They sleep in timed lwcond waits and wake
     * at every timeout: in the .35 [sched] they ran 33 ms a second between them and sat runnable
     * 1.1-1.6 s a second on the four shared cores (oversubscribed about 2x in play), every wake a
     * chance to preempt the render thread or an SPU lane (nice -5, above both). On the idle small
     * cores they run as soon as they wake. RACACIT_FIOS_LITTLE=0: the shared cores, as before.
     * v113-android.37. */
    static const int s_fios_little = [] { const char* e = getenv("RACACIT_FIOS_LITTLE"); return !(e && *e == '0'); }();
    /* The two threads that feed the sound synthesizer may use the small cores as well as the mid
     * ones. They are light (19 ms a second at Axiom City) but every block of sound waits for them,
     * and on the full mid cores syn_tick_timer waited 62 ms a second for its 19. The SPU that makes
     * the sound stays on the mid cores. RACACIT_SOUND_LIGHT=0: the mid cores only, as before. */
    static const int s_sound_light = [] { const char* e = getenv("RACACIT_SOUND_LIGHT"); return !(e && *e == '0'); }();
    if (s_fios_little && s_cpus_others_on && CPU_COUNT(&s_cpus_spare) > 0 && !strncmp(name, "fios", 4)) {
        sched_setaffinity((pid_t)tid, sizeof s_cpus_spare, &s_cpus_spare);
    } else if (s_sound_light && s_cpus_others_on && CPU_COUNT(&s_cpus_spare) > 0 &&
               (!strncmp(name, "syn_tick_timer", 14) || !strncmp(name, "snd_stream", 10))) {
        cpu_set_t set; CPU_OR(&set, &s_cpus_others, &s_cpus_spare);
        sched_setaffinity((pid_t)tid, sizeof set, &set);
    } else if (s_cpus_others_on && strncmp(name, "PPU main", 8)) {
        sched_setaffinity((pid_t)tid, sizeof s_cpus_others, &s_cpus_others);
    }
    /* The timer slack each busy thread really has (android_setup sets 1 ns
     * before they start), so a log shows that it took. */
    static int s_slack_lines;
    if (s_slack_lines < 12 && (!strncmp(name, "PPU main", 8) || !strncmp(name, "rsx", 3) ||
                               !strncmp(name, "spu w", 5) || !strncmp(name, "spurs", 5))) {
        snprintf(path, sizeof path, "/proc/self/task/%lu/timerslack_ns", tid);
        unsigned long long ns = 0;
        if (FILE* f = fopen(path, "r")) { if (fscanf(f, "%llu", &ns) != 1) ns = 0; fclose(f); }
        char msg[96];
        snprintf(msg, sizeof msg, "[android] %s: timer slack %llu ns", name, ns);
        android_log_direct(msg);
        s_slack_lines++;
    }
}

static bool android_log_pump_start(int fd, FILE* file)
{
    /* stdout/stderr -> logcat (tag "racacit"), or into log.txt when one was
     * asked for. Line-buffered through a pipe drained by one thread, a block
     * per read (a byte per read was a syscall per character, and a writer
     * blocks once the pipe is full). Both ways the lines that announce host
     * threads name them: with log.txt written directly, as before 0.14, no
     * thread was named and the performance hint session never started. */
    s_android_log = file;
    const int err = pthread_create(&s_android_log_thread, NULL, [](void* arg) -> void* {
        const int read_fd = static_cast<int>(reinterpret_cast<intptr_t>(arg));
        char line[1024]; size_t n = 0; char chunk[4096]; ssize_t got;
        for (;;) {
            got = read(read_fd, chunk, sizeof chunk);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) break;
            for (ssize_t i = 0; i < got; i++) {
                const char c = chunk[i];
                if (c != '\n' && n < sizeof line - 1) { line[n++] = c; continue; }
                line[n] = 0;
                /* Another thread's print can run into the line: a thread missed here is left
                 * unnamed, and free to take the core kept for the main thread. */
                if (const char* ann = strstr(line, "[hosttid] ")) android_name_thread(ann);
                else if (const char* th = strstr(line, "[THREAD ")) android_name_thread(th);
                else if (line[0] == '[') android_name_thread(line);
                if (s_android_log || !strstr(line, "sys_memory] allocate")) android_log_direct(line);
                n = 0;
                if (c != '\n') line[n++] = c;
            }
        }
        if (n) {
            line[n] = 0;
            android_log_direct(line);
        }
        close(read_fd);
        return NULL;
    }, reinterpret_cast<void*>(static_cast<intptr_t>(fd)));
    s_android_log_started = err == 0;
    if (!s_android_log_started) s_android_log = nullptr;
    return s_android_log_started;
}

static void android_drain_startup_log()
{
    fflush(stdout);
    fflush(stderr);
    if (!s_android_log_started) return;

    /* Stop both writers before joining. Other game threads can still write
     * during startup, so keep their descriptors valid until the process exits. */
    const int sink = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (sink < 0) return;
    const bool stdout_closed = dup2(sink, STDOUT_FILENO) >= 0;
    const bool stderr_closed = dup2(sink, STDERR_FILENO) >= 0;
    close(sink);
    if (!stdout_closed || !stderr_closed) return;
    pthread_join(s_android_log_thread, nullptr);
    s_android_log_started = false;
    if (s_android_log) fflush(s_android_log);
}

#ifdef RACIT_PGO_GEN
/* Profile-guided build, first stage: the counters to a file every 20 s, since Android
 * kills the process rather than letting it exit. */
extern "C" int __llvm_profile_write_file(void);
extern "C" void __llvm_profile_set_filename(const char*);
extern "C" void __llvm_profile_reset_counters(void);
static void* android_pgo_thread(void*)
{
    for (;;) {
        sleep(20);
        const int r = __llvm_profile_write_file();
        __llvm_profile_reset_counters();
        char msg[64]; snprintf(msg, sizeof msg, "[pgo] counters written: %d", r);
        android_log_direct(msg);
    }
    return NULL;
}
static void android_pgo_start(const char* base)
{
    static char path[600];
    snprintf(path, sizeof path, "%s/pgo_%%m.profraw", base);
    __llvm_profile_set_filename(path);
    pthread_t t;
    pthread_create(&t, NULL, android_pgo_thread, NULL);
}
#endif

/* The game on the device's fast cores. Left to itself the scheduler gave its threads the small
 * ones for about a tenth of their time: a third of the speed, and the main thread waits on the
 * slowest job of the frame. Fast = at least half the top core's capacity. RACACIT_CPUS=0: all
 * cores; 2: the top core only for the main thread as well, when four others remain.
 * With under four fast cores (2 big + 6 small is common in midrange phones) the game's three to
 * four cores of work does not fit on them: only the main thread stays there, the rest may use
 * every core. RACACIT_TEST_FAST=<n> counts only the n strongest as fast, to test that. */
static void android_cpu_policy(void)
{
    const char* e = getenv("RACACIT_CPUS");
    const int mode = e && *e ? atoi(e) : 2;
    if (mode <= 0) return;
    long cap[CPU_SETSIZE]; long top = 0; int top_cpu = -1, n = 0;
    for (int c = 0; c < CPU_SETSIZE && c < 32; c++) {
        char path[96]; long v = 0;
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpu_capacity", c);
        FILE* f = fopen(path, "r");
        if (!f) break;
        if (fscanf(f, "%ld", &v) != 1) v = 0;
        fclose(f);
        cap[c] = v; n = c + 1;
        if (v >= top) { top = v; top_cpu = c; }
    }
    if (!top) return;
    if (const char* tf = getenv("RACACIT_TEST_FAST")) {
        long keep = atol(tf), seen = 0;
        for (int c = n - 1; c >= 0; c--) { if (seen >= keep) cap[c] = 0; else if (cap[c]) seen++; }
    }
    cpu_set_t fast; CPU_ZERO(&fast); CPU_ZERO(&s_cpus_others); CPU_ZERO(&s_cpus_little);
    int nfast = 0, nothers = 0, nlittle = 0;
    for (int c = 0; c < n; c++) {
        if (cap[c] * 2 < top) { if (cap[c]) { CPU_SET(c, &s_cpus_little); nlittle++; } continue; }
        CPU_SET(c, &fast); nfast++;
        if (c != top_cpu) { CPU_SET(c, &s_cpus_others); nothers++; }
    }
    if (nfast >= 1 && nfast < n) sched_setaffinity(0, sizeof fast, &fast);
    s_cpus_fast = fast;
    /* 1+3+4 phones (SD 8 Gen 1 / 888 / 865, 7+ Gen 2, Tensor G2, Dimensity 9000-9200) keep the top core for the main thread
     * too: on Tools of Destruction (same threads) an emulated 1+3+3 Thor went 21 -> 32 fps with it (2026-12-19, TOD_CPU_HIDE).
     * RACACIT_CPUS_THREE_MID=0 = the old rule (four other fast cores needed). Not measured in this game yet. */
    const char* three_mid = getenv("RACACIT_CPUS_THREE_MID");
    s_cpus_others_on = mode == 2 && (nothers >= 4 || (nothers >= 3 && nlittle >= 2 && !(three_mid && three_mid[0] == '0')));
    s_top_cpu = top_cpu;
    g_racacit_main_core_own = s_cpus_others_on;
    /* The core swap (below) needs the top core kept for the main thread, and small cores that
     * no game thread uses for the main thread to wait on meanwhile. */
    s_swap_ok = s_cpus_others_on && nlittle > 0 && top_cpu >= 0;
    const int spread = nfast < 4 && nfast < n;
    s_spread = spread;
    if (spread) {
        CPU_ZERO(&s_cpus_others);
        for (int c = 0; c < n; c++) CPU_SET(c, &s_cpus_others);
        s_cpus_others_on = 1;
    }
    char msg[96];
    snprintf(msg, sizeof msg, "[android] cpus: %d fast of %d, mode %d, %s", nfast, n, mode,
             spread ? "main thread on the fast ones, the rest anywhere"
                    : s_cpus_others_on ? "top core kept for the main thread" : "top core shared");
    android_log_direct(msg);
    s_cpus_spare = s_cpus_little;
}

/* ---------------------------------------------------------------------------
 * Core swap (RACACIT_CORE_SWAP=1; RACACIT_AB=<s> alternates it off and on)
 *
 * In a heavy scene the main thread spends about two thirds of each frame waiting on SPU jobs
 * (racacit_wait_poll), and those jobs run one after another on the mid cores while the top core,
 * the fastest by far, holds the main thread's wait. With the swap, a wait that has lasted
 * RACACIT_SWAP_AFTER_US (150) moves the main thread to a small core to go on waiting there, and
 * the lane most likely running the job (awake, and woken last: spu_lanes.h) to the top core. When
 * the wait ends both go back, the lane first. A lane that goes to sleep meanwhile hands the top
 * core to the next one woken, at most four times a wait. Only the main thread swaps, and only
 * where the top core is kept for it and small cores exist (s_swap_ok).
 * ---------------------------------------------------------------------------*/
#include "spu_lanes.h"
#include "../tools/ps3recomp/runtime/platform/racacit_diag.h"
extern "C" { volatile int g_racacit_core_swap; long g_racacit_main_tid; }
static unsigned long long s_swap_after_tb = 150ull * 80u;   /* timebase ticks (79.8 MHz) */
static unsigned long s_swap_n[4];   /* swapped waits, picks, lanes moved back (relaxed atomics: the A/B thread reads them) */
#define SWAP_COUNT(k) __atomic_fetch_add(&s_swap_n[k], 1ul, __ATOMIC_RELAXED)
static thread_local int t_swap_lane = -1, t_swap_main, t_swap_picks, t_is_main = -1;
static thread_local long t_lend_tid;   /* the render thread that has the top core (racacit_lend_poll), 0 = none */
static void swap_aff(long tid, const cpu_set_t* set) { sched_setaffinity((pid_t)tid, sizeof *set, set); }

/* Collision jobs on the main thread's core (RACACIT_COLOC, v113-android.17 and .23-.26) were taken
 * out in .36: measured worse both times -- .17 Space Sector 1 at 11-12 fps (the co-located lanes
 * got ~5% of the top core), .26 the title screen and menus 60 -> 43-45 fps. The collision fibers
 * (spu_drain.c, RACACIT_COLL_FIBER=1) are the form of that idea still being worked on. */
extern "C" { extern volatile int g_racacit_fibers_live; extern volatile unsigned long g_racacit_fiber_n[4]; }   /* spu_drain.c */
extern "C" { extern volatile unsigned long g_racacit_fiber_k[3][9]; }   /* spu_drain.c: the same by job (v113-android.44) */
extern "C" { volatile int g_racacit_main_off_top; }   /* 1 while the core swap has the main thread on the small cores */
extern "C" { void racacit_ib2_report(char* out, int cap); extern volatile unsigned long g_racacit_ib2[20]; }

extern "C" { volatile int g_racacit_top_off; }   /* racacit_top_core_off, below */

/* 0.2.1 (thermal_gov.cpp step 2b, RACACIT_TEMP_TOP_OFF, on unless 0): the fastest core left idle while the device
 * is hot. On the Thor the X3 heats its own sensor (cpu-1-9) to 87-89 C running anything at all at 3.19 GHz (a busy
 * loop alone, thermal/coremap_20261205.txt), and the kernel refuses a clock ceiling, so the only way to cool it is
 * to run nothing there. off = 1: no core swap or lending starts (both check g_racacit_top_off), a lent core comes
 * back, the main thread stops treating a core as its own (no WFE, no spin-to-deadline polls: stubs.cpp,
 * sys_timer.c -- on a shared mid core they would take time from the SPU lanes), and every thread of the game that
 * may run on the top core loses it (the main thread's home becomes the mid cores). off = 0 puts back each mask
 * that nobody changed meanwhile, the main thread to the fast set, then lets the swap and lending run again.
 * off = 2: only the main thread re-checked (each tick while off). Called by the thermal thread only. Returns the
 * threads moved. */
static struct { long tid; cpu_set_t mask; } s_topoff_saved[256];
static int s_topoff_n;
extern "C" int racacit_top_core_ok(void) { return s_cpus_others_on && !s_spread && s_top_cpu >= 0 && CPU_COUNT(&s_cpus_others) >= 2; }
extern "C" int racacit_top_core_off(int off)
{
    if (!racacit_top_core_ok()) return 0;
    int moved = 0;
    const long main_tid = g_racacit_main_tid;
    if (off == 2) {
        /* each thermal tick while off: a core swap that was ending as the move ran may have put the main thread
         * back on the top core (racacit_swap_end read g_racacit_top_off just before it was set) */
        if (!main_tid || __atomic_load_n(&g_racacit_main_off_top, __ATOMIC_ACQUIRE)) return 0;
        cpu_set_t m; CPU_ZERO(&m);
        if (sched_getaffinity((pid_t)main_tid, sizeof m, &m) != 0 || !CPU_ISSET(s_top_cpu, &m)) return 0;
        return sched_setaffinity((pid_t)main_tid, sizeof s_cpus_others, &s_cpus_others) == 0;
    }
    if (off) {
        __atomic_store_n(&g_racacit_top_off, 1, __ATOMIC_SEQ_CST);
        __atomic_store_n(&g_racacit_main_core_own, 0, __ATOMIC_RELAXED);
        s_topoff_n = 0;
        if (DIR* d = opendir("/proc/self/task")) {
            while (struct dirent* e = readdir(d)) {
                const long tid = atol(e->d_name);
                if (tid <= 0) continue;
                cpu_set_t m; CPU_ZERO(&m);
                if (sched_getaffinity((pid_t)tid, sizeof m, &m) != 0 || !CPU_ISSET(s_top_cpu, &m)) continue;
                if (tid != main_tid && s_topoff_n < (int)(sizeof s_topoff_saved / sizeof s_topoff_saved[0])) {
                    s_topoff_saved[s_topoff_n].tid = tid; s_topoff_saved[s_topoff_n].mask = m; s_topoff_n++;
                }
                if (tid == main_tid) m = s_cpus_others;
                else { CPU_CLR(s_top_cpu, &m); if (CPU_COUNT(&m) == 0) m = s_cpus_others; }   /* (a lane the swap had put there) */
                if (sched_setaffinity((pid_t)tid, sizeof m, &m) == 0) moved++;
            }
            closedir(d);
        }
        /* the main thread in a core swap right now (on the small cores, so not seen above): racacit_swap_end
         * sends it to the mid cores instead of the top one */
    } else {
        for (int i = 0; i < s_topoff_n; i++) {
            const cpu_set_t& was = s_topoff_saved[i].mask;
            if (CPU_COUNT(&was) <= 1) continue;   /* only the top core: a swap's, not a home */
            cpu_set_t now_m, expect = was; CPU_ZERO(&now_m);
            CPU_CLR(s_top_cpu, &expect);
            if (sched_getaffinity((pid_t)s_topoff_saved[i].tid, sizeof now_m, &now_m) != 0 || !CPU_EQUAL(&now_m, &expect)) continue;
            if (sched_setaffinity((pid_t)s_topoff_saved[i].tid, sizeof was, &was) == 0) moved++;
        }
        s_topoff_n = 0;
        if (main_tid && !__atomic_load_n(&g_racacit_main_off_top, __ATOMIC_ACQUIRE) &&
            sched_setaffinity((pid_t)main_tid, sizeof s_cpus_fast, &s_cpus_fast) == 0) moved++;
        __atomic_store_n(&g_racacit_main_core_own, s_cpus_others_on, __ATOMIC_RELAXED);
        __atomic_store_n(&g_racacit_top_off, 0, __ATOMIC_SEQ_CST);
    }
    return moved;
}

/* v121-android.65 (RACACIT_SWAP_FIBERS, on unless 0): the swap also while collision fibers are live.
 * It was off then because the main thread runs the fibers. The owner's 2026-11-17 Agorian Arena fights
 * (.63/.64 profile_raw) say what that cost: the main thread's samples were 33% racacit_fiber_ready polls
 * and 20% usleep spins and almost no fiber code, while it waited 300-525 ms a second on SPU jobs (each
 * 3-5x its calm length: 4244aa02 0.29 -> 1.69 ms) and the lanes queued 0.7-2.1 s a second for the mid
 * cores -- the top core spinning, the jobs it waits for crowded. With fibers live the collision lane is
 * parked on the main thread's records, so it is never the pick; the lane whose job started last is. */
static int swap_with_fibers(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_SWAP_FIBERS"); on = !(e && *e == '0'); }
    return on;
}
extern "C" void racacit_swap_poll(unsigned long long waited_tb)
{
    if (!g_racacit_core_swap || !s_swap_ok || waited_tb < s_swap_after_tb) return;
    if (__atomic_load_n(&g_racacit_top_off, __ATOMIC_ACQUIRE)) return;   /* the top core is left idle while hot */
    const int fibers = __atomic_load_n(&g_racacit_fibers_live, __ATOMIC_ACQUIRE) > 0;
    if (fibers && !swap_with_fibers()) return;   /* the main thread runs the collision fibers */
    if (t_is_main < 0) t_is_main = g_racacit_main_tid && (long)gettid() == g_racacit_main_tid;
    if (!t_is_main) return;
    if (t_swap_lane >= 0 && !__atomic_load_n(&g_racacit_lanes[t_swap_lane].asleep, __ATOMIC_ACQUIRE)) return;
    if (t_swap_picks >= 4) return;
    const int n = g_racacit_nlanes < RACACIT_LANES ? g_racacit_nlanes : RACACIT_LANES;
    /* A lane awake in a collision job the main thread hands records to (spu_lanes.h): most of the
     * main thread's waits are on its records. Else the lane whose job started last (spu_drain.c
     * spu_job_time_begin): the main thread submits a job and then waits on it. Else the awake
     * lane woken last. */
    int best = -1; unsigned long long bw = 0;
    if (!fibers)
    for (int i = 0; i < n; i++) {
        const racacit_lane& L = g_racacit_lanes[i];
        if (L.tid && L.critical && !__atomic_load_n(&L.asleep, __ATOMIC_ACQUIRE)) { best = i; break; }
    }
    if (best < 0)
        for (int i = 0; i < n; i++) {
            const racacit_lane& L = g_racacit_lanes[i];
            const unsigned long long j = L.job;
            if (fibers && L.critical) continue;
            if (L.tid && j && (best < 0 || j > bw)) { best = i; bw = j; }
        }
    if (best < 0)
        for (int i = 0; i < n; i++) {
            const racacit_lane& L = g_racacit_lanes[i];
            if (fibers && L.critical) continue;
            if (!L.tid || __atomic_load_n(&L.asleep, __ATOMIC_ACQUIRE)) continue;
            if (best < 0 || L.woke > bw) { best = i; bw = L.woke; }
        }
    if (best == t_swap_lane) return;
    if (t_swap_lane >= 0) {
        swap_aff(g_racacit_lanes[t_swap_lane].tid, &s_cpus_others);
        SWAP_COUNT(2); t_swap_lane = -1;
    }
    if (best < 0) return;
    if (!t_swap_main) {
        swap_aff(0, &s_cpus_spare); t_swap_main = 1;   /* off the top core first */
        __atomic_store_n(&g_racacit_main_off_top, 1, __ATOMIC_RELAXED);
        SWAP_COUNT(0);
    }
    cpu_set_t top; CPU_ZERO(&top); CPU_SET(s_top_cpu, &top);
    swap_aff(g_racacit_lanes[best].tid, &top);
    t_swap_lane = best; t_swap_picks++; SWAP_COUNT(1);
}

/* racacit_pin_main (v113-android.14, removed in .15): the main thread pinned to the top core alone,
 * so a swap's return took one affinity call instead of two. Threads inherit their creator's
 * affinity, and the ones the main thread creates that are not placed by name (the cellAudio mixer
 * among them) were held to the top core beside it: the game's sound ran at 62% speed. */

/* The wait for the visibility counts (func_00611568): no SPU job is due then, the counts are, and before the GPU can
 * give them the backend worker has to finish recording the frame that asks for them (Thor, 2026-12-22: on a mid core
 * 59 % of the time the main thread slept here). So that thread gets the top core until the counts are in. */
static void racacit_lend_poll(unsigned long long waited_tb)
{
    if (!g_racacit_core_swap || !s_swap_ok || waited_tb < s_swap_after_tb || t_lend_tid || t_swap_main) return;
    if (__atomic_load_n(&g_racacit_top_off, __ATOMIC_ACQUIRE)) return;
    long tid = 0;
    for (int i = 0, n = __atomic_load_n(&s_sched_n, __ATOMIC_ACQUIRE); i < n && i < 16; i++)
        if (!strncmp(s_sched_th[i].name, "rsx backend", 11)) tid = __atomic_load_n(&s_sched_th[i].tid, __ATOMIC_ACQUIRE);
    if (!tid) return;
    swap_aff(0, &s_cpus_spare); t_swap_main = 1;   /* off the top core first */
    __atomic_store_n(&g_racacit_main_off_top, 1, __ATOMIC_RELAXED);
    cpu_set_t top; CPU_ZERO(&top); CPU_SET(s_top_cpu, &top);
    swap_aff(tid, &top);
    t_lend_tid = tid; SWAP_COUNT(0);
}

extern "C" void racacit_swap_end(void)
{
    t_swap_picks = 0;
    if (t_lend_tid) { swap_aff(t_lend_tid, &s_cpus_others); t_lend_tid = 0; }
    if (t_swap_lane >= 0) {
        swap_aff(g_racacit_lanes[t_swap_lane].tid, &s_cpus_others);
        t_swap_lane = -1;
    }
    if (t_swap_main) {
        /* Straight to the top core (a move into a wider set may land on any core of it), then
         * the set the main thread had. (Its home stays the fast set: see racacit_pin_main.)
         * While the top core is left idle (racacit_top_core_off): the mid cores. */
        if (__atomic_load_n(&g_racacit_top_off, __ATOMIC_ACQUIRE)) swap_aff(0, &s_cpus_others);
        else {
            cpu_set_t top; CPU_ZERO(&top); CPU_SET(s_top_cpu, &top);
            swap_aff(0, &top);
            swap_aff(0, &s_cpus_fast);
        }
        t_swap_main = 0;
        __atomic_store_n(&g_racacit_main_off_top, 0, __ATOMIC_RELAXED);
    }
}

/* 0.2.0.13 (RACACIT_FIBER_TOP, on unless 0): spu_drain.c calls this right before the main thread runs a
 * collision fiber. With fibers live the swap (swap_with_fibers) moves the main thread to the small cores
 * once a wait has had nothing to run for a while, and lends the top core to another lane until the wait
 * ends -- so a fiber that became ready meanwhile (CollBroad's compute burst in the 2A7F1C wait) ran on a
 * small core. Here the main thread goes back to the top core first, and makes no more swaps in this wait
 * (racacit_wait_begin's racacit_swap_end resets the count). "[sched]" core swap: "back for a fiber". */
extern "C" void racacit_fiber_top_hook(void)
{
    if (!__atomic_load_n(&g_racacit_main_off_top, __ATOMIC_RELAXED)) return;
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_FIBER_TOP"); on = !(e && *e == '0'); }
    if (!on) return;
    if (t_is_main < 0) t_is_main = g_racacit_main_tid && (long)gettid() == g_racacit_main_tid;
    if (t_is_main <= 0 || !t_swap_main) return;
    racacit_swap_end();
    t_swap_picks = 4;   /* (racacit_swap_poll: at most 4 a wait) */
    SWAP_COUNT(3);
}

/* For a helper thread whose timing does not matter (button_prompts.cpp's memory scans, the
 * A/B clock): the small cores, which no game thread uses, at a low priority, and a name for the
 * profiler. Unplaced, a helper inherits the fast cores from the thread that made it: the prompt
 * scans (100-220 ms of one core, five times in the first minute of each level; owner's .7 log,
 * Zolar) ran beside the SPU lanes, which the main thread waits on. */
/* v113-android.48: a light thread that wakes often, at its own (raised) priority, to the small cores:
 * the cellAudio mixer (~1,000 wakes a second at nice -16) and AAudio's callback thread. Made by game
 * threads, they inherited the fast set -- the top core included, which is the main thread's -- and
 * each wake took a core from the main thread or an SPU lane. 0 where there are no small cores kept
 * apart (then nothing changes). */
extern "C" int racacit_little_thread(void)
{
    if (!s_cpus_others_on || CPU_COUNT(&s_cpus_spare) == 0) return 0;
    return sched_setaffinity(0, sizeof s_cpus_spare, &s_cpus_spare) == 0;
}

extern "C" void racacit_background_thread(const char* name)
{
    if (name) prctl(PR_SET_NAME, name, 0, 0, 0);
    if (CPU_COUNT(&s_cpus_spare) > 0) sched_setaffinity(0, sizeof s_cpus_spare, &s_cpus_spare);
    setpriority(PRIO_PROCESS, (id_t)gettid(), 10);
}

/* A helper whose work the frame does not wait on directly but that should not lag either: the
 * Vulkan backend's pipeline builds (rsx_vulkan_backend.c, bursts of 30-370 ms each on a first
 * visit; 256 in the first minutes of the owner's .7 Zolar run). Made by the render thread, they
 * inherited its mid cores and took them from the SPU lanes; now the small cores too, never the top
 * one. background = 1: as racacit_background_thread. */
extern "C" void racacit_place_helper(const char* name, int background)
{
    if (background) { racacit_background_thread(name); return; }
    if (name) prctl(PR_SET_NAME, name, 0, 0, 0);
    if (!s_cpus_others_on || CPU_COUNT(&s_cpus_spare) == 0) return;
    cpu_set_t set; CPU_OR(&set, &s_cpus_others, &s_cpus_spare);
    sched_setaffinity(0, sizeof set, &set);
}
/* Such a helper while a draw waits for its work (the renderer's pipeline builders): the mid cores alone (fast), else as above. The
 * waiting thread's own core is idle then, and the picture stands until the build is done. (from rac-acit-android-dual, 2026-12-28) */
extern "C" void racacit_helper_cores(int tid, int fast)
{
    if (!s_cpus_others_on || CPU_COUNT(&s_cpus_spare) == 0) return;
    cpu_set_t set = s_cpus_others;
    if (!fast) CPU_OR(&set, &s_cpus_others, &s_cpus_spare);
    sched_setaffinity((pid_t)tid, sizeof set, &set);
}

/* RACACIT_AB=<seconds>: the core swap off and on in turn, that long each, and the frame rate and
 * the main thread's SPU-job waits of each phase in the log ("[ab]"), with running totals; the
 * companion's Status page shows the totals (g_racacit_ab). A phase under 5 fps (a load, a menu,
 * a movie) is left out of the totals. */
extern "C" { volatile long g_racacit_ab[6]; }   /* on, current mode, phases off, fps off x100, phases on, fps on x100 */
extern "C" unsigned cellGcm_flip_request_count(void);
extern "C" unsigned long long g_racacit_main_wait_ticks;   /* android_companion.cpp; racacit_fence_wait fills it */
/* The core swap also in the main thread's other two waits (racacit_queue_spin, racacit_count_wait below).
 * RACACIT_QUEUE_SWAP=0: only in the job fence's, as before. RACACIT_AB_WHAT=queue: RACACIT_AB alternates this alone. */
extern "C" { volatile int g_racacit_queue_swap = 1; }
/* 2026-12-29: the job that serves the queue main spins on waits awake (halted, WFE) for up to RACACIT_QUEUE_HALT_US (100;
 * 0 = off) on the queue's line before it sleeps: runtime/spu/spu_channels.c spu_lr_halt. RACACIT_AB_WHAT=halt: RACACIT_AB
 * alternates this alone. */
extern "C" { extern volatile uint32_t g_racacit_halt_line; extern volatile int g_racacit_halt_us; }
static int s_queue_halt_us;
static void queue_halt_start(void)
{
    const char* e = getenv("RACACIT_QUEUE_HALT_US");
    const long v = e && *e ? atol(e) : 100;
    s_queue_halt_us = (getauxval(AT_HWCAP) & (1ul << 2)) && v > 0 ? (int)(v < 2000 ? v : 2000) : 0;   /* HWCAP_EVTSTRM */
    g_racacit_halt_line = 0x00F50080u;   /* flags at +0x30, two index rings at +0x40 and +0x48 */
    g_racacit_halt_us = s_queue_halt_us;
}
static void* racacit_ab_thread(void* arg)
{
    const long secs = (long)(intptr_t)arg;
    const char* what_e = getenv("RACACIT_AB_WHAT");
    const int queue = what_e && !strcmp(what_e, "queue");
    const int halt = what_e && !strcmp(what_e, "halt");
    volatile int* const what = halt ? &g_racacit_halt_us : queue ? &g_racacit_queue_swap : &g_racacit_core_swap;
    if (queue || halt) g_racacit_core_swap = 1;
    racacit_background_thread("ab clock");
    double fr[2] = {0, 0}, sec[2] = {0, 0}, wt[2] = {0, 0}; long ph[2] = {0, 0};
    int mode = 0; *what = 0;
    g_racacit_ab[0] = 1;
    for (;;) {
        struct timespec a; clock_gettime(CLOCK_MONOTONIC, &a);
        const unsigned f0 = cellGcm_flip_request_count();
        const unsigned long long w0 = __atomic_load_n(&g_racacit_main_wait_ticks, __ATOMIC_RELAXED);
        const unsigned long n0[2] = { __atomic_load_n(&s_swap_n[0], __ATOMIC_RELAXED), __atomic_load_n(&s_swap_n[1], __ATOMIC_RELAXED) };
        sleep((unsigned)secs);
        struct timespec b; clock_gettime(CLOCK_MONOTONIC, &b);
        const double dt = (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9;
        const unsigned df = cellGcm_flip_request_count() - f0;
        const double wait_ms = (double)(__atomic_load_n(&g_racacit_main_wait_ticks, __ATOMIC_RELAXED) - w0) / 79800.0;
        const double fps = dt > 0 ? df / dt : 0;
        if (fps >= 5) { fr[mode] += df; sec[mode] += dt; wt[mode] += wait_ms; ph[mode]++; }
        char msg[400];
        snprintf(msg, sizeof msg, "[ab] %s %s: %.1f fps, %.1f ms a frame waiting on SPU jobs, %lu waits swapped, "
                 "%lu lane picks%s | totals: off %.2f fps (%ld phases, %.1f ms wait), on %.2f fps (%ld phases, %.1f ms wait)",
                 halt ? "queue lane waits awake" : queue ? "core swap in the queue and count waits" : "core swap", mode ? "on " : "off", fps, df ? wait_ms / df : 0.0,
                 __atomic_load_n(&s_swap_n[0], __ATOMIC_RELAXED) - n0[0], __atomic_load_n(&s_swap_n[1], __ATOMIC_RELAXED) - n0[1],
                 fps >= 5 ? "" : " (not counted)",
                 sec[0] > 0 ? fr[0] / sec[0] : 0.0, ph[0], fr[0] > 0 ? wt[0] / fr[0] : 0.0,
                 sec[1] > 0 ? fr[1] / sec[1] : 0.0, ph[1], fr[1] > 0 ? wt[1] / fr[1] : 0.0);
        android_log_direct(msg);
        g_racacit_ab[2] = ph[0]; g_racacit_ab[3] = sec[0] > 0 ? (long)(fr[0] / sec[0] * 100) : 0;
        g_racacit_ab[4] = ph[1]; g_racacit_ab[5] = sec[1] > 0 ? (long)(fr[1] / sec[1] * 100) : 0;
        mode ^= 1; *what = halt && mode ? s_queue_halt_us : mode; g_racacit_ab[1] = mode;
    }
    return NULL;
}

/* "[sched]" every 10 s (RACACIT_SCHED_STATS=0 off): for each key thread, ms a second on a core and
 * ms a second runnable but waiting for one (/proc/self/task/<tid>/schedstat). The four mid cores
 * carry the SPU lanes, the render threads and the sound kernel together; this says whether the
 * ones the main thread waits on are kept waiting for a core. */
static int s_sched_lines;   /* "[sched]" asked for (the thread may run for "[ib2]" alone) */
extern "C" volatile unsigned long g_spurs_solo_n[5];   /* cellSpurs.c */
static void* racacit_sched_thread(void*)
{
    racacit_background_thread("sched stats");
    unsigned long long run0[16] = {0}, wait0[16] = {0};
    long tid0[16] = {0};
    /* The threads the table above does not hold, by name, all threads of a name summed: the
     * sound feeders (.16 raised them), the cellAudio clock, the archive inflaters. */
    static const char* const k_more[] = { "cellAudio mix", "syn_tick_timer_", "snd_stream_thre", "fios mediathrea", "fios scheduler", "Bink Audio" };
    enum { NMORE = sizeof k_more / sizeof k_more[0], NTID = 96 };
    struct { long tid; int k; unsigned long long run, wait; } prev[NTID]; int nprev = 0;
    struct timespec a; clock_gettime(CLOCK_MONOTONIC, &a);
    for (;;) {
        sleep(10);
        struct timespec b; clock_gettime(CLOCK_MONOTONIC, &b);
        const double secs = (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9;
        a = b;
        char msg[1800]; int o = snprintf(msg, sizeof msg, "[sched] %.0f s, ms a second on a core / waiting for one (nice):", secs);
        const int n = __atomic_load_n(&s_sched_n, __ATOMIC_ACQUIRE);
        int shown = 0;
        for (int i = 0; i < n && i < 16 && o < (int)sizeof msg - 64; i++) {
            const long tid = __atomic_load_n(&s_sched_th[i].tid, __ATOMIC_ACQUIRE);
            char path[64]; snprintf(path, sizeof path, "/proc/self/task/%ld/schedstat", tid);
            unsigned long long run = 0, wait = 0;
            FILE* f = fopen(path, "r");
            if (!f) continue;
            const int ok = fscanf(f, "%llu %llu", &run, &wait) == 2;
            fclose(f);
            if (!ok) continue;
            errno = 0; const int nice = getpriority(PRIO_PROCESS, (id_t)tid);
            if (tid0[i] == tid && secs > 0)
                o += snprintf(msg + o, sizeof msg - o, " %s %.0f/%.0f (%d);", s_sched_th[i].name,
                              (double)(run - run0[i]) / 1e6 / secs, (double)(wait - wait0[i]) / 1e6 / secs, errno ? 99 : nice), shown++;
            tid0[i] = tid; run0[i] = run; wait0[i] = wait;
        }
        /* The named extras: scan the process's threads. */
        double mrun[NMORE] = {0}, mwait[NMORE] = {0}; int mn[NMORE] = {0}, mnice[NMORE];
        for (int k = 0; k < NMORE; k++) mnice[k] = 99;
        if (DIR* d = opendir("/proc/self/task")) {
            while (struct dirent* e = readdir(d)) {
                const long tid = atol(e->d_name);
                if (tid <= 0) continue;
                char path[64], comm[32] = "";
                snprintf(path, sizeof path, "/proc/self/task/%ld/comm", tid);
                if (FILE* f = fopen(path, "r")) { if (!fgets(comm, sizeof comm, f)) comm[0] = 0; fclose(f); }
                comm[strcspn(comm, "\n")] = 0;
                int k = 0;
                while (k < NMORE && strncmp(comm, k_more[k], strlen(k_more[k]))) k++;
                if (k == NMORE) continue;
                snprintf(path, sizeof path, "/proc/self/task/%ld/schedstat", tid);
                unsigned long long run = 0, wait = 0;
                FILE* f = fopen(path, "r");
                if (!f) continue;
                const int ok = fscanf(f, "%llu %llu", &run, &wait) == 2;
                fclose(f);
                if (!ok) continue;
                int j = 0;
                while (j < nprev && prev[j].tid != tid) j++;
                if (j < nprev && secs > 0) {
                    mrun[k] += (double)(run - prev[j].run) / 1e6 / secs;
                    mwait[k] += (double)(wait - prev[j].wait) / 1e6 / secs;
                }
                if (j == nprev && nprev < NTID) { prev[j].tid = tid; nprev++; }
                if (j < nprev) { prev[j].k = k; prev[j].run = run; prev[j].wait = wait; }
                mn[k]++;
                errno = 0; const int nice = getpriority(PRIO_PROCESS, (id_t)tid);
                if (!errno) mnice[k] = nice;
            }
            closedir(d);
        }
        for (int k = 0; k < NMORE && o < (int)sizeof msg - 80; k++)
            if (mn[k]) o += snprintf(msg + o, sizeof msg - o, " %s x%d %.0f/%.0f (%d);", k_more[k], mn[k], mrun[k], mwait[k], mnice[k]);
        /* Collision jobs as fibers (spu_drain.c): jobs, runs on the main thread, lane fallbacks, no slot. */
        { static unsigned long fn0[4]; unsigned long fn[4];
          for (int k = 0; k < 4; k++) fn[k] = __atomic_load_n(&g_racacit_fiber_n[k], __ATOMIC_RELAXED);
          if (fn[0] != fn0[0] && secs > 0 && o < (int)sizeof msg - 160)
              o += snprintf(msg + o, sizeof msg - o, " | collision fibers %.0f/s, run by the main thread %.0f/s, by their lane %.0f/s, no slot %lu",
                            (fn[0] - fn0[0]) / secs, (fn[1] - fn0[1]) / secs, (fn[2] - fn0[2]) / secs, fn[3] - fn0[3]);
          for (int k = 0; k < 4; k++) fn0[k] = fn[k]; }
        /* ...and by job: which of the two the main thread really runs, how each parks, and what its
         * lane does meanwhile (v113-android.44). */
        { static unsigned long fk0[3][9]; static const char* const k_job[3] = { "narrow", "broad", "other" };
          for (int j = 0; j < 3; j++) {
              unsigned long v[9]; int any = 0;
              for (int i = 0; i < 9; i++) { v[i] = __atomic_load_n(&g_racacit_fiber_k[j][i], __ATOMIC_RELAXED); any |= v[i] != fk0[j][i]; }
              if (any && secs > 0 && o < (int)sizeof msg - 260)
                  o += snprintf(msg + o, sizeof msg - o, " | %s: %.0f jobs/s, main %.0f/s, lane %.0f/s, parks %.0f/s on a line + %.0f/s polling (%.0f/s lane-only), lane sleeps %.0f/s, restarts in the fiber %.0f/s, left it %.0f/s",
                                k_job[j], (v[0] - fk0[j][0]) / secs, (v[1] - fk0[j][1]) / secs, (v[2] - fk0[j][2]) / secs, (v[3] - fk0[j][3]) / secs,
                                (v[4] - fk0[j][4]) / secs, (v[5] - fk0[j][5]) / secs, (v[6] - fk0[j][6]) / secs,
                                (v[7] - fk0[j][7]) / secs, (v[8] - fk0[j][8]) / secs);
              for (int i = 0; i < 9; i++) fk0[j][i] = v[i];
          } }
        /* The sound SPU, which schedules itself (cellSpurs.c, RACACIT_SPURS_HANDOFF). */
        { static unsigned long sp0[5]; unsigned long sp[5];
          for (int k = 0; k < 5; k++) sp[k] = __atomic_load_n(&g_spurs_solo_n[k], __ATOMIC_RELAXED);
          if (sp[0] != sp0[0] && secs > 0 && o < (int)sizeof msg - 160)
              o += snprintf(msg + o, sizeof msg - o, " | sound SPU: %.0f runs/s, %.0f with work, %.0f straight after another, %.0f for a posted job, %.0f waits/s",
                            (sp[0] - sp0[0]) / secs, (sp[1] - sp0[1]) / secs, (sp[2] - sp0[2]) / secs, (sp[3] - sp0[3]) / secs, (sp[4] - sp0[4]) / secs);
          for (int k = 0; k < 5; k++) sp0[k] = sp[k]; }
        /* v121-android.65: the core swap -- waits that moved the main thread off the top core, lanes given it. */
        { static unsigned long sw0[4]; unsigned long sw[4];
          for (int k = 0; k < 4; k++) sw[k] = __atomic_load_n(&s_swap_n[k], __ATOMIC_RELAXED);
          if (secs > 0 && o < (int)sizeof msg - 110)
              o += snprintf(msg + o, sizeof msg - o, " | core swap: %.0f waits/s, %.0f lanes/s to the top core, %.0f/s back for a fiber",
                            (sw[0] - sw0[0]) / secs, (sw[1] - sw0[1]) / secs, (sw[3] - sw0[3]) / secs);
          for (int k = 0; k < 4; k++) sw0[k] = sw[k]; }
        if (shown && s_sched_lines) android_log_direct(msg);
        /* The sound module's computed branches (spu_channels.c "[ib2]"): fast memo or slow walk, and why. */
        { if (g_racacit_ib2[0]) { char ib[900]; racacit_ib2_report(ib, (int)sizeof ib); android_log_direct(ib); } }
    }
    return NULL;
}

extern "C" void racacit_thermal_start(void);   /* thermal_gov.cpp */
static void android_swap_setup(void)
{
    /* "[sched]" off unless asked for (RACACIT_SCHED_STATS=1 or RACACIT_PROFILE=1: racacit_diag.h);
     * the same thread prints "[ib2]" when RACACIT_IB_STATS=1 counts it. */
    {   s_sched_lines = racacit_diag_switch("RACACIT_SCHED_STATS");
        const char* ib = getenv("RACACIT_IB_STATS");
        if (s_sched_lines || (ib && *ib == '1')) { pthread_t t; if (!pthread_create(&t, NULL, racacit_sched_thread, NULL)) pthread_detach(t); } }
    if (const char* e = getenv("RACACIT_SWAP_AFTER_US")) s_swap_after_tb = (unsigned long long)atol(e) * 80u;
    const char* ab = getenv("RACACIT_AB");
    const char* cs = getenv("RACACIT_CORE_SWAP");
    if (const char* q = getenv("RACACIT_QUEUE_SWAP")) g_racacit_queue_swap = *q != '0';
    queue_halt_start();
    /* On unless set to 0. Measured with the A/B of .9-.11 (owner's .10 Zolar and .11 Space
     * Sector logs): on won 6 of the 7 neighbouring gameplay phases, 2-4 ms a frame less waiting on
     * SPU jobs. "ab", which those builds left in settings.txt, now means on: the A/B is only
     * RACACIT_AB=<seconds>. */
    const long secs = ab ? atol(ab) : 0;
    char msg[160];
    if (!s_swap_ok) {
        snprintf(msg, sizeof msg, "[android] core swap: not available here (needs the top core kept for the main thread and small cores)");
    } else if (secs > 0) {
        pthread_t t;
        pthread_create(&t, NULL, racacit_ab_thread, (void*)(intptr_t)(secs < 5 ? 5 : secs));
        pthread_detach(t);
        snprintf(msg, sizeof msg, "[android] core swap: A/B, %ld s off then %ld s on, in turn", secs < 5 ? 5 : secs, secs < 5 ? 5 : secs);
    } else {
        g_racacit_core_swap = !(cs && *cs == '0');
        snprintf(msg, sizeof msg, "[android] core swap: %s", g_racacit_core_swap ? "on" : "off");
    }
    android_log_direct(msg);
    /* 0.2.0.43: the temperature limit (thermal_gov.cpp, RACACIT_TEMP_LIMIT, default 80 C): after the core swap's
     * setting, which it turns off while the device is warm. */
    racacit_thermal_start();
}

extern "C" void touch_controls_set_look_stick(float lo, float hi, float full);   /* touch_controls.h */
static void android_setup(int* argc, char*** argv)
{
    /* Camera swipes are the right stick here: this game has no hooked cameras (stubs.cpp racit_mouse_feed). Its play
     * camera starts to turn at 0.08 of the stick and is at full speed only at 1.0 (func_0002DC34). A swipe of 800
     * counts a second (700 = one screen height) is full speed, as in Tools of Destruction. Before any pad poll. */
    touch_controls_set_look_stick(0.08f, 1.0f, 800.0f);
    /* Timer slack: Linux lets every timed sleep or wait run late by the
     * thread's slack, 50 us for a foreground app. An idle SPU worker sleeps
     * 20-160 us (spu_channels.c; Windows uses a high-resolution timer there),
     * and the main thread meets the SPUs many times a frame, so each hand-off
     * from a resting worker cost the slack again; guest usleep and timed
     * event waits too. Set before any game thread exists: a new thread takes
     * its creator's value, so every thread the game starts from here on
     * sleeps as long as asked. */
    prctl(PR_SET_TIMERSLACK, 1UL, 0, 0, 0);
    /* Bring SDL up on the SDL_main thread; the frame clock's window and the
     * pad/audio backends then only add references. */
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    /* Phones: SDL would add the accelerometer as joystick 0, and cellPad maps
     * joystick index to port -- a Bluetooth controller then became port 1,
     * which the game never reads. And the back button/gesture (an edge swipe
     * while playing on the touch controls) would close the game: trap it. */
    SDL_SetHint(SDL_HINT_ACCELEROMETER_AS_JOYSTICK, "0");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    /* DualSense / DualShock 4: SDL's full HID driver, so rumble, the light
     * bar, the player LEDs, the motion sensors and (DualSense) the adaptive
     * triggers work over USB and Bluetooth alike. Must precede SDL_Init. */
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_RUMBLE, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4_RUMBLE, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_PLAYER_LED, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, "RACiT", "SDL initialization failed: %s", SDL_GetError());
        exit(EXIT_FAILURE);
    }
    const char* base = SDL_AndroidGetExternalStoragePath();
    if (!base || !*base) base = SDL_AndroidGetInternalStoragePath();
    if (!base || !*base) {
        __android_log_print(ANDROID_LOG_ERROR, "RACiT", "App storage is unavailable");
        exit(EXIT_FAILURE);
    }
    /* Inside the RACiT app the files are in a folder of their own beside the other games' (RecompActivity sets this). */
    static char s_sub_base[1024];
    if (const char* sub = getenv("RACIT_FILES_SUB")) {
        snprintf(s_sub_base, sizeof s_sub_base, "%s/%s", base, sub);
        mkdir(s_sub_base, 0755);
        base = s_sub_base;
    }
    char path[1100];
    /* Relative paths resolve in the files folder, as they do beside the exe on
     * Windows. An app starts in "/", the read-only system partition: cellGame's
     * free-space query (content_free_kb from "./gamedata/...") then reads 0 KB
     * free there, and a fresh install stops on "Insufficient hard disk space". */
    if (chdir(base) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, "RACiT", "Cannot enter app storage: %s", base);
        exit(EXIT_FAILURE);
    }

    /* Logging: a file only on request (the runtime is chatty, and a log on
     * flash costs frame time); otherwise logcat. */
    FILE* log_file = nullptr;
    snprintf(path, sizeof path, "%s/debug", base);
    if (access(path, F_OK) == 0) {
        snprintf(path, sizeof path, "%s/log.txt", base);
        if ((log_file = fopen(path, "w"))) setvbuf(log_file, NULL, _IOLBF, 0);
    }
    {
        int p[2];
        if (pipe(p) == 0) {
            if (android_log_pump_start(p[0], log_file)) {
                dup2(p[1], STDOUT_FILENO);
                dup2(p[1], STDERR_FILENO);
                setvbuf(stdout, NULL, _IOLBF, 0);
                setvbuf(stderr, NULL, _IOLBF, 0);
            } else {
                close(p[0]);
            }
            close(p[1]);
        }
        if (!s_android_log_started && log_file) { /* no pump: write directly */
            fclose(log_file);
            freopen(path, "w", stdout);
            freopen(path, "a", stderr);
            setvbuf(stdout, NULL, _IOLBF, 0);
        }
    }

    /* Defaults for this title; env.txt or the real environment win. */
    snprintf(path, sizeof path, "%s/dev_hdd0", base);
    mkdir(path, 0755);
    setenv("PS3_HDD0_ROOT", path, 0);
    /* The in-game Settings menu (rsx_host_ui) saves into the launcher's file,
     * so a change made in either place is there in the other. */
    snprintf(path, sizeof path, "%s/settings", base);
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/settings/settings.txt", base);
    setenv("RACACIT_SETTINGS_FILE", path, 0);
    setenv("RACACIT_HLE_SPURS", "1", 0);
    setenv("PS3RECOMP_VK_GUEST_PROGRAMS", "1", 0);
    setenv("PS3RECOMP_VK_WINDOW", "1", 0);
    setenv("PS3RECOMP_VK_FULLSCREEN", "1", 0);
    setenv("PS3_TITLE", "Ratchet & Clank: Into the Nexus", 0);
    /* Translated shaders and driver pipelines, kept across runs: the first
     * sight of new scenery otherwise stalls the render thread for seconds. */
    snprintf(path, sizeof path, "%s/shadercache.bin", base);
    setenv("RSX_SHADER_CACHE", path, 0);
    snprintf(path, sizeof path, "%s/pipelinecache.bin", base);
    setenv("RSX_PIPELINE_CACHE", path, 0);
    snprintf(path, sizeof path, "%s/pipelinelist.bin", base);
    setenv("RSX_PIPELINE_LIST", path, 0);
    /* What each pipeline's shader text came from, so the launcher's Prepare
     * shaders can regenerate it after a translator change. */
    snprintf(path, sizeof path, "%s/programlist.bin", base);
    setenv("RSX_PROGRAM_LIST", path, 0);

    /* KEY=VALUE files, later ones winning: env.txt (old builds), the
     * launcher's settings/settings.txt (the player's settings, same names as
     * the Windows settings.txt) and launch.env (what the launcher sets up for
     * this run: enabled mods, the game folder when it is used in place). */
    const char* const env_files[] = { "env.txt", "settings/settings.txt", "launch.env" };
    for (const char* name : env_files) {
        snprintf(path, sizeof path, "%s/%s", base, name);
        FILE* f = fopen(path, "r");
        if (!f) continue;
        char line[2048];
        while (fgets(line, sizeof line, f)) {
            char* nl = strpbrk(line, "\r\n"); if (nl) *nl = 0;
            char* eq = strchr(line, '=');
            if (line[0] == '#' || !eq) continue;
            *eq = 0; setenv(line, eq + 1, 1);
        }
        fclose(f);
    }

    android_cpu_policy();
    android_swap_setup();
#ifdef RACIT_PGO_GEN
    android_pgo_start(base);
#endif

    /* The built-in sampling profiler, when the launcher turned it on
     * (RACACIT_PROFILE=1; android_profiler.cpp). */
    racacit_profiler_start(base);

    /* The game: GAME=<folder holding PS3_GAME> (used in place), else imported
     * into <files>/PS3_GAME. */
    const char* game = getenv("GAME");
    const char* root = game && *game ? game : base;
    const char* program = getenv("RACACIT_EBOOT");
    int program_len;
    if (program && *program) {
        program_len = snprintf(s_android_eboot, sizeof s_android_eboot, "%s", program);
        /* The independently imported program need not live in the disc dump. */
        setenv("PS3_VFS_ROOT", root, 1);
    } else {
        program_len = snprintf(s_android_eboot, sizeof s_android_eboot, "%s/PS3_GAME/USRDIR/EBOOT.elf", root);
        if (access(s_android_eboot, R_OK) != 0)
            program_len = snprintf(s_android_eboot, sizeof s_android_eboot, "%s/PS3_GAME/USRDIR/EBOOT.ELF", root);
    }
    if (program_len < 0 || (size_t)program_len >= sizeof s_android_eboot) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "RACiT game path", "The selected game program path is too long.", nullptr);
        exit(EXIT_FAILURE);
    }
    /* Photo mode's pictures (rsx_photo.c): beside the game folder the player picked, where a file manager sees
     * them (app storage under Android/data is hidden on Android 13). */
    {
        char photos[1024];
        snprintf(photos, sizeof photos, "%s/photos", root);
        setenv("RACACIT_PHOTO_DIR", photos, 0);
    }
    static char* s_argv[3] = { (char*)"racacit", s_android_eboot, NULL };
    *argc = 2; *argv = s_argv;
    printf("[android] files dir: %s\n[android] EBOOT: %s\n", base, s_android_eboot);
    {   /* For player reports: which build, and how much memory the device has and has free at the start
         * (a Thor comes with 8, 12 or 16 GB; a log that just stops early can be the system's low-memory
         * killer, which leaves no line of its own). */
        unsigned long long total_kb = 0, avail_kb = 0;
        if (FILE* f = fopen("/proc/meminfo", "r")) {
            char l[128];
            while (fgets(l, sizeof l, f)) {
                sscanf(l, "MemTotal: %llu kB", &total_kb);
                sscanf(l, "MemAvailable: %llu kB", &avail_kb);
            }
            fclose(f);
        }
        printf("[android] native build %s %s; memory %llu MB total, %llu MB free at start\n",
               __DATE__, __TIME__, total_kb / 1024, avail_kb / 1024);
    }

    if (access(s_android_eboot, R_OK) != 0) {
        char msg[1400];
        snprintf(msg, sizeof msg,
                 "Game data not found.\n\nCopy your decrypted dump so that this file exists:\n%s\n\n"
                 "(PS3_GAME/PARAM.SFO and PS3_GAME/USRDIR/packed, built must be there too.)",
                 s_android_eboot);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Ratchet & Clank recomp", msg, NULL);
    }
}

/* The main thread's wait for an SPU job: scripts/android/arm64_lift.py puts these calls into func_006CDDDC
 * (0 as the wait starts, 1 each round while the job is not done, 2 when it is). Times the wait for "[ab]" and the
 * companion, and drives the core swap. Other threads use the function too: only the main thread is counted. */
extern "C" uint64_t ppu_timebase_now(void);
thread_local int t_racacit_in_wait;   /* ppu_loader.cpp "[main]": calls made inside the wait are not counted on their own */
extern "C" void nexus_job_wait_done(uint64_t ticks);   /* frame_pace.cpp "[waits]" */
extern "C" void racacit_fence_wait(int phase)
{
    static thread_local unsigned long long t0;
    if (t_is_main < 0 && g_racacit_main_tid) t_is_main = (long)gettid() == g_racacit_main_tid;
    if (t_is_main <= 0) return;
    if (phase == 0) { racacit_swap_end(); t_racacit_in_wait = 1; t0 = ppu_timebase_now(); return; }   /* (nothing to undo unless a wait ended unseen) */
    if (phase == 1) { racacit_swap_poll(ppu_timebase_now() - t0); return; }
    racacit_swap_end();
    t_racacit_in_wait = 0;
    const uint64_t ticks = ppu_timebase_now() - t0;
    __atomic_store_n(&g_racacit_main_wait_ticks, g_racacit_main_wait_ticks + ticks, __ATOMIC_RELAXED);
    nexus_job_wait_done(ticks);
}

/* The main thread's other two waits (scripts/android/arm64_lift.py wait_hooks), 2026-12-22. A profile of the owner
 * smashing crates (thor_tests/r7_crates) had it spinning 43 % of the time in the game's job queue, on the top core,
 * while the lanes that worked the queue off shared four mid cores with the sound and the render threads and stood
 * ready without a core about as long as they ran; and asleep 10 % of the time for the visibility counts. Both now
 * drive the core swap as the job fence's wait does. racacit_queue_spin is called once a round of a spin, for
 * ppu_spin_hint; racacit_queue_spin_over when the function that spun is left; racacit_count_wait(1) once a round,
 * (2) when it is over. Other threads run the queue's functions too: for them it stays the hint. */
extern "C" { volatile int g_racacit_qspin; }                          /* the main thread is in a queue spin */
extern "C" void ppu_spin_hint(void);
extern "C" void nexus_side_wait_done(int kind, uint64_t ticks);       /* frame_pace.cpp "[waits]" */
static unsigned long long s_qspin_t0;                                 /* main thread only */
static inline int host_is_main(void)
{
    if (t_is_main < 0 && g_racacit_main_tid) t_is_main = (long)gettid() == g_racacit_main_tid;
    return t_is_main > 0;
}
extern "C" void racacit_queue_spin(void)
{
    if (!host_is_main()) { ppu_spin_hint(); return; }
    const uint64_t now = ppu_timebase_now();
    if (!g_racacit_qspin) { g_racacit_qspin = 1; s_qspin_t0 = now; }
    if (g_racacit_queue_swap) racacit_swap_poll(now - s_qspin_t0);
    for (int i = 0; i < 4; i++) __asm__ volatile("isb");
}
extern "C" void racacit_queue_spin_over(void)
{
    if (!host_is_main()) return;
    g_racacit_qspin = 0;
    if (!t_racacit_in_wait) racacit_swap_end();
    nexus_side_wait_done(0, ppu_timebase_now() - s_qspin_t0);
}
/* A wait for the counts of over 60 ms: where every stage stood, once each 20 ms, in one line when it ends (40 lines a run).
 * The Thor, 2026-12-29: 47 frames of ~280 ms, the main thread here for ~273 of them. out = reports not answered, held =
 * ms since the hold mark (0: none, no watchdog), pg = put - get, blk = the word the walker stopped on, dr = its drains,
 * wd = watchdog firings, zp = rsx_vk_zp_state (2: with the GPU, 3: finished and unread), be = g_rsx_be_where, then the
 * state and core of the backend worker and of the walker. */
extern "C" void cellGcm_zp_diag(unsigned o[7]);
extern "C" unsigned rsx_vk_zp_state(void);
extern "C" volatile unsigned g_rsx_be_where;
static struct { unsigned ms, o[7], zp, be; char st[2]; signed char cpu[2]; } s_cwd[16];
static int s_cwd_n;
static void count_wait_sample(unsigned ms)
{
    auto& s = s_cwd[s_cwd_n++];
    s.ms = ms; cellGcm_zp_diag(s.o); s.zp = rsx_vk_zp_state(); s.be = g_rsx_be_where;
    static const char* const nm[2] = { "rsx backend", "rsx frame" };
    for (int k = 0; k < 2; k++) {
        s.st[k] = '?'; s.cpu[k] = -1;
        long tid = 0;
        for (int i = 0, n = __atomic_load_n(&s_sched_n, __ATOMIC_ACQUIRE); i < n && i < 16; i++)
            if (!strncmp(s_sched_th[i].name, nm[k], strlen(nm[k]))) tid = __atomic_load_n(&s_sched_th[i].tid, __ATOMIC_ACQUIRE);
        if (!tid) continue;
        char p[64], b[512]; snprintf(p, sizeof p, "/proc/self/task/%ld/stat", tid);
        const int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) continue;
        const ssize_t n = read(fd, b, sizeof b - 1); close(fd); if (n <= 0) continue;
        b[n] = 0;
        const char* q = strrchr(b, ')'); if (!q || !q[1]) continue;
        q += 2; s.st[k] = *q;
        for (int f = 3; *q && f < 39; q++) if (*q == ' ') f++;   /* field 39: the core it last ran on */
        s.cpu[k] = (signed char)atoi(q);
    }
}
static void count_wait_say(unsigned ms)
{
    static int said;
    if (said++ < 40) {
        char m[2400]; int o = snprintf(m, sizeof m, "[count-wait] %u ms:", ms);
        for (int i = 0; i < s_cwd_n && o < (int)sizeof m - 170; i++) {
            const auto& s = s_cwd[i];
            o += snprintf(m + o, sizeof m - (size_t)o, " | %u out %u held %u pg %d blk %X dr %u wd %u zp %u be %X %c%d %c%d", s.ms, s.o[0], s.o[1],
                          (int)(s.o[2] - s.o[3]), s.o[4], s.o[5] - s_cwd[0].o[5], s.o[6] - s_cwd[0].o[6], s.zp, s.be,
                          s.st[0], s.cpu[0], s.st[1], s.cpu[1]);
        }
        fprintf(stderr, "%s\n", m);
    }
    s_cwd_n = 0;
}
extern "C" void racacit_count_wait(int phase)
{
    static thread_local uint64_t t0;
    if (phase == 2 && !t0) return;
    if (!host_is_main()) return;
    const uint64_t now = ppu_timebase_now();
    if (t0 && now - t0 > 60u * 79800ull) {
        const unsigned ms = (unsigned)((now - t0) / 79800u);
        if (phase == 1) { if (s_cwd_n < 16 && (!s_cwd_n || ms >= s_cwd[s_cwd_n - 1].ms + 20u)) count_wait_sample(ms); }
        else count_wait_say(ms);
    }
    if (phase == 1) {
        if (!t0) t0 = now | 1u;
        else if (g_racacit_queue_swap) racacit_lend_poll(now - t0);
        return;
    }
    racacit_swap_end();
    nexus_side_wait_done(1, now - t0);
    t0 = 0;
}
