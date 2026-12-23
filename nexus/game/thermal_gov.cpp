/*
 * thermal_gov.cpp -- Android: the game keeps the processor under a temperature limit (0.2.0.43).
 *
 * RACACIT_TEMP_LIMIT=<C> (launcher: Performance > Temperature limit; default 0 = off since 0.2.0.53). A thread on the small
 * cores reads the CPU and GPU temperature sensors four times a second and feeds game/thermal_ctl.h, which decides
 * (see there for the why and the measurements):
 *   - core swap off while warm (no lane work moved onto the top core),
 *   - a clock ceiling (uclamp.max, sched_setattr) on every thread of the game, if this kernel takes one,
 *   - (0.2.1) the fastest core left idle: the main thread and every other game thread off it (main.cpp
 *     racacit_top_core_off; RACACIT_TEMP_TOP_OFF=0 skips this step),
 *   - past that, an even lower frame cadence: stubs.cpp racacit_frame_limit holds the game to it and
 *     rsx_be_proxy.c paces the presents to it (g_racacit_thermal_fps / g_racacit_thermal_period_us),
 *   - and android_companion.cpp stops asking Android for more clock (g_racacit_thermal_level).
 * All of it lets go again as the device cools. "[thermal]" lines in the log say what it does.
 *
 * Other switches (env.txt): RACACIT_TEMP_FPS_MIN (20: the lowest cadence; 15-40), RACACIT_TEMP_CLAMP (1; 0 = no
 * clock ceiling, cadence only), RACACIT_TEMP_LOG (5: seconds between status lines while it acts).
 *
 * Sensors: /sys/class/thermal zones named for the CPU (cpu*, cpuss*, big/mid/little, soc_max) and the GPU (gpu*,
 * g3d); where none can be read, Android's thermal headroom (API 31) stands in for the CPU temperature.
 */
#if defined(__ANDROID__)
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include "thermal_ctl.h"

extern "C" {
/* Read by the frame limiter and the present pacing (relaxed loads; a stale value for one frame is harmless). */
volatile int g_racacit_thermal_fps = 0;              /* even cadence to hold, 0 = none (stubs.cpp) */
volatile unsigned g_racacit_thermal_period_us = 0;   /* the same as a present period (rsx_be_proxy.c) */
volatile int g_racacit_thermal_level = 0;            /* 0-1000, > 0 while any limit acts (android_companion.cpp) */
volatile int g_racacit_thermal_temp[2] = { 0, 0 };   /* hottest CPU / GPU sensor, tenths of a C (0 = none) */
extern volatile int g_racacit_core_swap;             /* main.cpp */
int racacit_top_core_ok(void);                       /* main.cpp: the top core can be left idle */
int racacit_top_core_off(int off);                   /* main.cpp: 1 leave it idle, 0 back, 2 re-check the main thread */
extern volatile float g_racacit_display_hz;          /* android_companion.cpp */
void racacit_background_thread(const char* name);    /* main.cpp */
}

namespace {

/* ---- sensors -------------------------------------------------------------- */
struct Zone { int fd; int kind; char type[20]; };   /* kind 1 CPU, 2 GPU */
Zone s_zone[64];
int s_nzone, s_ncpu, s_ngpu;

int zone_kind(const char* type)
{
    char l[40]; size_t i = 0;
    for (; type[i] && i < sizeof l - 1; i++) l[i] = (char)(type[i] >= 'A' && type[i] <= 'Z' ? type[i] + 32 : type[i]);
    l[i] = 0;
    static const char* const skip[] = { "skin", "batt", "charg", "usb", "pmic", "modem", "camera", "xo", "pa_", "wlan", "sdr", "nsp", "ddr" };
    for (const char* s : skip) if (strstr(l, s)) return 0;
    if (strstr(l, "gpu") || !strcmp(l, "g3d")) return 2;
    if (strstr(l, "cpu") || !strcmp(l, "big") || !strcmp(l, "mid") || !strcmp(l, "little") || !strcmp(l, "soc_max")) return 1;
    return 0;
}

/* One reading in C, NAN if unusable. Millidegrees on most kernels, tenths or whole degrees on some. */
float zone_read(int fd)
{
    char b[32];
    const ssize_t n = pread(fd, b, sizeof b - 1, 0);
    if (n <= 0) return NAN;
    b[n] = 0;
    char* end; const long v = strtol(b, &end, 10);
    if (end == b) return NAN;
    const long a = v < 0 ? -v : v;
    const float c = a >= 1000 ? (float)v / 1000.0f : a >= 200 ? (float)v / 10.0f : (float)v;
    return c > 1.0f && c < 150.0f ? c : NAN;
}

void zones_open(void)
{
    DIR* d = opendir("/sys/class/thermal");
    if (!d) return;
    while (struct dirent* e = readdir(d)) {
        if (strncmp(e->d_name, "thermal_zone", 12) || s_nzone >= (int)(sizeof s_zone / sizeof s_zone[0])) continue;
        char path[96], type[40] = "";
        snprintf(path, sizeof path, "/sys/class/thermal/%s/type", e->d_name);
        const int tf = open(path, O_RDONLY | O_CLOEXEC);
        if (tf < 0) continue;
        const ssize_t n = read(tf, type, sizeof type - 1);
        close(tf);
        if (n <= 0) continue;
        type[n] = 0;
        if (char* nl = strchr(type, '\n')) *nl = 0;
        const int kind = zone_kind(type);
        if (!kind) continue;
        snprintf(path, sizeof path, "/sys/class/thermal/%s/temp", e->d_name);
        const int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        if (isnan(zone_read(fd))) { close(fd); continue; }
        Zone& z = s_zone[s_nzone++];
        z.fd = fd; z.kind = kind; snprintf(z.type, sizeof z.type, "%s", type);
        (kind == 1 ? s_ncpu : s_ngpu)++;
    }
    closedir(d);
}

/* Android's thermal headroom (1.0 = the device starts severe throttling), for devices whose sensors an app cannot
 * read. Mapped onto the CPU limit: headroom 0.70 reads as the limit, every 0.02 more as 1 C over it. At most once a
 * second (the API returns NaN when asked more often). */
struct AThermalManager;
typedef AThermalManager* (*thm_acquire_fn)(void);
typedef float (*thm_headroom_fn)(AThermalManager*, int);
AThermalManager* s_thm;
thm_headroom_fn s_thm_headroom;
float s_head_t = NAN; double s_head_at;
bool headroom_open(void)
{
    void* lib = dlopen("libandroid.so", RTLD_NOW);
    if (!lib) return false;
    const thm_acquire_fn acq = (thm_acquire_fn)dlsym(lib, "AThermal_acquireManager");
    s_thm_headroom = (thm_headroom_fn)dlsym(lib, "AThermal_getThermalHeadroom");
    s_thm = acq && s_thm_headroom ? acq() : nullptr;
    return s_thm != nullptr;
}
float headroom_temp(double now, float limit)
{
    if (!s_thm) return NAN;
    if (now - s_head_at >= 1.0) {
        s_head_at = now;
        const float h = s_thm_headroom(s_thm, 1);
        s_head_t = isnan(h) || h < 0.0f ? NAN : limit + (h - 0.70f) * 50.0f;
    }
    return s_head_t;
}

/* ---- the clock ceiling (uclamp.max) ---------------------------------------- */
struct SchedAttr {
    uint32_t size, policy;
    uint64_t flags;
    int32_t nice;
    uint32_t priority;
    uint64_t runtime, deadline, period;
    uint32_t util_min, util_max;
};
static_assert(sizeof(SchedAttr) == 56, "sched_attr VER1 is 56 bytes");
enum : uint64_t { F_RESET_ON_FORK = 0x01, F_KEEP_POLICY = 0x08, F_KEEP_PARAMS = 0x10, F_CLAMP_MIN = 0x20, F_CLAMP_MAX = 0x40 };
#ifndef SYS_sched_setattr
#define SYS_sched_setattr 274   /* arm64 */
#define SYS_sched_getattr 275
#endif

/* The probe runs under a SIGSYS handler: an app's seccomp filter traps calls it does not allow with SIGSYS, which
 * would end the game. The handler makes the call return -ENOSYS instead (SECCOMP_RET_TRAP skips the call; x0 is
 * its return value). Only during the probe, on this thread. */
volatile sig_atomic_t s_sigsys;
void on_sigsys(int, siginfo_t*, void* uc)
{
    s_sigsys = 1;
    ((ucontext_t*)uc)->uc_mcontext.regs[0] = (uint64_t)(int64_t)-ENOSYS;
}
long sched_get(long tid, SchedAttr* a)
{
    memset(a, 0, sizeof *a);
    return syscall(SYS_sched_getattr, tid, a, (unsigned)sizeof *a, 0u);
}
/* The thread's own policy, priority and nice stay (got first: the kernel checks them even under KEEP_PARAMS, and
 * a real-time thread's priority must be passed back). Its uclamp.min stays too, unless it is above the ceiling:
 * Android's performance hints raise uclamp.min on the ten hinted threads, and the kernel refuses a max under the
 * min (uclamp_validate: EINVAL), so the min comes down to the ceiling with it (hint_tick stops asking for more
 * meanwhile). 1 = set, 0 = nothing to do or the thread is gone, -1 = refused. */
int clamp_set(long tid, int v)
{
    SchedAttr a;
    if (sched_get(tid, &a) != 0) return errno == ESRCH ? 0 : -1;
    if ((int)a.util_max == v && (int)a.util_min <= v) return 0;
    a.size = sizeof a;
    a.flags = (a.flags & F_RESET_ON_FORK) | F_KEEP_POLICY | F_KEEP_PARAMS | F_CLAMP_MAX;
    a.util_max = (uint32_t)v;
    if ((int)a.util_min > v) { a.util_min = (uint32_t)v; a.flags |= F_CLAMP_MIN; }
    if (syscall(SYS_sched_setattr, tid, &a, 0u) == 0) return 1;
    return errno == ESRCH ? 0 : -1;
}
const char* s_clamp_why = "";
bool clamp_probe(void)
{
    struct sigaction sa, old; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sigsys; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSYS, &sa, &old) != 0) { s_clamp_why = "no SIGSYS guard"; return false; }
    const long self = (long)gettid();
    SchedAttr a; bool ok = false;
    s_sigsys = 0;
    if (sched_get(self, &a) != 0) s_clamp_why = s_sigsys ? "sched_getattr not allowed for apps" : "sched_getattr failed";
    else if (a.size < 56) s_clamp_why = "kernel without uclamp (sched_attr < 56 bytes)";
    else if (clamp_set(self, 960) < 0) {
        /* the Thor (0.2.1, 2026-12-05) gives "refused": name the errno (EPERM = a vendor or security hook, EINVAL = the
         * values) so the next log says which */
        static char why[64];
        const int e = errno;
        snprintf(why, sizeof why, "sched_setattr refused (errno %d %s)", e, e == EPERM ? "EPERM" : e == EINVAL ? "EINVAL" : "");
        s_clamp_why = s_sigsys ? "sched_setattr not allowed for apps" : e == EOPNOTSUPP ? "kernel built without uclamp" : why;
    }
    else if (sched_get(self, &a) != 0 || a.util_max != 960) s_clamp_why = "set but not kept";
    else ok = true;
    if (ok) clamp_set(self, 1024);
    sigaction(SIGSYS, &old, nullptr);
    return ok;
}

/* Every thread of the game to v (only those whose value differs: one sched_getattr each, a set where needed).
 * Returns the threads seen; *failed the ones that refused. */
int clamp_all(int v, int* failed)
{
    DIR* d = opendir("/proc/self/task");
    *failed = 0;
    if (!d) return 0;
    int seen = 0;
    while (struct dirent* e = readdir(d)) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        seen++;
        if (clamp_set(atol(e->d_name), v) < 0) (*failed)++;
    }
    closedir(d);
    return seen;
}

/* Clock readback, to see that the kernel acts on the ceiling: the fastest core's current clock (WALT and schedutil
 * ask for 1.25 x the clamped load) and a middle core's. */
int s_top_cpu = -1, s_mid_cpu = -1;
long s_top_max_khz, s_mid_max_khz, s_top_cap = 1024, s_mid_cap = 1024;
long read_long(const char* path)
{
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char b[32]; const ssize_t n = read(fd, b, sizeof b - 1); close(fd);
    if (n <= 0) return -1;
    b[n] = 0; return atol(b);
}
long cpu_long(int cpu, const char* what)
{
    char path[96]; snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/%s", cpu, what);
    return read_long(path);
}
void cpus_find(void)
{
    long cap[32] = { 0 }, top = 0;
    for (int c = 0; c < 32; c++) { cap[c] = cpu_long(c, "cpu_capacity"); if (cap[c] > top) { top = cap[c]; s_top_cpu = c; } }
    if (s_top_cpu < 0) return;
    long best = 0;
    for (int c = 0; c < 32; c++) if (cap[c] < top && cap[c] * 2 >= top && cap[c] > best) { best = cap[c]; s_mid_cpu = c; }
    s_top_max_khz = cpu_long(s_top_cpu, "cpufreq/cpuinfo_max_freq"); s_top_cap = top;
    if (s_mid_cpu >= 0) { s_mid_max_khz = cpu_long(s_mid_cpu, "cpufreq/cpuinfo_max_freq"); s_mid_cap = best; }
}
long cur_mhz(int cpu) { const long k = cpu >= 0 ? cpu_long(cpu, "cpufreq/scaling_cur_freq") : -1; return k > 0 ? k / 1000 : -1; }

double now_s(void)
{
    timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

int env_int(const char* name, int def)
{
    const char* e = getenv(name);
    return e && *e ? atoi(e) : def;
}

void* thermal_thread(void* arg)
{
    const int limit = (int)(intptr_t)arg;
    racacit_background_thread("thermal limit");
    ThermalCtl c;
    c.limit_c = (float)limit;
    int fmin = env_int("RACACIT_TEMP_FPS_MIN", 20);
    c.fps_min = fmin < 15 ? 15 : fmin > 40 ? 40 : fmin;
    const int log_s = env_int("RACACIT_TEMP_LOG", 5);
    char msg[320];

    zones_open();
    const bool head = s_ncpu == 0 && headroom_open();
    {
        int o = snprintf(msg, sizeof msg, "[thermal] limit %d C on the hottest CPU and GPU sensors: %d CPU, %d GPU sensors", limit, s_ncpu, s_ngpu);
        for (int i = 0, shown = 0; i < s_nzone && shown < 6 && o < (int)sizeof msg - 32; i++, shown++)
            o += snprintf(msg + o, sizeof msg - o, "%s%s", shown ? ", " : " (", s_zone[i].type);
        if (s_nzone) o += snprintf(msg + o, sizeof msg - o, "%s)", s_nzone > 6 ? ", ..." : "");
        if (s_ncpu == 0) snprintf(msg + o, sizeof msg - o, head ? "; none readable for the CPU: using Android's thermal headroom" : "; none readable and no thermal headroom: the limit does nothing here");
        fprintf(stderr, "%s%c", msg, 10);
    }
    if (s_ncpu == 0 && !head) return nullptr;

    cpus_find();
    bool clamp_ok = env_int("RACACIT_TEMP_CLAMP", 1) != 0 && clamp_probe();
    fprintf(stderr, "[thermal] clock ceiling: %s%s%s (fastest core cpu%d %ld MHz, middle cpu%d %ld MHz)%c",
            clamp_ok ? "available" : "not used", clamp_ok ? "" : ": ", clamp_ok ? "" : env_int("RACACIT_TEMP_CLAMP", 1) ? s_clamp_why : "RACACIT_TEMP_CLAMP=0",
            s_top_cpu, s_top_max_khz / 1000, s_mid_cpu, s_mid_max_khz / 1000, 10);
    /* step 2b (thermal_ctl.h): the fastest core left idle while hot, before any cadence */
    const int top_env = env_int("RACACIT_TEMP_TOP_OFF", 1);
    const int top_ok = racacit_top_core_ok();
    c.top_share = top_env && top_ok ? 0.25f : 0.0f;
    fprintf(stderr, "[thermal] fastest core idle while hot: %s%c",
            !top_env ? "off (RACACIT_TEMP_TOP_OFF=0)" : top_ok ? "on (before any cadence)" : "not here (no separate fastest core kept for the main thread)", 10);

    const bool ab = getenv("RACACIT_AB") && atol(getenv("RACACIT_AB")) > 0;
    const int swap_user = g_racacit_core_swap;   /* android_swap_setup ran first */
    int applied = 1024, swap_off = 0, last_fps = 0, top_off = 0;
    double top_off_s = 0;
    double last = now_s(), next_log = last + 30.0, refresh = last;
    /* readback: samples of the fastest core's clock while the ceiling is at or under 640 */
    int verify = clamp_ok ? 0 : -1;   /* 0 = not yet, 1 = it acts, -1 = not used */
    long vs[16] = { 0 }, va[16] = { 0 }; int vn = 0;   /* clock (MHz) and the ceiling at each sample */
    double acting_s = 0, paced_s = 0, total_s = 0; float peak_c = 0, peak_g = 0;
    timespec wake; clock_gettime(CLOCK_MONOTONIC, &wake);
    for (;;) {
        wake.tv_nsec += 250000000L;
        if (wake.tv_nsec >= 1000000000L) { wake.tv_nsec -= 1000000000L; wake.tv_sec++; }
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &wake, nullptr) == EINTR) {}
        const double now = now_s();
        const float dt = (float)(now - last); last = now;

        float tc = NAN, tg = NAN;
        int hot_i = -1;   /* the hottest CPU sensor, for the log (which core it is: thermal_ctl.h step 2b) */
        for (int i = 0; i < s_nzone; i++) {
            const float v = zone_read(s_zone[i].fd);
            if (isnan(v)) continue;
            float& m = s_zone[i].kind == 1 ? tc : tg;
            if (isnan(m) || v > m) { m = v; if (s_zone[i].kind == 1) hot_i = i; }
        }
        if (s_ncpu == 0) tc = headroom_temp(now, c.limit_c);
        __atomic_store_n(&g_racacit_thermal_temp[0], isnan(tc) ? 0 : (int)(tc * 10.0f), __ATOMIC_RELAXED);
        __atomic_store_n(&g_racacit_thermal_temp[1], isnan(tg) ? 0 : (int)(tg * 10.0f), __ATOMIC_RELAXED);
        if (!isnan(tc) && tc > peak_c) peak_c = tc;
        if (!isnan(tg) && tg > peak_g) peak_g = tg;

        thermal_step(&c, dt, tc, tg, g_racacit_display_hz, clamp_ok);

        /* the clock ceiling: on a change of 32 or more (or to/from none), and every 4 s for new threads */
        if (clamp_ok) {
            const int want = c.uclamp_max;
            const bool change = want != applied && (want == 1024 || applied == 1024 || abs(want - applied) >= 32);
            if (change || (applied != 1024 && now - refresh >= 4.0)) {
                if (change) applied = want;
                int failed = 0;
                const int seen = clamp_all(applied, &failed);   /* a refresh puts the value in force on new threads */
                refresh = now;
                if (applied != 1024 && failed > 4 && failed * 4 > seen) {
                    fprintf(stderr, "[thermal] clock ceiling refused for %d of %d threads; cadence only from here%c", failed, seen, 10);
                    clamp_all(1024, &failed); applied = 1024; clamp_ok = false; verify = -1;
                }
            }
            /* Does the kernel act on it? 3 s at or under 640 (the fastest core asked for <= 2.5 GHz of 3.19 on the
             * Thor), then the median clock against what was asked: still at the top = not acting (a vendor
             * performance lock, a governor that ignores uclamp); then cadence only. */
            if (clamp_ok && verify == 0 && applied <= 640 && s_top_max_khz > 0) {
                const long m = cur_mhz(s_top_cpu);
                if (m <= 0) verify = 1;   /* cannot read clocks here: trust it */
                else if (vn < 16) { vs[vn] = m; va[vn] = applied; vn++; }
                if (vn == 12) {   /* 12 samples at 4 a second, each under a ceiling of 640 or less */
                    long t[16], u[16];
                    memcpy(t, vs, sizeof vs); memcpy(u, va, sizeof va);
                    for (int i = 1; i < vn; i++) for (int j = i; j > 0 && t[j] < t[j - 1]; j--) { const long x = t[j]; t[j] = t[j - 1]; t[j - 1] = x; }
                    for (int i = 1; i < vn; i++) for (int j = i; j > 0 && u[j] < u[j - 1]; j--) { const long x = u[j]; u[j] = u[j - 1]; u[j - 1] = x; }
                    const long med = t[vn / 2], top = s_top_max_khz / 1000;
                    const long asked = (long)(1.25 * (double)top * (double)u[vn / 2] / (double)s_top_cap);
                    if (med >= top * 97 / 100 && asked < top * 85 / 100) {
                        fprintf(stderr, "[thermal] clock ceiling %d not acted on (fastest core still at %ld of %ld MHz); cadence only from here%c",
                                applied, med, top, 10);
                        int failed; clamp_all(1024, &failed); applied = 1024; clamp_ok = false; verify = -1;
                    } else {
                        fprintf(stderr, "[thermal] clock ceiling %d acts: fastest core at %ld MHz (asked about %ld of %ld)%c",
                                applied, med, asked < top ? asked : top, top, 10);
                        verify = 1;
                    }
                }
            }
        }

        /* core swap off while warm (not under the A/B, and only if the player has it on); racacit_swap_poll reads it
         * at each wait's start, and a swap in progress still ends (racacit_swap_end does not look at it) */
        if (!ab && swap_user && c.swap_off != swap_off) {
            swap_off = c.swap_off;
            __atomic_store_n(&g_racacit_core_swap, swap_off ? 0 : 1, __ATOMIC_RELAXED);
        }

        /* step 2b: the fastest core idle (main.cpp racacit_top_core_off). Each tick while it is, the main thread
         * re-checked (a core swap that was ending as it moved may have put it back) */
        if (c.top_off != top_off) {
            top_off = c.top_off;
            const int moved = racacit_top_core_off(top_off);
            fprintf(stderr, "[thermal] %s (CPU %.1f C on %s, %d threads moved, held at least %.0f s)%c",
                    top_off ? "fastest core left idle: the main thread to the middle cores" : "fastest core in use again",
                    tc, hot_i >= 0 ? s_zone[hot_i].type : "?", moved, c.top_hold, 10);
        } else if (top_off && racacit_top_core_off(2))
            fprintf(stderr, "[thermal] main thread was back on the fastest core (a core swap ending); moved off again%c", 10);
        if (top_off) top_off_s += dt;

        /* the period first, then the cadence: the present pacing only uses the period once the frames have slowed
         * to it, and the frame limiter reads only the cadence */
        const int fps = c.pace_fps;
        __atomic_store_n(&g_racacit_thermal_period_us, fps > 0 ? 1000000u / (unsigned)fps : 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&g_racacit_thermal_fps, fps, __ATOMIC_RELEASE);
        __atomic_store_n(&g_racacit_thermal_level, c.level > 0 ? c.level : fps > 0 || applied < 1024 ? 1 : 0, __ATOMIC_RELAXED);

        total_s += dt;
        if (c.level > 0) acting_s += dt;
        if (fps > 0) paced_s += dt;
        const bool acting = c.level > 0 || fps > 0 || top_off;
        if (fps != last_fps) {
            if (fps) fprintf(stderr, "[thermal] cadence %d fps to stay under %d C (CPU %.1f C, GPU %.1f C, ceiling %d)%c",
                             fps, limit, tc, tg, applied, 10);
            else fprintf(stderr, "[thermal] cadence released: the game's own frame rate again (CPU %.1f C, GPU %.1f C)%c", tc, tg, 10);
            last_fps = fps;
        }
        if (log_s > 0 && now >= next_log) {
            char cad[16];
            if (fps) snprintf(cad, sizeof cad, "%d fps", fps); else snprintf(cad, sizeof cad, "none");
            fprintf(stderr, "[thermal] CPU %.1f C on %s (peak %.1f), GPU %.1f C (peak %.1f); level %.2f (cpu %.2f, gpu %.2f), ceiling %d%s, "
                            "fastest core %s, cadence %s, core swap %s; acting %.0f%%, pacing %.0f%%, fastest core idle %.0f%% of %.0f s%c",
                    tc, hot_i >= 0 ? s_zone[hot_i].type : "?", peak_c, tg, peak_g, c.level / 1000.0, c.u_cpu, c.u_gpu, applied,
                    verify == 1 ? " (acts)" : clamp_ok ? "" : " (not used)",
                    !c.top_share ? "kept" : top_off ? "idle" : "in use", cad,
                    !swap_user ? "off (setting)" : ab ? "A/B" : swap_off ? "off (warm)" : "on",
                    total_s > 0 ? acting_s * 100.0 / total_s : 0.0, total_s > 0 ? paced_s * 100.0 / total_s : 0.0,
                    total_s > 0 ? top_off_s * 100.0 / total_s : 0.0, total_s, 10);
            peak_c = peak_g = 0;
            next_log = now + (acting ? log_s : 30.0);
        }
    }
    return nullptr;
}

}  // namespace

/* main.cpp android_swap_setup, after the core swap's own setting is known. */
extern "C" void racacit_thermal_start(void)
{
    const int limit = env_int("RACACIT_TEMP_LIMIT", 0);
    if (limit <= 0) { fprintf(stderr, "[thermal] temperature limit off (RACACIT_TEMP_LIMIT=0)%c", 10); return; }
    const int l = limit < 60 ? 60 : limit > 95 ? 95 : limit;
    pthread_t t;
    if (pthread_create(&t, nullptr, thermal_thread, (void*)(intptr_t)l) == 0) pthread_detach(t);
}
#endif
