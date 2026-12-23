/*
 * Quest for Booty on Android: RACiT's APK (com.racit.android.independent), made for the AYN Thor. This file is
 * Tools of Destruction Android's (rac-tod-android src/android/tod_android.cpp, 0.3.35) with QfB's folders and dump.
 *
 * libqfb.so is loaded by QfbActivity (the launcher's QfB game bar starts it in its own process, ":qfb"), after
 * libc++_shared.so and libSDL2.so, which are the same files A Crack in Time's libmain.so uses. SDLActivity calls
 * SDL_main, here: it brings SDL up, enters the game's folder, points the output at logcat (or log.txt), reads the
 * environment the launcher wrote, and runs qfb_main.cpp's tod_main on a thread with a big stack.
 *
 * Folders (the launcher makes them; the same layout as the Windows launcher's qfb\ folder):
 *   <files>/qfb/game/                    the player's game: the USA PlayStation Store release (NPUA80145) as its
 *                                        folder, PARAM.SFO + USRDIR (with the decrypted EBOOT.elf) at its top, or
 *                                        laid out as a disc (PS3_GAME/...); launch.env GAME=<folder> plays one in place
 *   <files>/qfb/data/                    the working folder: qfb.ini, dev_hdd0 (saves), cache, mods, log.txt
 *   <files>/qfb/launch.env               KEY=VALUE lines from the launcher for this start (GAME, TOD_EBOOT, ...)
 *   <files>/qfb/restart.env              written by a "back to the title screen" restart, read once (tod_android_ui.cpp)
 * Paths below data/ stay relative, as on Windows: cellGame keeps host paths in 128-byte buffers.
 */
#include <SDL2/SDL.h>
#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string>

#include "tod_android.h"

extern "C" int tod_main(int argc, char** argv);   /* qfb_main.cpp */

/* The runtime's diagnostics print host addresses as offsets from __ImageBase (the PE image base on Windows).
 * Here it is the ELF header of libqfb.so, so the same offsets resolve with llvm-symbolizer against it. */
__asm__(".globl __ImageBase\n.hidden __ImageBase\n.set __ImageBase, __ehdr_start");

static const char* const kTag = "racit-qfb";
static const char* const kGameName = "Quest for Booty";
static char s_root[1024];                  /* <files>/qfb */
static char s_eboot[1200];
static FILE* s_log_file;
static bool s_log_started;

extern "C" const char* tod_android_root(void) { return s_root; }

/* ---- output: stdout and stderr through a pipe, a line at a time, to logcat or log.txt ---- */

static void log_line(const char* line)
{
    if (s_log_file) { fputs(line, s_log_file); fputc('\n', s_log_file); }
    else __android_log_write(ANDROID_LOG_INFO, kTag, line);
}

static void* log_pump(void* arg)
{
    const int fd = (int)(intptr_t)arg;
    char line[1024]; size_t n = 0; char chunk[4096];
    for (;;) {
        const ssize_t got = read(fd, chunk, sizeof chunk);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        for (ssize_t i = 0; i < got; i++) {
            const char c = chunk[i];
            if (c != '\n' && n < sizeof line - 1) { line[n++] = c; continue; }
            line[n] = 0;
            log_line(line);
            n = 0;
            if (c != '\n') line[n++] = c;
        }
    }
    if (n) { line[n] = 0; log_line(line); }
    close(fd);
    return nullptr;
}

static void log_start(bool to_file)
{
    if (to_file && (s_log_file = fopen("log.txt", "w"))) setvbuf(s_log_file, NULL, _IOLBF, 0);
    int p[2];
    if (pipe(p) != 0) return;
    pthread_t t;
    if (pthread_create(&t, NULL, log_pump, (void*)(intptr_t)p[0]) == 0) {
        pthread_detach(t);
        dup2(p[1], STDOUT_FILENO);
        dup2(p[1], STDERR_FILENO);
        setvbuf(stdout, NULL, _IOLBF, 0);
        setvbuf(stderr, NULL, _IOLBF, 0);
        s_log_started = true;
    } else {
        close(p[0]);
    }
    close(p[1]);
}

extern "C" void tod_android_flush_log(void)
{
    fflush(stdout);
    fflush(stderr);
    if (s_log_file) fflush(s_log_file);
}

/* ---- the environment ---- */

/* KEY=VALUE lines (# comments); every key set, overwriting. Returns 1 if the file was there. */
static int env_file(const char* path)
{
    FILE* f = fopen(path, "r");
    if (!f) return 0;
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        char* nl = strpbrk(line, "\r\n"); if (nl) *nl = 0;
        char* eq = strchr(line, '=');
        if (line[0] == '#' || !eq || eq == line) continue;
        *eq = 0;
        setenv(line, eq + 1, 1);
    }
    fclose(f);
    return 1;
}

static void mkdirs(const char* path)
{
    char p[1200];
    snprintf(p, sizeof p, "%s", path);
    for (char* s = p + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}

static void fail(const char* msg)
{
    __android_log_print(ANDROID_LOG_ERROR, kTag, "%s", msg);
    fprintf(stderr, "ERROR: %s\n", msg);
    tod_android_flush_log();
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kGameName, msg, NULL);
}

/* qfb_main.cpp's startup_fail has written the message to stderr already. */
extern "C" void tod_android_error(const char* msg)
{
    __android_log_print(ANDROID_LOG_ERROR, kTag, "%s", msg);
    tod_android_flush_log();
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kGameName, msg, NULL);
}

#ifdef TOD_PGO_GEN
/* The profile-guided build's first stage (android/CMakeLists.txt): the counters to a file every 20 s, added to what is there
 * (%m: one file for the library), since Android kills the process rather than letting it exit. */
extern "C" int __llvm_profile_write_file(void);
extern "C" void __llvm_profile_set_filename(const char*);
extern "C" void __llvm_profile_reset_counters(void);
static void* pgo_thread(void*)
{
    for (;;) {
        sleep(20);
        const int r = __llvm_profile_write_file();
        __llvm_profile_reset_counters();
        printf("[pgo] counters written: %d\n", r);
    }
    return nullptr;
}
static void pgo_start(void)
{
    static char path[1300];
    snprintf(path, sizeof path, "%s/pgo_qfb_%%m.profraw", s_root);
    __llvm_profile_set_filename(path);
    pthread_t t;
    pthread_create(&t, nullptr, pgo_thread, nullptr);
}
#endif

static bool tod_android_setup(int* argc, char*** argv)
{
    /* Every timed sleep as long as asked (Linux adds 50 us of slack to each by default); threads inherit it. */
    prctl(PR_SET_TIMERSLACK, 1UL, 0, 0, 0);
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    /* The accelerometer as joystick 0 would push a real pad to port 1, which the game never reads. The back
     * button / gesture would close the game: trapped (the game's own pause menu quits). */
    SDL_SetHint(SDL_HINT_ACCELEROMETER_AS_JOYSTICK, "0");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_RUMBLE, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4_RUMBLE, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_PLAYER_LED, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "SDL initialization failed: %s", SDL_GetError());
        return false;
    }
    const char* base = SDL_AndroidGetExternalStoragePath();
    if (!base || !*base) base = SDL_AndroidGetInternalStoragePath();
    if (!base || !*base) { fail("The app's storage is not available."); return false; }
    snprintf(s_root, sizeof s_root, "%s/qfb", base);
    char path[1200];
    snprintf(path, sizeof path, "%s/data", s_root);
    mkdirs(path);
    if (chdir(path) != 0) { fail("Cannot enter the game's folder (Android/data/com.racit.android.independent/files/qfb/data)."); return false; }

    /* log.txt while the launcher's Logging is on (A Crack in Time's marker, <files>/debug), else logcat */
    snprintf(path, sizeof path, "%s/debug", base);
    log_start(access(path, F_OK) == 0);
#ifdef TOD_PGO_GEN
    pgo_start();
#endif

    /* The Windows launcher's environment for qfb_<release>.exe (Store::launch_qfb), relative to data/. */
    setenv("PS3_HDD0_ROOT", "dev_hdd0", 0);
    setenv("PS3_SAVEDATA_ROOT", "dev_hdd0/home/00000001/savedata", 0);
    setenv("TOD_INI", "qfb.ini", 0);                 /* qfb_main.cpp reads TOD_INI (QFB_INI on Windows) */
    setenv("TOD_MODS_DIR", "mods", 0);
    setenv("TOD_LEVEL_STREAMS_DIR", "cache/level_streams", 0);
    setenv("RSX_PSO_CACHE_DIR", "cache", 0);
    setenv("TOD_UPDATE_CHECK", "0", 0);
    setenv("RACACIT_LAUNCHER", "1", 0);
    setenv("RSX_BACKEND", "vulkan", 0);              /* the only renderer here (rsx_vulkan_engine.c) */
    setenv("TOD_OVERLAY", "1", 0);
    for (const char* d : { "dev_hdd0/home/00000001/savedata", "cache/level_streams", "mods" }) mkdirs(d);

    /* launch.env (the launcher, for this start), then restart.env (a restart to the title screen), once */
    snprintf(path, sizeof path, "%s/launch.env", s_root);
    env_file(path);
    snprintf(path, sizeof path, "%s/restart.env", s_root);
    if (env_file(path)) { unlink(path); printf("[android] restarted: restart.env applied\n"); }

    /* The draw engine's lanes (a D3D12 feature) and prep workers keep their state in plain volatiles written for x86's
     * ordering: never on arm64, whatever an env file says. The B2 draw thread (RSX_DRAW_SPLIT=2, the default as on
     * Windows) is __atomic throughout and runs here; RSX_DRAW_SPLIT=0 is the single-thread walker.
     * Set to 0, not unset: tod_main's performance defaults (qfb_main.cpp kPerf, set_default_env) would otherwise put
     * RSX_LANES=3 back, and set_default_env never overwrites a value that is there. */
    for (const char* k : { "RSX_LANES", "RSX_DRAW_WORKERS" }) {
        const char* v = getenv(k);
        if (v && *v && strcmp(v, "0")) printf("[android] %s=%s ignored: not on this platform\n", k, v);
        setenv(k, "0", 1);
    }

    /* The game: GAME=<folder> (used in place), else the imported copy in qfb/game. The USA Store release has PARAM.SFO and
     * USRDIR at its top (the runtime serves it as /dev_hdd0/game/NPUA80145, sys_fs.c ps3_vfs_hdd_game_from_disc); a
     * disc-style copy has them under PS3_GAME. */
    const char* game = getenv("GAME");
    std::string root = game && *game ? std::string(game) : std::string("../game");
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    setenv("PS3_VFS_ROOT", root.c_str(), 1);
    const char* el = getenv("TOD_EBOOT");
    if (el && *el) snprintf(s_eboot, sizeof s_eboot, "%s", el);
    else {
        static const char* const kTry[] = { "USRDIR/EBOOT.elf", "USRDIR/EBOOT.ELF", "PS3_GAME/USRDIR/EBOOT.elf", "PS3_GAME/USRDIR/EBOOT.ELF" };
        for (const char* t : kTry) {
            snprintf(s_eboot, sizeof s_eboot, "%s/%s", root.c_str(), t);
            if (access(s_eboot, R_OK) == 0) break;
        }
        if (access(s_eboot, R_OK) != 0) snprintf(s_eboot, sizeof s_eboot, "%s/USRDIR/EBOOT.elf", root.c_str());
    }
    {
        unsigned long long total_kb = 0, avail_kb = 0;
        if (FILE* f = fopen("/proc/meminfo", "r")) {
            char l[128];
            while (fgets(l, sizeof l, f)) { sscanf(l, "MemTotal: %llu kB", &total_kb); sscanf(l, "MemAvailable: %llu kB", &avail_kb); }
            fclose(f);
        }
        printf("[android] Quest for Booty for RACiT Android, native build %s %s; memory %llu MB, %llu MB free\n",
               __DATE__, __TIME__, total_kb / 1024, avail_kb / 1024);
        printf("[android] folder %s/data, game %s, EBOOT %s\n", s_root, root.c_str(), s_eboot);
    }
    if (access(s_eboot, R_OK) != 0) {
        char msg[1500];
        snprintf(msg, sizeof msg, "Quest for Booty is not set up yet: open it in the RACiT launcher's game bar and "
                                  "follow Set up (your USA PlayStation Store copy, NPUA80145, with its decrypted "
                                  "EBOOT.elf in USRDIR).\n\nNot found: %s", s_eboot);
        fail(msg);
        return false;
    }
    static char* s_argv[3] = { (char*)"qfb", s_eboot, NULL };
    *argc = 2; *argv = s_argv;
    return true;
}

/* SDLActivity calls SDL_main on a Java thread with a ~1 MB stack, and the guest's main thread runs on whatever
 * thread calls ppu_run (in tod_main): lifted code recurses as deep as the game does, so it gets 256 MB, as every
 * other guest thread does (A Crack in Time's Android main does the same). */
struct BigStack { int argc; char** argv; int rc; };
static void* tod_thread(void* p)
{
    BigStack* b = (BigStack*)p;
    b->rc = tod_main(b->argc, b->argv);
    return nullptr;
}

extern "C" __attribute__((visibility("default"))) int SDL_main(int argc, char* argv[])
{
    BigStack a = { argc, argv, 0 };
    if (!tod_android_setup(&a.argc, &a.argv)) {
        tod_android_flush_log();
        tod_android_leave(0);
        return 1;
    }
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256u << 20);
    pthread_t t;
    const int err = pthread_create(&t, &attr, tod_thread, &a);
    pthread_attr_destroy(&attr);
    if (err != 0) a.rc = tod_main(a.argc, a.argv);
    else pthread_join(t, nullptr);
    /* The game returned (it normally leaves through sys_process_exit): the process ends here, threads and all,
     * and the launcher comes back to the front. */
    printf("[android] the game returned %d\n", a.rc);
    tod_android_flush_log();
    tod_android_leave(0);
    _exit(a.rc);
}
