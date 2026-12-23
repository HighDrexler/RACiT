/*
 * Android only: the game's links to the Android side (from RACiT's android_companion.cpp, 0.3.43).
 *   - button presses from the Java side (NativeBridge.java): cellPad.c (racacit_companion_step) merges
 *     them into port 0 using bounded, cancellable guest-frame transactions
 *   - the host UI's font, drawn by Android's text engine (HostFont.java)
 *   - performance hints (ADPF): the game's busiest threads in one hint session, told each frame how long it
 *     took, so the CPU governor clocks for 60 fps instead of guessing from bursts
 *   - the companion screen's snapshot (NativeBridge.stats): the level, the player, his weapons, all from
 *     nexus_state.cpp, which reads this game's own memory on its main thread. A weapon tapped there is equipped by
 *     the game's own function (nexus_state_equip)
 */
#ifdef __ANDROID__
#include <jni.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <math.h>
#include <pthread.h>
#include <sys/uio.h>
#include <unistd.h>
#include <SDL.h>
#include "android_companion_input.h"
#include "nexus_state.h"

extern "C" uint8_t* vm_base;
extern "C" unsigned cellGcm_flip_request_count(void);
extern "C" unsigned ppu_boot_frames_presented(void);
extern "C" unsigned long long ps3_qpc_us(void);
extern "C" {
/* frame_pace.cpp fills these at every frame's end; android_host.inc racacit_fence_wait the main thread's job waits. */
volatile unsigned g_racacit_frame_work_us = 0, g_racacit_frame_target_us = 0;
unsigned long long g_racacit_main_wait_ticks = 0;
int g_racacit_main_core_own = 0;                             /* android_host.inc: the main thread has a core of its own */
}
extern "C" volatile long g_racacit_ab[6];                   /* main.cpp racacit_ab_thread */

namespace {

/* All sections are bounded copies/state updates. No spinning, allocation,
 * JNI calls, guest reads or Vulkan work while this mutex is held. */
pthread_mutex_t s_input_mutex = PTHREAD_MUTEX_INITIALIZER;
struct InputGuard { InputGuard() { pthread_mutex_lock(&s_input_mutex); }
                    ~InputGuard() { pthread_mutex_unlock(&s_input_mutex); } };
CompanionInput s_input;
unsigned s_presented;
nexus_state s_game;                      /* the newest snapshot of the game (nexus_state.cpp) */
unsigned s_level_epoch;

unsigned long long now_us()
{
    timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000ull + (unsigned long long)ts.tv_nsec / 1000ull;
}

}  // namespace

/* ---- performance hints (ADPF, Android 13+) --------------------------------
 * main.cpp's log pump names the host threads as they announce themselves and
 * passes the busy ones here. Once the game has run a while, they go into one
 * APerformanceHint session with a 16.7 ms target, and each frame (a new guest
 * flip, seen from the pad poll) reports how long that frame took. Loaded with
 * dlsym: API 29-32 devices can run this APK without these newer APIs. */
extern "C" volatile int g_racacit_thermal_level;                                    /* thermal_gov.cpp */
namespace {
struct APerformanceHintManager; struct APerformanceHintSession;
typedef APerformanceHintManager* (*hint_mgr_fn)(void);
typedef APerformanceHintSession* (*hint_create_fn)(APerformanceHintManager*, const int32_t*, size_t, int64_t);
typedef int (*hint_report_fn)(APerformanceHintSession*, int64_t);
typedef int (*hint_target_fn)(APerformanceHintSession*, int64_t);
hint_target_fn s_hint_target;
int32_t s_hint_tids[16]; int s_hint_n;   /* filled by the log pump before the session exists */
int s_main_tid;                          /* the PPU main thread's, once announced */
pthread_mutex_t s_metadata_mutex=PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t s_hint_tick_mutex=PTHREAD_MUTEX_INITIALIZER;
struct MetadataGuard { MetadataGuard() { pthread_mutex_lock(&s_metadata_mutex); }
                       ~MetadataGuard() { pthread_mutex_unlock(&s_metadata_mutex); } };
struct HintTickGuard { bool locked; HintTickGuard() : locked(pthread_mutex_trylock(&s_hint_tick_mutex)==0) {}
                       ~HintTickGuard() { if (locked) pthread_mutex_unlock(&s_hint_tick_mutex); } };
bool s_hint_frozen;
APerformanceHintSession* s_hint;
hint_report_fn s_hint_report;
int s_hint_failed;

void hint_tick()
{
    HintTickGuard guard;
    if (!guard.locked) return; // another pad thread is already reporting this frame
    static unsigned s_flips; static unsigned long long s_at; static unsigned s_frames;
    if (s_hint_failed) return;
    const unsigned f = cellGcm_flip_request_count();
    if (f == s_flips) return;
    const unsigned long long t = now_us();
    const unsigned long long dt = s_at ? t - s_at : 0;
    s_flips = f; s_at = t; s_frames++;
    if (!s_hint) {
        if (s_frames < 600) return;   /* ~10 s in: the threads are up */
        int32_t tids[16]; int count;
        {
            MetadataGuard metadata;
            count=s_hint_n;
            if (count<2) return;
            memcpy(tids,s_hint_tids,(size_t)count*sizeof(tids[0]));
            s_hint_frozen=true;
        }
        const char* e = getenv("RACACIT_PERF_HINTS");
        if (e && e[0] == '0') { s_hint_failed = 1; return; }
        void* lib = dlopen("libandroid.so", RTLD_NOW);
        hint_mgr_fn mgr = lib ? (hint_mgr_fn)dlsym(lib, "APerformanceHint_getManager") : nullptr;
        hint_create_fn create = lib ? (hint_create_fn)dlsym(lib, "APerformanceHint_createSession") : nullptr;
        s_hint_report = lib ? (hint_report_fn)dlsym(lib, "APerformanceHint_reportActualWorkDuration") : nullptr;
        APerformanceHintManager* m = mgr ? mgr() : nullptr;
        s_hint = (m && create && s_hint_report) ? create(m, tids, (size_t)count, 16666667) : nullptr;
        s_hint_target = lib ? (hint_target_fn)dlsym(lib, "APerformanceHint_updateTargetWorkDuration") : nullptr;
        fprintf(stderr, "[android] performance hints: %s (%d threads; reporting each frame's work, not its waits)%c",
                s_hint ? "on" : "not available", count, 10);
        if (!s_hint) { s_hint_failed = 1; return; }
    }
    /* 0.2.0.39: the frame's work as frame_pace.cpp measured it, against the
     * cadence's target; the flip-to-flip time (waits included) only until the limiter has measured one. */
    const unsigned work_us = g_racacit_frame_work_us, target_us = g_racacit_frame_target_us;
    static unsigned s_target_us = 16667;
    if (s_hint_target && target_us && target_us != s_target_us) {
        s_hint_target(s_hint, (int64_t)target_us * 1000);
        s_target_us = target_us;
    }
    unsigned long long rep = work_us ? work_us : dt;
    /* 0.2.0.43: while the temperature limit acts (thermal_gov.cpp), no frame is reported as late -- at most 90% of
     * the target -- so Android lowers the clocks it adds for the hints instead of raising them against the limit. */
    if (__atomic_load_n(&g_racacit_thermal_level, __ATOMIC_RELAXED) > 0 && target_us && rep > target_us * 9ull / 10ull)
        rep = target_us * 9ull / 10ull;
    if (rep > 0 && rep < 1000000) s_hint_report(s_hint, (int64_t)rep * 1000);
    { static int st = -1; static unsigned long long n, sum_rep, sum_dt, t0;
      if (st < 0) st = getenv("RACACIT_PACE_STATS") ? 1 : 0;
      if (st && rep < 1000000 && dt < 1000000) { n++; sum_rep += rep; sum_dt += dt; if (!t0) t0 = t;
          if (t - t0 >= 5000000ull) {
              fprintf(stderr, "[hints] 5 s: %llu frames, reported work %.1f ms avg against %.1f ms target (flip to flip %.1f ms)%c",
                      n, sum_rep / 1e3 / (double)n, s_target_us / 1e3, sum_dt / 1e3 / (double)n, 10);
              n = sum_rep = sum_dt = 0; t0 = t; } } }
}
}  // namespace

/* Every named host thread's name, kept here too: Android renames a thread
 * "Thread-N" when it first attaches to Java (SDL does, on the PPU main and
 * RSX threads), so the profiler asks here first (racacit_thread_label). */
namespace { struct Label { int tid; char name[16]; }; Label s_labels[256]; int s_nlabels; }

extern "C" const char* racacit_thread_label(int tid)
{
    const int count=__atomic_load_n(&s_nlabels,__ATOMIC_ACQUIRE);
    for (int i=count-1;i>=0;i--) if (s_labels[i].tid==tid) return s_labels[i].name;
    return nullptr;
}

/* main.cpp, as host threads are named: kept, and the busy ones go into the hint session. */
extern "C" void racacit_perf_thread(unsigned long tid, const char* name)
{
    if (!tid || !name) return;
    MetadataGuard metadata;
    const int count=__atomic_load_n(&s_nlabels,__ATOMIC_RELAXED);
    bool duplicate=false;
    for (int i=0;i<count;i++) if (s_labels[i].tid==(int)tid && !strncmp(s_labels[i].name,name,15)) duplicate=true;
    if (!duplicate && count<256) {
        Label& l=s_labels[count];
        l.tid=(int)tid; snprintf(l.name,sizeof l.name,"%s",name);
        // Entries are immutable once published; profiler lookup never locks.
        __atomic_store_n(&s_nlabels,count+1,__ATOMIC_RELEASE);
    }
    if (!strncmp(name, "PPU main", 8)) __atomic_store_n(&s_main_tid, (int)tid, __ATOMIC_RELAXED);
    if (s_hint_frozen || s_hint_n>=16) return;
    for (int i=0;i<s_hint_n;i++) if (s_hint_tids[i]==(int32_t)tid) return;
    if (!strncmp(name, "PPU main", 8) || !strncmp(name, "rsx", 3) || !strncmp(name, "spu w", 5) ||
        !strncmp(name, "spurs kernel", 12))
        s_hint_tids[s_hint_n++] = (int32_t)tid;
}

/* ---- the host UI's font --------------------------------------------------
 * rsx_host_ui.c (font_build_android) asks for the 95 printable ASCII glyphs at
 * `px`: HostFont.build draws them into an alpha atlas and fills meta with the
 * atlas size, line height, ascent and each glyph's x, y, w, h, xoff, advance. */
extern "C" int racacit_android_font(int px, int* aw, int* ah, int* line_h, int* ascent,
                                    short glyph[95][6], unsigned char** pixels)
{
    JNIEnv* env = (JNIEnv*)SDL_AndroidGetJNIEnv();
    if (!env) return -1;
    static jclass s_cls;
    if (!s_cls) {
        jobject act = (jobject)SDL_AndroidGetActivity();
        if (!act) return -1;
        jclass ac = env->GetObjectClass(act);
        jobject loader = env->CallObjectMethod(act, env->GetMethodID(ac, "getClassLoader", "()Ljava/lang/ClassLoader;"));
        jclass lc = env->FindClass("java/lang/ClassLoader");
        jstring name = env->NewStringUTF(getenv("RACIT_FILES_SUB") ? "com.racacit.nexus.HostFont" : "com.racacit.recomp.HostFont");
        jobject cls = loader ? env->CallObjectMethod(loader, env->GetMethodID(lc, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;"), name) : nullptr;
        if (env->ExceptionCheck()) { env->ExceptionClear(); cls = nullptr; }
        if (cls) s_cls = (jclass)env->NewGlobalRef(cls);
        env->DeleteLocalRef(name); env->DeleteLocalRef(lc); env->DeleteLocalRef(ac); env->DeleteLocalRef(act);
        if (loader) env->DeleteLocalRef(loader);
        if (cls) env->DeleteLocalRef(cls);
        if (!s_cls) return -1;
    }
    jmethodID build = env->GetStaticMethodID(s_cls, "build", "(I[I)[B");
    if (!build) { env->ExceptionClear(); return -1; }
    jintArray meta = env->NewIntArray(4 + 95 * 6);
    jbyteArray atlas = (jbyteArray)env->CallStaticObjectMethod(s_cls, build, (jint)px, meta);
    if (env->ExceptionCheck() || !atlas) { env->ExceptionClear(); env->DeleteLocalRef(meta); return -1; }
    jint m[4 + 95 * 6];
    env->GetIntArrayRegion(meta, 0, 4 + 95 * 6, m);
    const jsize n = env->GetArrayLength(atlas);
    int rc = -1;
    if (m[0] > 0 && m[1] > 0 && n == m[0] * m[1]) {
        *pixels = (unsigned char*)malloc((size_t)n);
        if (*pixels) {
            env->GetByteArrayRegion(atlas, 0, n, (jbyte*)*pixels);
            *aw = m[0]; *ah = m[1]; *line_h = m[2]; *ascent = m[3];
            for (int c = 0; c < 95; c++) for (int k = 0; k < 6; k++) glyph[c][k] = (short)m[4 + c * 6 + k];
            rc = 0;
        }
    }
    env->DeleteLocalRef(atlas); env->DeleteLocalRef(meta);
    return rc;
}

extern "C" int racacit_companion_step(unsigned* mask, int* sticks, unsigned char ax[4],
                                      unsigned physical_mask, const unsigned char physical_ax[4], int modal)
{
    hint_tick();
    const unsigned presented=ppu_boot_frames_presented();
    const bool ready=vm_base && presented>0;
    nexus_state game; nexus_state_get(&game);
    const bool movie=ready && nexus_state_movie()!=0;
    bool physical=physical_mask!=0;
    for (unsigned i=0;i<4;i++) if (physical_ax[i]<104 || physical_ax[i]>152) physical=true;
    InputGuard guard;
    const uint64_t now=now_us(); // timestamp after acquiring ownership; cannot predate a newer UI command
    if (game.level!=s_game.level) s_level_epoch++;
    /* a snapshot that stopped (a load blocks the main thread) says nothing about now */
    const bool live=game.at_us && ps3_qpc_us()-game.at_us<1000000ull;
    s_game=game;
    CompanionContext context = {cellGcm_flip_request_count(),s_level_epoch,now,live?game.level:-1,
        ready,modal!=0,physical,movie,live && game.ratchet!=0};
    const CompanionOutput out=s_input.tick(context);
    s_presented=presented;
    *mask=out.mask; *sticks=out.sticks; memcpy(ax,out.ax,4);
    return out.mask || out.sticks;
}

extern "C" void rsx_vulkan_prepare_progress(int out[5]);

/* 0.2.0.36: the game screen's refresh rate (Hz) as Android runs it now, from RecompActivity (its display
 * listener); 0 until it says. */
extern "C" { volatile float g_racacit_display_hz = 0.0f; }

extern "C" {

JNIEXPORT void JNICALL Java_com_racacit_recomp_NativeBridge_setRefreshRate(JNIEnv*, jclass, jfloat hz)
{
    if (hz != g_racacit_display_hz)
        fprintf(stderr, "[cadence] game screen at %.1f Hz%c", (double)hz, 10);
    g_racacit_display_hz = hz;
}

/* The shader prepare's progress (RACACIT_PREPARE): state (0 starting, 1 reading,
 * 2 building, 3 done, 4 failed), handled, total, failed, without programs. */
JNIEXPORT jintArray JNICALL Java_com_racacit_recomp_NativeBridge_prepareProgress(JNIEnv* env, jclass)
{
    int v[5];
    rsx_vulkan_prepare_progress(v);
    jintArray a = env->NewIntArray(5);
    if (a) env->SetIntArrayRegion(a, 0, 5, (const jint*)v);
    return a;
}

JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_press(JNIEnv*, jclass, jint mask, jint frames)
{
    InputGuard guard; const uint64_t now=now_us();
    return s_input.press((unsigned)mask,(unsigned)frames,now);
}

/* A gameplay button (d-pad, R2) down or up, held with the controller (CompanionInput::hold). */
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_hold(JNIEnv*, jclass, jint mask, jboolean down)
{
    InputGuard guard; return s_input.hold((unsigned)mask,down!=0,now_us());
}

/* Weapon wheel direction 0-7, clockwise from the top: TRIANGLE opens the wheel,
 * the left stick points at the slot, letting go equips it. */
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_quickSelect(JNIEnv*, jclass, jint slot)
{
    InputGuard guard; return s_input.select(slot,now_us());
}
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_beginQuickSelect(JNIEnv*, jclass)
{
    InputGuard guard; return s_input.begin(now_us());
}
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_updateQuickSelect(JNIEnv*, jclass, jfloat x, jfloat y)
{
    if (!isfinite(x) || !isfinite(y) || x < -1 || x > 1 || y < -1 || y > 1) return CompanionInput::INVALID;
    int sector=-1;
    if (x*x+y*y>=0.0625f) {
        const double angle=atan2((double)x,-(double)y);
        sector=((int)floor(angle*4.0/3.14159265358979323846+0.5)+8)%8;
    }
    InputGuard guard; return s_input.update_direction(sector,now_us());
}
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_endQuickSelect(JNIEnv*, jclass, jboolean commit)
{
    InputGuard guard; return s_input.end(commit!=0,now_us());
}
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_pageQuickSelect(JNIEnv*, jclass, jint direction)
{
    InputGuard guard; return s_input.change_page(direction,now_us());
}

/* Equip a weapon the player owns: the game's own function, on its main thread. Not refused while the controller is
 * held, as the wheel is: tapping with a thumb on the stick is the normal way to use this. */
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_equip(JNIEnv*, jclass, jint weapon)
{
    {
        InputGuard guard; const uint64_t now=now_us();
        if (!s_input.enabled || !s_input.sampled || !s_input.context.ready) return CompanionInput::NOT_READY;
        if (!s_input.fresh(now)) return CompanionInput::STALLED;
        const CompanionContext& c=s_input.context;
        if (c.modal || c.movie || !c.ratchet || s_game.mode!=2 || s_game.locked) return CompanionInput::CONTEXT;
    }
    return nexus_state_equip(weapon) ? CompanionInput::OK : CompanionInput::INVALID;
}

JNIEXPORT void JNICALL Java_com_racacit_recomp_NativeBridge_cancel(JNIEnv*, jclass)
{
    InputGuard guard; s_input.cancel(now_us());
}
JNIEXPORT void JNICALL Java_com_racacit_recomp_NativeBridge_setActive(JNIEnv*, jclass, jboolean active)
{
    InputGuard guard; s_input.set_active(active!=0);
}

/* Open or close the in-game Settings menu (rsx_host_ui), as F1 does. */
JNIEXPORT void JNICALL Java_com_racacit_recomp_NativeBridge_openMenu(JNIEnv*, jclass)
{
    { InputGuard guard; s_input.finish(CompanionInput::CANCELLED); }
    SDL_Event ev; memset(&ev, 0, sizeof ev);
    ev.type = SDL_KEYDOWN; ev.key.state = SDL_PRESSED; ev.key.keysym.sym = SDLK_F1; ev.key.keysym.scancode = SDL_SCANCODE_F1;
    SDL_PushEvent(&ev);
    ev.type = SDL_KEYUP; ev.key.state = SDL_RELEASED;
    SDL_PushEvent(&ev);
}

/* The snapshot NativeBridge.java describes. Unknown things stay unknown (-1). Then QUICK_SLOTS: the weapons he owns;
 * HERO: 1 when known, and the five float words of nexus_state.hero; MAIN_WAIT: the PPU main thread's time in its SPU job
 * waits (us, running total) and its thread id (0 until announced); AB: the core swap A/B (main.cpp g_racacit_ab): on,
 * current mode, phases and fps x100 with it off, then with it on. */
JNIEXPORT jlongArray JNICALL Java_com_racacit_recomp_NativeBridge_stats(JNIEnv* env, jclass)
{
    enum { HERO=13+NEXUS_WHEEL_SLOTS, MAIN_WAIT=HERO+6, AB=MAIN_WAIT+2, N=AB+6 };
    jlong v[N]={0,0,0,-1,0,-1,0,0,0,-1,0,-1,-1};
    for (int i=0;i<NEXUS_WHEEL_SLOTS;i++) v[13+i]=-1;
    {
        InputGuard guard;
        const uint64_t now=now_us(); v[2]=(jlong)now;
        const CompanionContext& c=s_input.context;
        const bool fresh=s_input.fresh(now), game=fresh && c.level>=0;
        v[0]=c.frame; v[1]=s_presented; v[3]=game?s_game.weapon:-1;
        v[4]=(s_input.enabled?1:0)|(fresh?2:0)|(c.modal?4:0)|(c.ratchet?8:0)|(c.physical?16:0)|(c.movie?32:0)|(c.ready?64:0);
        v[5]=game?c.level:-1; v[6]=s_input.phase; v[7]=s_input.status; v[8]=s_input.generation;
        v[9]=s_input.sampled?(jlong)(now-c.now_us):-1;
        v[10]=s_input.phase!=CompanionInput::IDLE?(uint32_t)(c.frame-s_input.start_frame):0;
        if (game) for (int i=0;i<NEXUS_WHEEL_SLOTS;i++) v[13+i]=s_game.slots[i];
        v[HERO]=game && s_game.hero_ok;
        for (int i=0;i<5;i++) v[HERO+1+i]=s_game.hero[i];
        v[MAIN_WAIT]=(jlong)(__atomic_load_n(&g_racacit_main_wait_ticks, __ATOMIC_RELAXED) * 10u / 798u);
        v[MAIN_WAIT+1]=__atomic_load_n(&s_main_tid, __ATOMIC_RELAXED);
        for (int i=0;i<6;i++) v[AB+i]=g_racacit_ab[i];
    }
    jlongArray out = env->NewLongArray(N);
    if (out) env->SetLongArrayRegion(out, 0, N, v);
    return out;
}

}  // extern "C"
/* The same functions for com.racacit.nexus.NativeBridge: this game inside the RACiT app (its scripts/import_nexus.py). */
extern "C" {
JNIEXPORT void JNICALL Java_com_racacit_nexus_NativeBridge_setRefreshRate(JNIEnv*, jclass, jfloat hz) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_setRefreshRate")));
JNIEXPORT jintArray JNICALL Java_com_racacit_nexus_NativeBridge_prepareProgress(JNIEnv* env, jclass) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_prepareProgress")));
JNIEXPORT jint JNICALL Java_com_racacit_nexus_NativeBridge_press(JNIEnv*, jclass, jint mask, jint frames) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_press")));
JNIEXPORT jint JNICALL Java_com_racacit_nexus_NativeBridge_hold(JNIEnv*, jclass, jint mask, jboolean down) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_hold")));
JNIEXPORT jint JNICALL Java_com_racacit_nexus_NativeBridge_quickSelect(JNIEnv*, jclass, jint slot) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_quickSelect")));
JNIEXPORT jint JNICALL Java_com_racacit_nexus_NativeBridge_beginQuickSelect(JNIEnv*, jclass) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_beginQuickSelect")));
JNIEXPORT jint JNICALL Java_com_racacit_nexus_NativeBridge_updateQuickSelect(JNIEnv*, jclass, jfloat x, jfloat y) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_updateQuickSelect")));
JNIEXPORT jint JNICALL Java_com_racacit_nexus_NativeBridge_endQuickSelect(JNIEnv*, jclass, jboolean commit) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_endQuickSelect")));
JNIEXPORT jint JNICALL Java_com_racacit_nexus_NativeBridge_pageQuickSelect(JNIEnv*, jclass, jint direction) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_pageQuickSelect")));
JNIEXPORT jint JNICALL Java_com_racacit_nexus_NativeBridge_equip(JNIEnv*, jclass, jint weapon) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_equip")));
JNIEXPORT void JNICALL Java_com_racacit_nexus_NativeBridge_cancel(JNIEnv*, jclass) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_cancel")));
JNIEXPORT void JNICALL Java_com_racacit_nexus_NativeBridge_setActive(JNIEnv*, jclass, jboolean active) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_setActive")));
JNIEXPORT void JNICALL Java_com_racacit_nexus_NativeBridge_openMenu(JNIEnv*, jclass) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_openMenu")));
JNIEXPORT jlongArray JNICALL Java_com_racacit_nexus_NativeBridge_stats(JNIEnv* env, jclass) __attribute__((alias("Java_com_racacit_recomp_NativeBridge_stats")));
}
#endif
