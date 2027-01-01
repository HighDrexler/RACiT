/*
 * Ratchet & Clank: Quest for Booty (PS3, BCES00301 European disc, EBOOT 1.01) -- recompiled: the runner.
 *
 * RACiT port, started 2026-12-14 from the RACiT Tools of Destruction port (rac-tod, itself TeRo17's
 * ratchet-tod-recomp): the same engine generation. This file is that runner's generic part (guest VM, ELF
 * load, HLE registration, frame clock, stall monitor, crash report) without any of ToD's game hooks: every
 * ToD guest address (frame limiter, aspect, menus, synth, fntrace) is left out until its QfB twin is found.
 *
 * Usage:  qfb.exe <path\to\EBOOT.elf>
 * Env:    PS3_VFS_ROOT (the disc root, holds PS3_GAME/), PS3_HDD0_ROOT, PS3_TITLE; qfb.ini (QFB_INI).
 */

#include <atomic>
#include <mutex>
#include "ppu_recomp.h"                 /* the lifter's: ppu_context and the function table */
#include "ps3emu/vm_watch.h"             /* texture write-watch (vm_watch_init, vm_commit_reserved) */
#include "ps3emu/beacon.h"               /* walker / presenter phase beacons */
#include "rsx_logv2.h"                   /* logv2: the structured second log (stall events) */
#include "win32_compat.h"                /* Sleep, CreateThread, VirtualAlloc... (<windows.h> on Windows) */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <string>
#include <vector>
#include <signal.h>
#include <stdarg.h>
#include <exception>
#include <filesystem>
#include "settings.h"                    /* qfb.ini (the shared .ini loader of the ToD port) */
#include "qfb_release.h"                 /* this build's release: title id, addresses, check words */
#define QFB_VERSION "0.7.0"

#ifdef _WIN32
#include <timeapi.h>                     /* timeBeginPeriod */
#include <intrin.h>                      /* __cpuidex, _xgetbv */
#include <direct.h>
#include <dbghelp.h>                     /* beacon stack dump (stall_monitor) */

/* PPU_HINT_PAUSE=<n>: the guest's priority hints (`or r31,r31,r31`, its delay/spin loops) execute n x
 * _mm_pause (read by recompiled/ppu_recomp_002.cpp after tools/patch_ppu_hints.py). Default 0 = off. */
extern "C" int g_ppu_hint_pause = [] { const char* e = getenv("PPU_HINT_PAUSE"); return e ? atoi(e) : 0; }();
#define mkdir(path, mode) _mkdir(path)
#endif

/* ---------------------------------------------------------------------------
 * TODO(tod): title-specific defaults. Nothing below is verified against the
 * game yet; these are placeholders so the first boot has a window title and a
 * disc root. Replace once the real values are known.
 * -----------------------------------------------------------------------*/
#define TOD_DEFAULT_TITLE     "Ratchet & Clank: Quest for Booty"
#define TOD_DEFAULT_VFS_ROOT  "game/disc"                              /* TODO: disc root (holds PS3_GAME/) */
#define TOD_DEFAULT_ELF       "elf/EBOOT.ELF"                          /* decrypted EBOOT (tools/self2elf.py) */

/* ---------------------------------------------------------------------------
 * What the scaffold gives this file (declarations as in the template)
 * -----------------------------------------------------------------------*/
extern "C" {
uint32_t ppu_load_elf(const char* path);      /* ELF -> guest RAM, returns entry OPD */
void     ppu_recomp_register(void);           /* generated: lifted table -> address map */
void     ppu_hle_init(void);                  /* firmware import NID -> HLE handler */
void     cellGame_init_from_paramsfo(const char* sfo_path);   /* libs/system/cellGame.c */
void     tod_input_init(void);                /* src/input/host_input.cpp */
void     tod_prompts_init(void);              /* src/patches/prompts.cpp */
#ifdef __ANDROID__
void     tod_overlay_init(void);              /* src/android/tod_android_ui.cpp: the save list and the YES / NO boxes */
#endif
void     ppu_sysprx_register(void);           /* boot-critical CRT (sys_initialize_tls, ...) */
void     ppu_fs_register(void);               /* cellFs over the real game directory */
void     lv2_init_syscalls(void);             /* the lv2 syscall table */
int      ppu_run(uint32_t entry_opd, uint32_t stack_top);

/* src/stubs/missing_hle.cpp: the port's own HLE handlers; the toolkit's
 * ppu_hle_init runs after it, so these win. */
void     ps3_load_prx_modules(void);

extern const char* ppu_vfs_root;              /* host dir the PS3 mount points map into */
extern int     g_sys_process_exit_called;
extern int32_t g_sys_process_exit_code;

uint8_t* vm_base = nullptr;                   /* host symbol the runtime links against */
extern uint32_t ppu_vm_size;                  /* ppu_loader.cpp: the OOB guard */

typedef void (*ps3_guest_caller_fn)(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern ps3_guest_caller_fn g_ps3_guest_caller;
uint64_t ppu_guest_call(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t, uint64_t);

extern const char* g_hle_inflight[];                /* ppu_hle.cpp: the HLE each guest tid is inside (64 slots) */
void     ppu_report_guest_lrs(void);               /* ppu_loader.cpp: every thread's lr/r3/sp */
void     ppu_report_guest_chains(int depth);        /* ppu_loader.cpp: lr/cia + back-chain return addresses */
extern "C" void (*g_ppu_chain_hook)(unsigned tid, const uint64_t* gpr, uint64_t lr, uint64_t ctr, uint32_t cia);   /* frz107: per-thread extra dump in the [stall] probe */
extern "C" void spu_promote_settings(void);            /* spu_drain.c: SPU_PROMOTE_CHECK read after qfb.ini (the tables register before main) */
extern "C" void anim_cap_init(void);                   /* capture_patch.c: reads the SPU_HLE_WID0 / ANIM_* environment (frz107: called from main after tod.ini) */
extern "C" void anim_hle_dump_stall(void);        /* anim_hle.c: the SPU anim consumer (wid0) state */
extern "C" void spurs_policy_dump_stall(void);    /* spurs_policy.c: resident policy-module contexts (image_id, pc, reservation) */
extern uint32_t ppu_hle_inject_base;                /* cellGcmSys.c: the GCM window (labels, put/get/ref) */
extern void (*g_gcm_fifo_kick_hook)(void);          /* cellGcmSys.c: ring-full recycle wakes the walker */
extern int  (*g_lv2_usleep_hook)(uint32_t lr, uint64_t usec);   /* sys_timer.c: every guest usleep */
void     cellGcmTickVBlank(void);
void     cellGcmTickFlip(void);
int      cellGcm_take_flip_pending(void);
void     cellGcm_rsx_process_fifo(void);
unsigned cellGcm_flip_request_count(void);
}

/* RSX present backend: D3D12 on Windows, null (headless) elsewhere. */
#if defined(_WIN32)
extern "C" int  rsx_d3d12_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_d3d12_backend_present(void);
extern "C" void rsx_draw_engine_trace_after(long after);
extern "C" int  rsx_d3d12_backend_pump_messages(void);
extern "C" void rsx_host_window_escape_closes(int on);   /* rsx_host_mouse.h */
extern "C" void qfb_ui_env_init(const char* settings_path);
extern "C" void qfb_discord_hook_install(void);   /* src/discord/discord_level.cpp: the level from the archives opened */
extern "C" void tod_discord_start(void);          /* src/discord/discord_rpc.cpp: Rich Presence thread */   /* src/ui/qfb_ui.cpp: RACiT's Settings menu */


#  define rsx_backend_init    rsx_d3d12_backend_init
#  define rsx_backend_present rsx_d3d12_backend_present
#  define rsx_backend_pump    rsx_d3d12_backend_pump_messages
#  define RSX_BACKEND_NAME    "D3D12"
#elif defined(__ANDROID__)
/* Android (RACiT's APK, libqfb.so): the draw engine over Vulkan -- A Crack in Time's Android renderer (src/acitr) by
 * default, as Tools of Destruction Android; its window is SDL's. The pump applies the posted settings rows first
 * (src/android/tod_android_ui.cpp). The Android parts are ToD Android's (rac-tod-android 0.3.35). */
#include "android/tod_android.h"
#include <sys/mman.h>                    /* mmap: the guest space (alloc_guest_vm) */
#include <errno.h>
extern "C" void rsx_draw_engine_trace_after(long after);
extern "C" int  rsx_vulkan_engine_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_draw_engine_present_buffer(uint32_t buffer_id);
extern "C" uint32_t cellGcmGetCurrentDisplayBufferId(void);
static void rsx_android_present(void) { rsx_draw_engine_present_buffer(cellGcmGetCurrentDisplayBufferId()); }
#  define rsx_backend_init    rsx_vulkan_engine_init
#  define rsx_backend_present rsx_android_present
#  define rsx_backend_pump    tod_android_pump
#  define RSX_BACKEND_NAME    "Vulkan (Android)"
#else
extern "C" int  rsx_null_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_null_backend_present(void);
extern "C" int  rsx_null_backend_pump_messages(void);
#  define rsx_backend_init    rsx_null_backend_init
#  define rsx_backend_present rsx_null_backend_present
#  define rsx_backend_pump    rsx_null_backend_pump_messages
#  define RSX_BACKEND_NAME    "null (headless software)"
#endif

#define VM_SIZE       0x100010000ull   /* the full 32-bit guest space + a 64K guard */
#define STACK_TOP     0x0FF00000u      /* main-thread stack, below the 0x10000000 segment */
#define WINDOW_WIDTH  1280
#define WINDOW_HEIGHT 720

/* ---------------------------------------------------------------------------
 * Frame clock (the template's: vblank/flip ticks off real time, FIFO drains,
 * present on guest flips)
 * -----------------------------------------------------------------------*/
static volatile LONG g_frames_presented = 0;

/* The FIFO walker (frame_clock's cellGcm_rsx_process_fifo) sleeps between
 * drains. Two things want it NOW instead of up to 4 ms later: the ring-full
 * recycle in cellGcmSys.c (it waits for the walker to drain the tail) and a
 * guest thread polling with usleep while put != get (it is waiting on
 * something only a drain writes). Both go through this event. */
static HANDLE s_kick_event;
static void fifo_kick(void)
{
    if (s_kick_event) SetEvent(s_kick_event);
}
/* QFB_RAWSPU_SLEEP=1 keeps the game's 100 ms sleep after each sys_raw_spu_create (2026-12-15, run stall2: at level entry the
 * game makes its two raw SPUs and sleeps 100 ms after each, the main thread's whole 200 ms of a 477 ms frame while every
 * other thread idled). Our raw SPU is ready when the syscall returns (spu_raw.c: the window is set up synchronously; the
 * guest then loads LS through it and starts it), so the wait buys nothing here. */
static bool rawspu_sleep_skip(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("QFB_RAWSPU_SLEEP"); on = (e && e[0] == '1') ? 0 : 1; }
    return on == 1;
}
static int guest_usleep_hook(uint32_t lr, uint64_t usec)
{
    if (vm_read32(ppu_hle_inject_base + 0x2000u) != vm_read32(ppu_hle_inject_base + 0x2004u))
        fifo_kick();
    if (lr == QFB_RAWSPU_SLEEP_LR && usec == 100000u && rawspu_sleep_skip()) {
        static LONG s_n = 0;
        if (InterlockedIncrement(&s_n) <= 4)
            fprintf(stderr, "[rawspu] the game's 100 ms wait after sys_raw_spu_create skipped (QFB_RAWSPU_SLEEP=1 keeps it)\n");
        return 1;                        /* 1: the sleep is skipped */
    }
    return 0;                            /* 0: still sleep as asked */
}

extern "C" unsigned ppu_boot_frames_presented(void) { return (unsigned)g_frames_presented; }

static void present_guest_frame(void)
{
    BEACON_PUSH("present_guest_frame");
    rsx_backend_present();
    BEACON_POP();
    InterlockedIncrement(&g_frames_presented);
}

/* Where the walker / presenter are, from the phase beacons (ps3emu/beacon.h):
 * "outer > inner (ms in it)". Read-only, racy by design. */
static void beacon_report(void)
{
    static const char* const nm[BEACON_SLOTS] = { "walker", "presenter" };
    const unsigned long long now = ps3_beacon_ms();
    for (int s = 0; s < BEACON_SLOTS; s++) {
        const ps3_beacon_t* b = &g_ps3_beacon[s];
        int d = b->depth;
        char line[512]; int n = snprintf(line, sizeof line, "[STALL] beacon %-9s tid=%lu:", nm[s], b->tid);
        if (d <= 0) n += snprintf(line + n, sizeof line - n, " idle / not in an instrumented phase");
        if (d > BEACON_DEPTH) d = BEACON_DEPTH;
        for (int i = 0; i < d && n < (int)sizeof line - 80; i++) {
            const char* name = b->name[i];
            n += snprintf(line + n, sizeof line - n, "%s %s (%llu ms)", i ? " >" : "", name ? name : "?", now - b->t0[i]);
        }
        fprintf(stderr, "%s\n", line);
    }
    const unsigned long long rw = g_ps3_recycle_wait_since;
    if (rw) fprintf(stderr, "[STALL] a guest thread is in the FIFO ring-full recycle wait for %llu ms\n", now - rw);
}

#ifdef _WIN32
/* Host stack of another thread, once: suspended only long enough to unwind with the
 * RtlVirtualUnwind tables (no allocation while it is stopped), symbolised after it runs again. */
static int beacon_unwind(HANDLE h, DWORD64* fr, int max)
{
    CONTEXT ctx; memset(&ctx, 0, sizeof ctx); ctx.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(h, &ctx)) return 0;
    int n = 0;
    __try {
        while (n < max && ctx.Rip) {
            fr[n++] = ctx.Rip;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
            if (!rf) { ctx.Rip = *(DWORD64*)ctx.Rsp; ctx.Rsp += 8; }
            else { PVOID hd = NULL; DWORD64 ef = 0; RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, rf, &ctx, &hd, &ef, NULL); }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}
static void beacon_dump_stack(const char* label, DWORD tid)
{
    if (!tid) { fprintf(stderr, "[STALL] stack %s: no thread\n", label); return; }
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!h) { fprintf(stderr, "[STALL] stack %s: OpenThread(%lu) failed\n", label, (unsigned long)tid); return; }
    DWORD64 fr[48]; int n = 0;
    if (SuspendThread(h) != (DWORD)-1) { n = beacon_unwind(h, fr, 48); ResumeThread(h); }
    CloseHandle(h);
    static bool symok = false, symtried = false;
    if (!symtried) {
        symtried = true;
        char dir[MAX_PATH]; GetModuleFileNameA(NULL, dir, sizeof dir);
        char* sl = strrchr(dir, '\\'); if (sl) *sl = 0;
        SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        symok = SymInitialize(GetCurrentProcess(), dir, TRUE) != FALSE;
    }
    fprintf(stderr, "[STALL] host stack %s (tid %lu, %d frames):\n", label, (unsigned long)tid, n);
    for (int i = 0; i < n; i++) {
        char buf[sizeof(SYMBOL_INFO) + 256]; SYMBOL_INFO* si = (SYMBOL_INFO*)buf;
        memset(si, 0, sizeof *si); si->SizeOfStruct = sizeof(SYMBOL_INFO); si->MaxNameLen = 255;
        DWORD64 disp = 0; DWORD ldisp = 0; IMAGEHLP_LINE64 ln; memset(&ln, 0, sizeof ln); ln.SizeOfStruct = sizeof ln;
        IMAGEHLP_MODULE64 mi; memset(&mi, 0, sizeof mi); mi.SizeOfStruct = sizeof mi;
        const bool haveMod = symok && SymGetModuleInfo64(GetCurrentProcess(), fr[i], &mi);
        if (symok && SymFromAddr(GetCurrentProcess(), fr[i], &disp, si)) {
            if (SymGetLineFromAddr64(GetCurrentProcess(), fr[i], &ldisp, &ln))
                fprintf(stderr, "[STALL]   #%02d %016llX %s!%s+0x%llX (%s:%lu)\n", i, (unsigned long long)fr[i],
                        haveMod ? mi.ModuleName : "?", si->Name, (unsigned long long)disp, ln.FileName, (unsigned long)ln.LineNumber);
            else
                fprintf(stderr, "[STALL]   #%02d %016llX %s!%s+0x%llX\n", i, (unsigned long long)fr[i],
                        haveMod ? mi.ModuleName : "?", si->Name, (unsigned long long)disp);
        } else
            fprintf(stderr, "[STALL]   #%02d %016llX %s\n", i, (unsigned long long)fr[i], haveMod ? mi.ModuleName : "?");
    }
}
#endif

/* Stall monitor. When no guest flip has been requested for TOD_STALL_SECS
 * (default 6; 0 disables) print what the guest is doing: FIFO put/get/ref
 * from the GCM control block (ppu_hle_inject_base+0x2000/4/8), the label
 * area, and every guest thread's lr/cia and back-chain return addresses.
 * Repeats every TOD_STALL_SECS while the stall lasts. Read-only. */
extern "C" void ps3_scring_dump(const char* path);
static DWORD WINAPI stall_monitor(LPVOID)
{
    const char* e = getenv("TOD_STALL_SECS");
    const int secs = e ? atoi(e) : 6;
    if (secs <= 0) return 0;
    unsigned last = ~0u;
    ULONGLONG since = GetTickCount64();
    for (;;) {
        Sleep(500);
        const unsigned fc = cellGcm_flip_request_count();
        const ULONGLONG now = GetTickCount64();
        static ULONGLONG s_status = 0;   /* a heartbeat every 10 s: the flip count is the measure of progress */
        if (now - s_status >= 10000) {
            s_status = now;
            fprintf(stderr, "[STATUS] flips=%u presented=%ld\n", fc, g_frames_presented);
        }
        if (fc != last) { last = fc; since = now; continue; }
        if (now - since < (ULONGLONG)secs * 1000) continue;
        since = now;
        const uint32_t w = ppu_hle_inject_base;
        fprintf(stderr, "[STALL] no flip for %d s (flips=%u presented=%ld)  FIFO put=%08X get=%08X ref=%08X\n",
                secs, fc, g_frames_presented, vm_read32(w + 0x2000u), vm_read32(w + 0x2004u), vm_read32(w + 0x2008u));
        V2EV("stall", "\"no_flip_s\":%d,\"flips\":%u,\"presented\":%ld,\"fifo\":[\"%08X\",\"%08X\",\"%08X\"]",
             secs, fc, g_frames_presented, vm_read32(w + 0x2000u), vm_read32(w + 0x2004u), vm_read32(w + 0x2008u));
        fprintf(stderr, "[STALL] labels:");
        for (int i = 0; i < 16; i++) fprintf(stderr, " %08X", vm_read32(w + (uint32_t)i * 0x10u));
        fprintf(stderr, "\n");
        /* TOD_STALL_PEEK=addr[,*addr...] (hex): dump 16 guest words at each
         * address; each leading '*' reads the word there first and dumps from it; +off adds. */
        if (const char* pk = getenv("TOD_STALL_PEEK")) {
            char tmp[256]; strncpy(tmp, pk, sizeof tmp - 1); tmp[sizeof tmp - 1] = 0;
            for (char* tok = strtok(tmp, ","); tok; tok = strtok(NULL, ",")) {
                int nd = 0; while (tok[nd] == '*') nd++;
                uint32_t a = (uint32_t)strtoul(tok + nd, NULL, 16);
                for (int k = 0; k < nd; k++) a = vm_read32(a);
                if (const char* pl = strchr(tok, '+')) a += (uint32_t)strtoul(pl + 1, NULL, 16);   /* *addr+off */
                fprintf(stderr, "[STALL] peek %s -> %08X:", tok, a);
                for (int i = 0; i < 16; i++) fprintf(stderr, " %08X", vm_read32(a + 4u * i));
                fprintf(stderr, "\n");
            }
        }
        for (unsigned t = 0; t < 64u; t++)
            if (g_hle_inflight[t]) fprintf(stderr, "[STALL] guest-tid %-3u inside HLE %s\n", t, g_hle_inflight[t]);
        beacon_report();
#ifdef _WIN32
        { static bool stacks_done = false;   /* once, at the first stall */
          if (!stacks_done) {
              stacks_done = true;
              beacon_dump_stack("walker", g_ps3_beacon[BEACON_WALKER].tid);
              beacon_dump_stack("presenter", g_ps3_beacon[BEACON_PRESENTER].tid);
          } }
#endif
        ppu_report_guest_chains(12);
        /* PS3_SCRING=1: dump the syscall ring once, at the first stall. */
        { static bool dumped = false;
          if (!dumped && getenv("PS3_SCRING")) { dumped = true; ps3_scring_dump("out\\scring.txt"); } }
    }
    return 0;
}

#ifdef _WIN32
/* TOD_STALL_MS=<ms> (perf115; default off): millisecond stall probe for the unexplained 50-60 ms frame stalls (hitch104: 66 frames
 * with no event attached). Adapted from RACiT's runtime patch (MIT, (c) 2026 HighDrexler; ps3recomp-0001-racacit-runtime-fixes
 * P:24911-25030, ppu_stall_probe / ppu_stall_host_stacks). When no frame has been PRESENTED for <ms> ms (after at least 20
 * steady frames, so loading screens and menus are not reported) it prints once per stall:
 *   [stall]       the gap so far, flip/present counters
 *   [stall-host]  every host thread: RIP + the return addresses found on its stack, as RVAs into tod.exe (or module+offset),
 *                 and the thread name when it has one (spu img N, raw spu N, ...). A thread is stopped only for
 *                 GetThreadContext and a copy of 8 KB of stack; no lock is taken while any thread is stopped.
 *   [STALL] beacon / [CHAIN]  the walker / presenter phase beacons and every guest PPU thread's cia/lr/back-chain (the old monitor's).
 * Then "[stall] ended" with the real length. At most TOD_STALL_MAX (default 16) dumps per session. The dump itself costs a few ms.
 * TOD_STALL_SYM=1 also symbolises with dbghelp (loads the 300 MB PDB: seconds, hundreds of MB; off by default, use
 * log\perf115\resolve.py offline instead). */
#include <tlhelp32.h>
namespace {
struct stall_thr { DWORD tid; HANDLE h; int got; DWORD64 rip, rsp; unsigned nw; uint64_t stk[1024]; };
stall_thr s_sth[256];
void stall_exe_range(uintptr_t* base, uintptr_t* lo, uintptr_t* hi)
{
    static uintptr_t b, l, h;
    if (!b) {
        b = (uintptr_t)GetModuleHandleA(NULL);
        const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(b + ((const IMAGE_DOS_HEADER*)b)->e_lfanew);
        const IMAGE_SECTION_HEADER* sh = IMAGE_FIRST_SECTION(nt);
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++)
            if (sh[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) {
                const uintptr_t a = b + sh[i].VirtualAddress, e = a + sh[i].Misc.VirtualSize;
                if (!l || a < l) l = a;
                if (e > h) h = e;
            }
    }
    *base = b; *lo = l; *hi = h;
}
void stall_addr_str(uintptr_t a, uintptr_t base, uintptr_t lo, uintptr_t hi, char* out, size_t n)
{
    if (a >= lo && a < hi) { snprintf(out, n, "exe+%llX", (unsigned long long)(a - base)); return; }
    HMODULE m = NULL; char mn[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &m) && m) {
        GetModuleFileNameA(m, mn, sizeof mn);
        const char* s = strrchr(mn, '\\'); if (s) memmove(mn, s + 1, strlen(s));
    }
    snprintf(out, n, "%s+%llX", mn, (unsigned long long)(a - (uintptr_t)m));
}
void stall_dump_host_threads(void)
{
    uintptr_t base, lo, hi; stall_exe_range(&base, &lo, &hi);
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    int nt = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te; te.dwSize = sizeof te;
    for (BOOL ok = Thread32First(snap, &te); ok && nt < 256; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        if (!h) continue;
        s_sth[nt].tid = te.th32ThreadID; s_sth[nt].h = h; s_sth[nt].got = 0; s_sth[nt].nw = 0; nt++;
    }
    CloseHandle(snap);
    /* The critical part: nothing but the kernel calls below runs while a thread is stopped. */
    for (int i = 0; i < nt; i++) {
        stall_thr& t = s_sth[i];
        CONTEXT c; c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (SuspendThread(t.h) != (DWORD)-1) {
            if (GetThreadContext(t.h, &c)) {
                t.got = 1; t.rip = c.Rip; t.rsp = c.Rsp;
                MEMORY_BASIC_INFORMATION mi;
                if (VirtualQuery((const void*)c.Rsp, &mi, sizeof mi) && mi.State == MEM_COMMIT) {
                    const uintptr_t end = (uintptr_t)mi.BaseAddress + mi.RegionSize;
                    size_t n = (end - c.Rsp) / 8; if (n > 1024) n = 1024;
                    memcpy(t.stk, (const void*)c.Rsp, n * 8); t.nw = (unsigned)n;
                }
            }
            ResumeThread(t.h);
        }
    }
    typedef HRESULT (WINAPI *pfnGTD)(HANDLE, PWSTR*);
    static pfnGTD gtd = (pfnGTD)GetProcAddress(GetModuleHandleA("kernelbase.dll"), "GetThreadDescription");
    static const bool sym = getenv("TOD_STALL_SYM") != NULL;
    static bool symok = false, symtried = false;
    if (sym && !symtried) {
        symtried = true;
        char dir[MAX_PATH]; GetModuleFileNameA(NULL, dir, sizeof dir);
        char* sl = strrchr(dir, '\\'); if (sl) *sl = 0;
        SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        symok = SymInitialize(GetCurrentProcess(), dir, TRUE) != FALSE;
    }
    for (int i = 0; i < nt; i++) {
        stall_thr& t = s_sth[i];
        if (t.got) {
            char line[1400]; int o = 0;
            char nm[64] = "";
            if (gtd) { PWSTR w = NULL; if (SUCCEEDED(gtd(t.h, &w)) && w) { if (*w) { snprintf(nm, sizeof nm, " \"%.40ls\"", w); } LocalFree(w); } }
            char a[300]; stall_addr_str((uintptr_t)t.rip, base, lo, hi, a, sizeof a);
            o += snprintf(line + o, sizeof line - o, "[stall-host] tid %lu%s: %s", (unsigned long)t.tid, nm, a);
            if (symok) {
                char buf[sizeof(SYMBOL_INFO) + 256]; SYMBOL_INFO* si = (SYMBOL_INFO*)buf;
                memset(si, 0, sizeof *si); si->SizeOfStruct = sizeof(SYMBOL_INFO); si->MaxNameLen = 255; DWORD64 d = 0;
                if (SymFromAddr(GetCurrentProcess(), t.rip, &d, si)) o += snprintf(line + o, sizeof line - o, " (%s+0x%llX)", si->Name, (unsigned long long)d);
            }
            int ret = 0;
            for (unsigned k = 0; k < t.nw && ret < 12 && o < (int)sizeof line - 40; k++) {
                const uintptr_t w = (uintptr_t)t.stk[k];
                if (w < lo + 8 || w >= hi) continue;
                const uint8_t* p = (const uint8_t*)w;   /* a return address follows a call */
                if (p[-5] == 0xE8 || (p[-2] == 0xFF && (p[-1] & 0x38) == 0x10) || (p[-3] == 0xFF && (p[-2] & 0x38) == 0x10) ||
                    (p[-6] == 0xFF && (p[-5] & 0x38) == 0x10) || (p[-7] == 0xFF && (p[-6] & 0x38) == 0x10)) {
                    o += snprintf(line + o, sizeof line - o, " %llX", (unsigned long long)(w - base)); ret++;
                }
            }
            fprintf(stderr, "%s\n", line);
        }
        CloseHandle(t.h);
    }
    fflush(stderr);
}
/* TOD_STALL_LITE=1 (cheap path): the hot threads are found once (and again every 5 s from the probe's idle loop), their handles and
 * names kept; a snapshot is then only SuspendThread + GetThreadContext + a 8 KB stack copy + ResumeThread per thread, the stack walk
 * (return addresses into the exe, at most 12) after every thread is running again, and ONE fwrite. Phase times go to the "[stall] lite:" line. */
static const char* const s_lite_names[] = { "ppu main", "rsx walker", "rsx lane", "rsx draw B2", "rsx encode", "spurs worker", "spurs kernel", "raw spu" };
struct lite_thr { DWORD tid; HANDLE h; char name[48]; };
struct lite_cap { DWORD64 rip, rsp; unsigned nw; int got; uint64_t stk[1024]; };
struct lite_mod { uintptr_t ab; char name[40]; };
lite_thr s_lt[64]; int s_nlt = 0; ULONGLONG s_lt_tick = 0; double s_lt_names_ms = 0.0;
lite_cap s_lc[64];
lite_mod s_lm[48]; int s_nlm = 0;
double s_lite_ph[4]; double s_lite_susp_max = 0.0;   /* suspend, walk, (unused), print: ms summed over the snapshots of one dump */
double lite_now_ms(void)
{
    static LARGE_INTEGER f; LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}
void stall_lite_refresh(void)
{
    const double t0 = lite_now_ms();
    for (int i = 0; i < s_nlt; i++) CloseHandle(s_lt[i].h);
    s_nlt = 0;
    typedef HRESULT (WINAPI *pfnGTDl)(HANDLE, PWSTR*);
    static pfnGTDl gtdl = (pfnGTDl)GetProcAddress(GetModuleHandleA("kernelbase.dll"), "GetThreadDescription");
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te; te.dwSize = sizeof te;
        for (BOOL ok = Thread32First(snap, &te); ok && s_nlt < 64; ok = Thread32Next(snap, &te)) {
            if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
            HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            if (!h) continue;
            char nb[96] = ""; PWSTR w = NULL;
            if (gtdl && SUCCEEDED(gtdl(h, &w)) && w) { snprintf(nb, sizeof nb, "%.80ls", w); LocalFree(w); }
            bool keep = false;
            for (size_t k = 0; k < sizeof s_lite_names / sizeof s_lite_names[0]; k++) if (strstr(nb, s_lite_names[k])) { keep = true; break; }
            if (!keep) { CloseHandle(h); continue; }
            s_lt[s_nlt].tid = te.th32ThreadID; s_lt[s_nlt].h = h; snprintf(s_lt[s_nlt].name, sizeof s_lt[s_nlt].name, "%s", nb); s_nlt++;
        }
        CloseHandle(snap);
    }
    s_lt_tick = GetTickCount64();
    s_lt_names_ms = lite_now_ms() - t0;
}
static void lite_modstr(uintptr_t a, char* out, size_t n)
{
    MEMORY_BASIC_INFORMATION mi; uintptr_t ab = 0;
    if (VirtualQuery((const void*)a, &mi, sizeof mi)) ab = (uintptr_t)mi.AllocationBase;
    if (!ab) { snprintf(out, n, "?+%llX", (unsigned long long)a); return; }
    for (int i = 0; i < s_nlm; i++)
        if (s_lm[i].ab == ab) { snprintf(out, n, "%s+%llX", s_lm[i].name, (unsigned long long)(a - ab)); return; }
    char mn[MAX_PATH] = "?";
    GetModuleFileNameA((HMODULE)ab, mn, sizeof mn);
    const char* s = strrchr(mn, '\\'); s = s ? s + 1 : mn;
    if (s_nlm < 48) { s_lm[s_nlm].ab = ab; snprintf(s_lm[s_nlm].name, sizeof s_lm[s_nlm].name, "%s", s); s_nlm++; }
    snprintf(out, n, "%s+%llX", s, (unsigned long long)(a - ab));
}
void stall_lite_snapshot(int k, double since_ms)
{
    uintptr_t base, lo, hi; stall_exe_range(&base, &lo, &hi);
    const double t0 = lite_now_ms();
    double smax = 0.0;
    for (int i = 0; i < s_nlt; i++) {
        lite_cap& c = s_lc[i]; c.got = 0; c.nw = 0;
        const double a0 = lite_now_ms();
        CONTEXT cx; cx.ContextFlags = CONTEXT_CONTROL;
        if (SuspendThread(s_lt[i].h) != (DWORD)-1) {
            if (GetThreadContext(s_lt[i].h, &cx)) {
                c.got = 1; c.rip = cx.Rip; c.rsp = cx.Rsp;
                MEMORY_BASIC_INFORMATION mi;
                if (VirtualQuery((const void*)cx.Rsp, &mi, sizeof mi) && mi.State == MEM_COMMIT) {
                    const uintptr_t end = (uintptr_t)mi.BaseAddress + mi.RegionSize;
                    size_t n = (end - cx.Rsp) / 8; if (n > 1024) n = 1024;
                    memcpy(c.stk, (const void*)cx.Rsp, n * 8); c.nw = (unsigned)n;
                }
            }
            ResumeThread(s_lt[i].h);
        }
        const double d = lite_now_ms() - a0; if (d > smax) smax = d;
    }
    const double t1 = lite_now_ms();
    static char buf[65536]; int o = 0;
    for (int i = 0; i < s_nlt; i++) {
        const lite_cap& c = s_lc[i];
        if (!c.got || o > (int)sizeof buf - 1800) continue;
        o += snprintf(buf + o, sizeof buf - o, "[stall-host] snap %d +%.0f ms tid %lu%s%s%s: ", k, since_ms, (unsigned long)s_lt[i].tid,
                      s_lt[i].name[0] ? " \"" : "", s_lt[i].name, s_lt[i].name[0] ? "\"" : "");
        if ((uintptr_t)c.rip >= lo && (uintptr_t)c.rip < hi) o += snprintf(buf + o, sizeof buf - o, "exe+%llX", (unsigned long long)(c.rip - base));
        else { char a[120]; lite_modstr((uintptr_t)c.rip, a, sizeof a); o += snprintf(buf + o, sizeof buf - o, "%s", a); }
        int ret = 0;
        for (unsigned j = 0; j < c.nw && ret < 12; j++) {
            const uintptr_t w = (uintptr_t)c.stk[j];
            if (w < lo + 8 || w >= hi) continue;
            const uint8_t* q = (const uint8_t*)w;   /* a return address follows a call */
            if (q[-5] == 0xE8 || (q[-2] == 0xFF && (q[-1] & 0x38) == 0x10) || (q[-3] == 0xFF && (q[-2] & 0x38) == 0x10) ||
                (q[-6] == 0xFF && (q[-5] & 0x38) == 0x10) || (q[-7] == 0xFF && (q[-6] & 0x38) == 0x10)) {
                o += snprintf(buf + o, sizeof buf - o, " %llX", (unsigned long long)(w - base)); ret++;
            }
        }
        buf[o++] = '\n';
    }
    const double t2 = lite_now_ms();
    if (o) { fwrite(buf, 1, (size_t)o, stderr); fflush(stderr); }
    const double t3 = lite_now_ms();
    s_lite_ph[0] += t1 - t0; s_lite_ph[1] += t2 - t1; s_lite_ph[3] += t3 - t2;
    if (smax > s_lite_susp_max) s_lite_susp_max = smax;
}
/* frz107: guided read for a PPU thread parked in func_0048DCB0 (waits for the completion flag of an animation command; frz106 report).
 * Everything is read through VirtualQuery + SEH, so a wild guest address cannot crash the dump. Only runs inside the [stall] dump. */
bool stall_rd32(uint32_t ea, uint32_t* out)
{
    if (!vm_base || (ea & 3u) || ea < 0x10000u || ea > 0xE0000000u - 4u) return false;
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery(vm_base + ea, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    __try { *out = __builtin_bswap32(*(volatile const uint32_t*)(vm_base + ea)); } __except (1) { return false; }
    return true;
}
void stall_words(const char* tag, uint32_t ea, int nwords)
{
    char b[400]; int o = snprintf(b, sizeof b, "[anim-wait]   %s @%08X:", tag, ea);
    for (int k = 0; k < nwords && o < (int)sizeof b - 12; k++) {
        uint32_t v; if (stall_rd32(ea + 4u * k, &v)) o += snprintf(b + o, sizeof b - o, " %08X", v); else o += snprintf(b + o, sizeof b - o, " ????????");
    }
    fprintf(stderr, "%s\n", b);
}
void stall_chain_hook(unsigned tid, const uint64_t* gpr, uint64_t lr, uint64_t ctr, uint32_t cia)
{
    (void)ctr;
    static const bool test_all = getenv("TOD_STALL_HOOKTEST") != NULL;   /* test only: guided read for EVERY thread (garbage regs = robustness test) */
    const bool in_wait = test_all || (lr >= 0x48DCB0 && lr < 0x48DDB0) || (cia >= 0x48DCB0 && cia < 0x48DDB0);
    if (!in_wait) return;
    const uint32_t toc = (uint32_t)gpr[2], sp = (uint32_t)gpr[1], fl = (uint32_t)gpr[31];
    uint32_t base = 0, gen = 0, put = 0, w = 0, v = 0, h = 0;
    const bool ob = stall_rd32(toc + 0x6B68u, &base);
    fprintf(stderr, "[anim-wait] tid %u parked in func_0048DCB0 wait loop: flag@%08X toc=%08X sp=%08X base=[toc+6B68]=%s%08X\n", tid, fl, toc, sp, ob ? "" : "(unreadable) ", base);
    if (ob && base) {
        const bool og = stall_rd32(base + 0x210u, &gen), op = stall_rd32(base + 0x214u, &put), ow = stall_rd32(base + 0x8220u, &w);
        fprintf(stderr, "[anim-wait]   ring: gen[base+210]=%s%08X put[base+214]=%s%08X W[base+8220]=%s%08X\n", og ? "" : "(?) ", gen, op ? "" : "(?) ", put, ow ? "" : "(?) ", w);
        if (ow && w) {
            if (stall_rd32(w + 4u, &v)) fprintf(stderr, "[anim-wait]   W+4 (published put-index) = %08X\n", v);
            const uint32_t ln = w & ~127u;
            for (int r = 0; r < 4; r++) { char t[24]; snprintf(t, sizeof t, "line W row%d", r); stall_words(t, ln + 32u * r, 8); }
        }
    }
    /* handle passed to func_0048DCB0 by func_004C0EA8: frame of 48DA58 is sp (0x90 bytes), the caller's frame follows */
    const bool oh = stall_rd32(sp + 0x90u + 0x1C0u, &h);
    fprintf(stderr, "[anim-wait]   handle [sp+0x90+0x1C0]=%s%08X -> gen=%u idx=%u; expected slot flag = %08X (waiting on %08X)%s\n", oh ? "" : "(?) ", h, h >> 10, h & 0x3FFu,
            base ? base + 0x230u + ((h & 0x3FFu) << 5) : 0u, fl, (base && base + 0x230u + ((h & 0x3FFu) << 5) == fl) ? " MATCH" : " (no match: handle slot differs)");
    if (fl >= 0x10020u) {
        if (stall_rd32(fl, &v)) fprintf(stderr, "[anim-wait]   flag word = %08X (bit0 %s)\n", v, (v & 1u) ? "SET" : "clear");
        stall_words("descriptor (flag-0x10, 8 words)", fl - 0x10u, 8);
        for (int k = 1; k <= 4; k++) { char t[40]; snprintf(t, sizeof t, "descriptor -%d", k); stall_words(t, fl - 0x10u - 32u * k, 8); }
    }
}
DWORD WINAPI stall_probe_ms(LPVOID)
{
    g_ppu_chain_hook = stall_chain_hook;
    const char* e = getenv("TOD_STALL_MS");
    const long lim = e ? atol(e) : 0;
    if (lim <= 0) return 0;
    const char* mx = getenv("TOD_STALL_MAX");
    const int maxd = mx ? atoi(mx) : 16;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    auto now_ms = [&]() { LARGE_INTEGER c; QueryPerformanceCounter(&c); return (double)c.QuadPart * 1000.0 / (double)fq.QuadPart; };
    long last = g_frames_presented; double last_t = now_ms(); unsigned steady = 0; int dumps = 0, reported = 0;
    fprintf(stderr, "[stall] probe on: TOD_STALL_MS=%ld, at most %d dumps\n", lim, maxd);
    const bool lite = getenv("TOD_STALL_LITE") && getenv("TOD_STALL_LITE")[0] == '1';   /* 3 snapshots of the hot threads only (+0, +20, +50 ms) */
    if (lite) stall_lite_refresh();
    for (;;) {
        Sleep(2);
        if (lite && !reported && GetTickCount64() - s_lt_tick > 5000) stall_lite_refresh();   /* thread list kept fresh while nothing is stalled */
        const long f = g_frames_presented; const double t = now_ms();
        if (f != last) {
            const double gap = t - last_t;
            if (reported) { fprintf(stderr, "[stall] ended: %.1f ms without a presented frame (dump #%d)\n", gap, dumps); V2EV("stall_end", "\"ms\":%.1f", gap); reported = 0; steady = 0; }
            else if (gap > 2.0 * lim) steady = 0;
            else steady += (unsigned)(f - last);
            last = f; last_t = t;
            continue;
        }
        if (reported || dumps >= maxd || steady < 20u || t - last_t < (double)lim) continue;
        reported = 1; dumps++;
        fprintf(stderr, "[stall] #%d no presented frame for %.1f ms (limit %ld; presented=%ld flips=%u, %u steady frames before)\n",
                dumps, t - last_t, lim, f, cellGcm_flip_request_count(), steady);
        const double t0 = now_ms();
        double lite_cost = 0.0;
        if (lite) { memset(s_lite_ph, 0, sizeof s_lite_ph); s_lite_susp_max = 0.0; stall_lite_snapshot(0, 0.0); }
        else stall_dump_host_threads();
        lite_cost = now_ms() - t0;
        beacon_report();
        for (unsigned g = 0; g < 64u; g++)
            if (g_hle_inflight[g]) fprintf(stderr, "[STALL] guest-tid %-3u inside HLE %s\n", g, g_hle_inflight[g]);
        ppu_report_guest_chains(6);
        anim_hle_dump_stall();
        spurs_policy_dump_stall();
        if (lite) {
            static const double at[2] = { 20.0, 50.0 };
            for (int k = 0; k < 2; k++) {
                while (now_ms() - t0 < at[k]) Sleep(1);
                const double ts = now_ms();
                stall_lite_snapshot(k + 1, ts - t0);
                lite_cost += now_ms() - ts;
            }
            fprintf(stderr, "[stall] lite: host snapshots cost %.1f ms in total: suspend %.1f ms (slowest thread %.1f), walk %.1f, print %.1f; thread list %d threads, last refresh %.1f ms (off the dump); the rest of the dump time is the waits between snapshots\n",
                    lite_cost, s_lite_ph[0], s_lite_susp_max, s_lite_ph[1], s_lite_ph[3], s_nlt, s_lt_names_ms);
        }
        fprintf(stderr, "[stall] dump took %.1f ms\n", now_ms() - t0);
        fflush(stderr);
    }
    return 0;
}
}  // namespace
#endif

/* The window was closed: end the process (the guest threads have no exit path). */
extern "C" void cellSaveData_flush_async(void);   /* hitch116: PS3_SAVEDATA_ASYNC: a deferred autosave must reach the disk before TerminateProcess */
[[noreturn]] static void window_closed_exit(void)
{
    cellSaveData_flush_async();
    fprintf(stderr, "[rsx] window closed -- exiting\n");
    fflush(stdout);
    fflush(stderr);
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), 0);
#else
    _exit(0);
#endif
}

/* Frame pacing state (frame_clock). QfB: the game paces itself; no TOD_FPS / guest timer patches yet. */
static int g_target_fps = 0;           /* 0 = the game's own pacing */
static volatile long long s_vblank_period = 0;   /* QPC ticks per host vblank (frame_clock) */
static long long s_qpf = 0;

#ifdef _WIN32
/* TOD_PCORES (default 1; 0 = off): on a hybrid CPU (Intel P + E cores) the process runs on the fastest core class only.
 * Issue #10 (TodeX, 07/11): the frequent/indefinite freezes went away completely with `start "" /affinity FFFF tod.exe`
 * (P-cores only); on E-cores the game's spin/handshake timing between PPU, SPU and RSX threads breaks down. A CPU with one
 * core class (every AMD Ryzen, older Intel) is left alone. SetProcessAffinityMask also constrains threads already running. */
static void pcores_setup(void)
{
    const char* e = getenv("TOD_PCORES");
    if (e && e[0] == '0') return;
    ULONG len = 0;
    GetSystemCpuSetInformation(NULL, 0, &len, GetCurrentProcess(), 0);
    if (!len) return;
    std::vector<unsigned char> buf(len);
    if (!GetSystemCpuSetInformation((PSYSTEM_CPU_SET_INFORMATION)buf.data(), len, &len, GetCurrentProcess(), 0)) return;
    int lo = 255, hi = -1, n_all = 0, n_hi = 0;
    for (ULONG off = 0; off < len;) {
        const SYSTEM_CPU_SET_INFORMATION* s = (const SYSTEM_CPU_SET_INFORMATION*)(buf.data() + off);
        if (s->Type == CpuSetInformation) {
            const int c = s->CpuSet.EfficiencyClass;
            if (c < lo) lo = c;
            if (c > hi) hi = c;
        }
        off += s->Size;
    }
    if (hi < 0 || hi == lo) { fprintf(stderr, "[pcores] one core class: affinity left alone\n"); return; }
    DWORD_PTR mask = 0;
    for (ULONG off = 0; off < len;) {
        const SYSTEM_CPU_SET_INFORMATION* s = (const SYSTEM_CPU_SET_INFORMATION*)(buf.data() + off);
        if (s->Type == CpuSetInformation) {
            n_all++;
            if (s->CpuSet.EfficiencyClass == hi && s->CpuSet.Group == 0 && s->CpuSet.LogicalProcessorIndex < sizeof(DWORD_PTR) * 8) {
                mask |= (DWORD_PTR)1 << s->CpuSet.LogicalProcessorIndex; n_hi++;
            }
        }
        off += s->Size;
    }
    DWORD_PTR pm = 0, sm = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &pm, &sm)) mask &= pm;
    if (n_hi < 4 || !mask) { fprintf(stderr, "[pcores] hybrid CPU but only %d fast logical CPUs: affinity left alone\n", n_hi); return; }
    if (SetProcessAffinityMask(GetCurrentProcess(), mask))
        fprintf(stderr, "[pcores] hybrid CPU: running on the %d fast logical CPUs of %d (mask %llX); TOD_PCORES=0 turns this off\n", n_hi, n_all, (unsigned long long)mask);
    else
        fprintf(stderr, "[pcores] SetProcessAffinityMask failed (%lu)\n", GetLastError());
}
#endif

static void set_default_env(const char* name, const char* value)
{
    const char* cur = getenv(name);
    if (cur && *cur) return;
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 0);
#endif
}

/* Frame clock: vblank/flip ticks on QueryPerformanceCounter, sleeping on a
 * high-resolution waitable timer + the FIFO kick event. Vblank rate 60 Hz, or
 * TOD_FPS when above 60; TOD_VBLANK_HZ=<hz> overrides. */
static double vblank_hz(void)
{
    double hz = 60.0;
    if (g_target_fps > 60) hz = (double)g_target_fps;
    if (const char* e = getenv("TOD_VBLANK_HZ")) { double v = atof(e); if (v >= 10.0 && v <= 1000.0) hz = v; }
    return hz;
}

extern "C" void ps3_sampler_tag_thread(void);   /* ppu_loader.cpp */
extern "C" void ps3_ccx_role(int); extern "C" void ps3_cpu_note(void);
extern "C" unsigned long long ps3_qpc_us(void);
extern "C" { volatile long long g_pipe_idle_us; }   /* TOD_PIPE_DIAG: walker thread idle time */
extern "C" volatile int g_tl_on; extern "C" void tl_rsx(int, int, unsigned long long, unsigned long long); extern "C" void tl_name(const char*, int);
#define TL_RSX(w, ph) do { if (g_tl_on) tl_rsx((w), (ph), 0, 0); } while (0)   /* TOD_TIMELINE */
static DWORD WINAPI frame_clock(LPVOID)
{
    ps3_ccx_role(2);
    ps3_beacon_thread(BEACON_WALKER);
    tl_name("RSX walker", 1);
    SetThreadDescription(GetCurrentThread(), L"rsx walker (frame clock)");   /* uni127: log v2 showed it unnamed (tid@tod.exe+0xC1D0), 43% of a core */
    /* PS3_SAMPLE_RSX=1 (with PS3_SAMPLE_SPU=1): profile this thread -- the FIFO
     * walker and draw translation -- instead of the SPURS workers. */
    if (getenv("PS3_SAMPLE_RSX")) ps3_sampler_tag_thread();
    const char* title = getenv("PS3_TITLE");
    if (!title || !*title) title = "ps3recomp";

    BEACON_PUSH("backend_init");
    int rsx_ok = (rsx_backend_init(WINDOW_WIDTH, WINDOW_HEIGHT, title) == 0);
    BEACON_POP();
    fprintf(stderr, "[rsx] %s backend init %s\n", RSX_BACKEND_NAME, rsx_ok ? "OK -- window open" : "FAILED");

    LARGE_INTEGER qf, q;
    QueryPerformanceFrequency(&qf);
    const long long freq = qf.QuadPart;
    const double hz = vblank_hz();
    s_qpf = freq; s_vblank_period = (long long)((double)freq / hz);
    fprintf(stderr, "[fps] vblank %.2f Hz\n", hz);

    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,
                                          TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(NULL, FALSE, NULL);
    HANDLE waits[2] = { s_kick_event, timer };

    unsigned  last_flip = 0;
    QueryPerformanceCounter(&q);
    long long next_tick = q.QuadPart;

    for (;;) {
        /* sleep until the next vblank, a kick, or at most 4 ms (the FIFO poll) */
        ps3_cpu_note();
        BEACON_PUSH("wait_vblank");
        QueryPerformanceCounter(&q);
        long long wait100ns = (next_tick - q.QuadPart) * 10000000ll / freq;
        if (wait100ns > 40000) wait100ns = 40000;
        if (wait100ns > 0 && timer) {
            LARGE_INTEGER due; due.QuadPart = -wait100ns;
            SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE);
            { const LONGLONG w0 = ps3_qpc_us(); TL_RSX(2, 'B'); WaitForMultipleObjects(2, waits, FALSE, 10); TL_RSX(2, 'E'); g_pipe_idle_us += (LONGLONG)ps3_qpc_us() - w0; }
        } else if (wait100ns > 0) {
            WaitForSingleObject(s_kick_event, 4);
        }
        BEACON_POP();
        BEACON_PUSH("tick");
        QueryPerformanceCounter(&q);
        const long long now = q.QuadPart;

        int fired = 0;
        while (now - next_tick >= 0 && fired < 240) {
            cellGcmTickVBlank();
            cellGcmTickFlip();
            if (rsx_ok && cellGcm_take_flip_pending()) {
                TL_RSX(1, 'B'); present_guest_frame(); TL_RSX(1, 'E');
                last_flip = cellGcm_flip_request_count();
            }
            if (rsx_ok) { TL_RSX(0, 'B'); cellGcm_rsx_process_fifo(); TL_RSX(0, 'E'); }
            next_tick += s_vblank_period;
            fired++;
        }
        if (fired >= 240) next_tick = now;   /* fell too far behind -- resync */
        BEACON_POP();

        if (rsx_ok) {
            if (cellGcm_take_flip_pending()) {
                TL_RSX(1, 'B'); present_guest_frame(); TL_RSX(1, 'E');
                last_flip = cellGcm_flip_request_count();
            }
            TL_RSX(0, 'B'); cellGcm_rsx_process_fifo(); TL_RSX(0, 'E');

            BEACON_PUSH("backend_pump");
            const int pump_rc = rsx_backend_pump();
            BEACON_POP();
            if (pump_rc != 0) window_closed_exit();
            unsigned fc = cellGcm_flip_request_count();
            if (fc != last_flip) {
                TL_RSX(1, 'B'); present_guest_frame(); TL_RSX(1, 'E');
                last_flip = fc;
            } else if (fc == 0) {
                BEACON_PUSH("backend_present0");
                rsx_backend_present();   /* before the first flip: keep the window alive */
                BEACON_POP();
            }
        }
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * VFS root. Release layout: game/disc holds PS3_GAME/ (PS3_VFS_ROOT overrides).
 * -----------------------------------------------------------------------*/
/* ---------------------------------------------------------------------------
 * Guest VM (same as dod3: reserve 4 GB, commit 64 KB pages on first access;
 * vm_watch for the draw engine's texture write-watch)
 * -----------------------------------------------------------------------*/
#ifdef _WIN32
static LONG WINAPI vm_commit_veh(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        ULONG_PTR fault = ep->ExceptionRecord->ExceptionInformation[1];
        uintptr_t base  = (uintptr_t)vm_base;
        if (vm_watch_fault(fault, ep->ExceptionRecord->ExceptionInformation[0] == 1))
            return EXCEPTION_CONTINUE_EXECUTION;
        if (vm_base && fault >= base && fault < base + VM_SIZE) {
            void* page = (void*)(fault & ~(uintptr_t)0xFFFF);
            MEMORY_BASIC_INFORMATION mi;
            if (!VirtualQuery((void*)fault, &mi, sizeof mi)) return EXCEPTION_CONTINUE_SEARCH;
            if (mi.State == MEM_RESERVE)
                return vm_commit_reserved(page, 0x10000) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
            if (mi.State == MEM_COMMIT) {
                if (mi.Protect & PAGE_READWRITE) return EXCEPTION_CONTINUE_EXECUTION;
                DWORD old;
                if (VirtualProtect((void*)(fault & ~(uintptr_t)0xFFF), 0x1000, PAGE_READWRITE, &old))
                    return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

#ifdef __ANDROID__
/* Android: the space is mapped read-write up front (lazily backed by the kernel), so the only faults that are
 * ours are the texture write-watch's (vm_watch.c, mprotect): win32_compat's vectored-handler shim delivers them. */
static LONG WINAPI vm_watch_veh(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        vm_watch_fault((uintptr_t)ep->ExceptionRecord->ExceptionInformation[1], ep->ExceptionRecord->ExceptionInformation[0] == 1))
        return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

static bool alloc_guest_vm(void)
{
#ifdef _WIN32
    AddVectoredExceptionHandler(1, vm_commit_veh);
    /* PS3_VM_BASE=<hex>: reserve the guest space at that fixed host address.
     * PS3_VM_ALIGN=<bytes>: otherwise align the (random) base to that. Default: OS choice. */
    {
        const char* eb = getenv("PS3_VM_BASE"); const char* ea = getenv("PS3_VM_ALIGN");
        if (eb && *eb) vm_base = (uint8_t*)VirtualAlloc((LPVOID)(uintptr_t)strtoull(eb, NULL, 16), VM_SIZE, MEM_RESERVE, PAGE_READWRITE);
        if (!vm_base && ea && *ea) {
            const uintptr_t al = (uintptr_t)strtoull(ea, NULL, 0);
            for (int t = 0; t < 64 && al >= 0x10000 && !vm_base; t++) {
                void* p = VirtualAlloc(NULL, VM_SIZE + al, MEM_RESERVE, PAGE_READWRITE);
                if (!p) break;
                uintptr_t a = ((uintptr_t)p + al - 1) & ~(al - 1);
                VirtualFree(p, 0, MEM_RELEASE);
                vm_base = (uint8_t*)VirtualAlloc((LPVOID)a, VM_SIZE, MEM_RESERVE, PAGE_READWRITE);
            }
        }
        if (eb || ea) fprintf(stderr, "[vm] guest base %p (PS3_VM_BASE=%s PS3_VM_ALIGN=%s)\n", (void*)vm_base, eb ? eb : "-", ea ? ea : "-");
    }
    if (!vm_base) vm_base = (uint8_t*)VirtualAlloc(NULL, VM_SIZE, MEM_RESERVE, PAGE_READWRITE);
    ppu_vm_size = 0;            /* the whole space is backed; no OOB guard needed */
    if (vm_base) vm_watch_init(vm_base, VM_SIZE);
#elif defined(__ANDROID__)
    /* The whole guest space (and the 64K guard after it), 4 GB-aligned as A Crack in Time's Android build maps
     * it: an 8 GB window reserved inaccessible, then only the aligned part opened -- a writable 8 GB request is
     * refused by heuristic overcommit on phones with less RAM than that. Only touched pages cost memory. */
    {
        const uint64_t span = 0x200000000ull;           /* 4 GB of alignment slack + VM_SIZE fits in 8 GB */
        void* p = mmap(nullptr, (size_t)span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) { fprintf(stderr, "[vm] cannot reserve the guest space (8 GB of addresses)\n"); return false; }
        const uintptr_t lo = (uintptr_t)p, a = (lo + 0xFFFFFFFFull) & ~(uintptr_t)0xFFFFFFFFull;
        const uintptr_t used_end = a + (uintptr_t)((VM_SIZE + 0xFFFFull) & ~0xFFFFull), end = lo + (uintptr_t)span;
        if (a > lo) munmap(p, a - lo);
        if (end > used_end) munmap((void*)used_end, end - used_end);
        if (mprotect((void*)a, (size_t)(used_end - a), PROT_READ | PROT_WRITE) != 0) {
            fprintf(stderr, "[vm] cannot open the guest space (errno %d)\n", errno);
            return false;
        }
        vm_base = (uint8_t*)a;
    }
    ppu_vm_size = 0;            /* the whole space is backed; no OOB guard needed */
    AddVectoredExceptionHandler(1, vm_watch_veh);
    vm_watch_init(vm_base, VM_SIZE);
    fprintf(stderr, "[vm] guest space at %p\n", (void*)vm_base);
#else
    vm_base = (uint8_t*)calloc(1, 0xE0000000u);
    ppu_vm_size = 0xE0000000u;
#endif
    return vm_base != nullptr;
}

static void harness_guest_caller(uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                 uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    ppu_guest_call(opd, a0, a1, a2, a3, a4, a5, a6, a7);
}

#if defined(TOD_X86_V3) && defined(_WIN32)
/* The lifted code is built for x86-64-v3 (CMakeLists.txt, TOD_X86_LEVEL): say
 * so at start rather than crash on an illegal instruction. CPUID directly, as
 * dod3-recomp does: __builtin_cpu_supports needs compiler-rt's __cpu_model,
 * which clang-cl does not link. */
__attribute__((target("xsave"))) static bool x86_v3_cpu(void)
{
    int r1[4], r7[4];
    __cpuidex(r1, 1, 0);
    __cpuidex(r7, 7, 0);
    const bool os_avx = (r1[2] & (1 << 27)) && ((_xgetbv(0) & 6) == 6);
    return os_avx && (r1[2] & (1 << 12)) /* FMA */ && (r1[2] & (1 << 22)) /* MOVBE */ &&
           (r7[1] & (1 << 5)) /* AVX2 */ && (r7[1] & (1 << 3)) && (r7[1] & (1 << 8)) /* BMI1, BMI2 */;
}
#endif

#ifdef _WIN32
/* Windows 11: timeBeginPeriod is ignored for a process whose window is occluded / invisible / on a switched-off
 * monitor (and under EcoQoS), so every Sleep(1) / timed wait inside the process rounds up to the 15.6 ms clock
 * tick. Opt out: ProcessPowerThrottling with ControlMask = IGNORE_TIMER_RESOLUTION | EXECUTION_SPEED and
 * StateMask = 0 ("do not throttle"), then ask for 1 ms. TOD_TIMER_FIX=0 skips the opt-out (A/B).
 * TOD_TIMER_PROBE=1 prints, every 5 s, how long Sleep(1), a 1 ms event wait, a 1 ms SleepConditionVariableSRW and
 * a 1 ms high-resolution waitable timer really take in this process (histogram: <1.5, <3, <8, <20, >=20 ms). */
struct TodPowerThrottle { ULONG Version, ControlMask, StateMask; };
static DWORD WINAPI tod_timer_probe(LPVOID)
{
    static const double edge[4] = { 1.5, 3.0, 8.0, 20.0 };
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE hr = CreateWaitableTimerExW(NULL, NULL, 0x00000002, TIMER_ALL_ACCESS);
    SRWLOCK lk = SRWLOCK_INIT; CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    typedef LONG (NTAPI *QTR)(PULONG, PULONG, PULONG);
    QTR qtr = (QTR)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryTimerResolution");
    for (;;) {
        unsigned h[4][5] = {{0}}; double sum[4] = {0}; int n = 0;
        ULONGLONG t0 = GetTickCount64();
        while (GetTickCount64() - t0 < 5000) {
            for (int k = 0; k < 4; k++) {
                LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
                if (k == 0) Sleep(1);
                else if (k == 1) WaitForSingleObject(ev, 1);
                else if (k == 2) { AcquireSRWLockExclusive(&lk); SleepConditionVariableSRW(&cv, &lk, 1, 0); ReleaseSRWLockExclusive(&lk); }
                else { LARGE_INTEGER due; due.QuadPart = -10000; SetWaitableTimer(hr, &due, 0, NULL, NULL, FALSE); WaitForSingleObject(hr, INFINITE); }
                QueryPerformanceCounter(&b);
                double ms = (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart;
                int bin = 0; while (bin < 4 && ms >= edge[bin]) bin++;
                h[k][bin]++; sum[k] += ms;
            }
            n++; Sleep(20);
        }
        ULONG mx = 0, mn = 0, cur = 0; if (qtr) qtr(&mx, &mn, &cur);
        fprintf(stderr, "[timer-probe] res cur=%.2f ms (min %.2f); n=%d  Sleep(1): avg %.2f ms [%u/%u/%u/%u/%u]  Wait1ms: avg %.2f [%u/%u/%u/%u/%u]  CondVar1ms: avg %.2f [%u/%u/%u/%u/%u]  HRtimer1ms: avg %.2f [%u/%u/%u/%u/%u]\n",
                cur / 10000.0, mn / 10000.0, n,
                sum[0] / n, h[0][0], h[0][1], h[0][2], h[0][3], h[0][4], sum[1] / n, h[1][0], h[1][1], h[1][2], h[1][3], h[1][4],
                sum[2] / n, h[2][0], h[2][1], h[2][2], h[2][3], h[2][4], sum[3] / n, h[3][0], h[3][1], h[3][2], h[3][3], h[3][4]);
    }
    return 0;
}
static void tod_timer_fix(void)
{
    const char* e = getenv("TOD_TIMER_FIX");
    const int fix = !(e && e[0] == '0');
    if (fix) {
        typedef BOOL (WINAPI *SPI)(HANDLE, int, LPVOID, DWORD);
        SPI f = (SPI)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation");
        TodPowerThrottle st = { 1u, 0x1u | 0x4u, 0u };
        BOOL ok = f ? f(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &st, sizeof st) : FALSE;
        fprintf(stderr, "[timer-fix] ProcessPowerThrottling opt-out (execution speed + timer resolution): %s\n", ok ? "ok" : "not available");
    }
    timeBeginPeriod(1);                 /* 1 ms timer resolution */
    const char* p = getenv("TOD_TIMER_PROBE");
    if (p && p[0] == '1') CreateThread(NULL, 0, tod_timer_probe, NULL, 0, NULL);
}
#endif

/* 1.01: a start that fails must say why. Double-clicking tod.exe gives it a console that closes with the
 * process, so the message also goes into a message box -- only when stdout is that console (Play.bat and the
 * test scripts redirect it to a file and show or read the text themselves). TOD_ERROR_DIALOG=0: never. */
static void startup_fail(const char* msg)
{
    fprintf(stderr, "ERROR: %s\n", msg);
#ifdef _WIN32
    const char* e = getenv("TOD_ERROR_DIALOG");
    if (e && e[0] == '0') return;
    if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_CHAR) return;
    MessageBoxA(NULL, msg, "Ratchet & Clank: Quest for Booty (RACiT)", MB_OK | MB_ICONERROR);
#elif defined(__ANDROID__)
    tod_android_error(msg);   /* a dialog over the game's window (src/android/tod_android.cpp) */
#endif
}

/* The game files that tod.exe needs, seen from `dir` (the disc root PS3_VFS_ROOT, absolute or relative to `dir`,
 * and elf\EBOOT.ELF). */
static bool tod_files_in(const std::filesystem::path& dir, std::string* missing)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const char* r = getenv("PS3_VFS_ROOT");
    fs::path root = (r && *r) ? fs::path(r) : fs::path(TOD_DEFAULT_VFS_ROOT);
    if (root.is_relative()) root = dir / root;
    if (!fs::exists(root / "PS3_GAME/PARAM.SFO", ec) && !fs::exists(root / "PARAM.SFO", ec)) {   /* disc / Store folder */
        if (missing) *missing = (root / "PS3_GAME").make_preferred().string();
        return false;
    }
    if (!fs::exists(dir / TOD_DEFAULT_ELF, ec)) {
        if (missing) *missing = (dir / TOD_DEFAULT_ELF).make_preferred().string();
        return false;
    }
    return true;
}

#ifdef _WIN32
/* ---------------------------------------------------------------------------
 * crash116: crash reporter (ON by default; it only writes a file when the process is dying).
 * Writes log\tod_crash.txt (next to log\tod.log; the working folder is the game's) with the code, the thread, the
 * address as module+offset and 32 frames as module+offset. Nothing here changes the normal run:
 *  - exceptions that the runtime handles itself (guest-pointer / commit VEHs, __try/__except) are NOT reported:
 *    access violations etc. are reported only from SetUnhandledExceptionFilter (they reach it only when nobody handled
 *    them); the vectored handler (last in the chain) looks only at 0xC0000409 and 0xC0000374, which nobody resumes;
 *  - SPU_NOUNWIND / longjmp paths do not raise exceptions, so they never reach these handlers.
 * Limit: a raw __fastfail (int 29h) is not seen by any handler; abort() and invalid-parameter calls are, because
 * _set_abort_behavior clears _CALL_REPORTFAULT (so they no longer end in __fastfail: the exit code is 3).
 * TOD_MINIDUMP=1 also writes log\tod_crash.dmp (small: stacks only). TOD_CRASH_TEST=abort|av|terminate|invalid|fastfail|stackoverflow
 * provokes a crash ~TOD_CRASH_TEST_MS (default 6000) ms after the start, to check the report.
 * -------------------------------------------------------------------------*/
static volatile LONG s_crash_count = 0;
static volatile LONG s_crash_in_terminate = 0;
static int s_crash_minidump = 0;

static const char* crash_module_of(const void* addr, char* out, size_t cap, uintptr_t* off)
{
    HMODULE m = NULL;
    out[0] = 0; *off = (uintptr_t)addr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)addr, &m) && m) {
        char path[MAX_PATH] = {0};
        GetModuleFileNameA(m, path, MAX_PATH);
        const char* b = strrchr(path, '\\');
        strncpy(out, b ? b + 1 : path, cap - 1); out[cap - 1] = 0;
        *off = (uintptr_t)addr - (uintptr_t)m;
    } else strncpy(out, "?", cap);
    return out;
}

static void crash_put(HANDLE f, const char* fmt, ...)
{
    char buf[512];
    va_list ap; va_start(ap, fmt);
    int n = _vsnprintf(buf, sizeof buf - 1, fmt, ap);
    va_end(ap);
    if (n < 0) n = (int)sizeof buf - 1;
    buf[n] = 0;
    DWORD w; WriteFile(f, buf, (DWORD)n, &w, NULL);
}

static void crash_put_addr(HANDLE f, const char* label, const void* addr)
{
    char mod[64]; uintptr_t off;
    crash_module_of(addr, mod, sizeof mod, &off);
    crash_put(f, "%s%s+0x%llx\r\n", label, mod, (unsigned long long)off);
}

static void crash_thread_name(DWORD tid, char* out, size_t cap)
{
    out[0] = 0;
    HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid);
    if (h) {
        PWSTR d = NULL;
        if (SUCCEEDED(GetThreadDescription(h, &d)) && d) {
            WideCharToMultiByte(CP_UTF8, 0, d, -1, out, (int)cap - 1, NULL, NULL);
            out[cap - 1] = 0;
            LocalFree(d);
        }
        CloseHandle(h);
    }
    if (!out[0]) strncpy(out, "(no name)", cap);
}

static void crash_write_minidump(EXCEPTION_POINTERS* ep, DWORD tid)
{
    if (!s_crash_minidump) return;
    CreateDirectoryA("log", NULL);
    HANDLE f = CreateFileA("log\\qfb_crash.dmp", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    MINIDUMP_EXCEPTION_INFORMATION mei; mei.ThreadId = tid; mei.ExceptionPointers = ep; mei.ClientPointers = FALSE;
    MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f,
                      (MINIDUMP_TYPE)(MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules),
                      ep ? &mei : NULL, NULL, NULL);
    CloseHandle(f);
}

/* kind = what caught it; ep = exception info (NULL for abort/terminate/invalid parameter); tid = the crashing thread */
static void crash_report(const char* kind, EXCEPTION_POINTERS* ep, DWORD tid, const char* extra)
{
    if (InterlockedIncrement(&s_crash_count) > 6) return;   /* cap (a crash loop must not fill the disk) */
    CreateDirectoryA("log", NULL);
    HANDLE f = CreateFileA("log\\qfb_crash.txt", FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st; GetLocalTime(&st);
    char tn[128]; crash_thread_name(tid, tn, sizeof tn);
    crash_put(f, "=== qfb crash report %s (%04d-%02d-%02d %02d:%02d:%02d) ===\r\n", QFB_VERSION,
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    crash_put(f, "kind: %s\r\n", kind);
    if (extra && extra[0]) crash_put(f, "info: %s\r\n", extra);
    crash_put(f, "thread: %lu \"%s\"\r\n", (unsigned long)tid, tn);
    if (ep && ep->ExceptionRecord) {
        const EXCEPTION_RECORD* er = ep->ExceptionRecord;
        crash_put(f, "code: 0x%08lX  flags: 0x%lX\r\n", (unsigned long)er->ExceptionCode, (unsigned long)er->ExceptionFlags);
        crash_put_addr(f, "address: ", er->ExceptionAddress);
        if ((er->ExceptionCode == 0xC0000005 || er->ExceptionCode == 0xC0000006) && er->NumberParameters >= 2)
            crash_put(f, "access: %s of 0x%llx\r\n", er->ExceptionInformation[0] == 0 ? "read" : er->ExceptionInformation[0] == 1 ? "write" : "execute",
                      (unsigned long long)er->ExceptionInformation[1]);
        if (ep->ContextRecord) {
            const CONTEXT* c = ep->ContextRecord;
            crash_put(f, "rip=%llx rsp=%llx rbp=%llx\r\nrax=%llx rcx=%llx rdx=%llx rbx=%llx\r\n",
                      (unsigned long long)c->Rip, (unsigned long long)c->Rsp, (unsigned long long)c->Rbp,
                      (unsigned long long)c->Rax, (unsigned long long)c->Rcx, (unsigned long long)c->Rdx, (unsigned long long)c->Rbx);
            /* unwind from the context of the fault */
            crash_put(f, "stack (unwound from the fault context):\r\n");
            CONTEXT cc = *c;
            __try {
                for (int i = 0; i < 32; i++) {
                    DWORD64 rip = cc.Rip;
                    if (!rip) break;
                    crash_put_addr(f, "  ", (const void*)rip);
                    DWORD64 base = 0;
                    PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(rip, &base, NULL);
                    if (!fe) { cc.Rip = *(DWORD64*)cc.Rsp; cc.Rsp += 8; }
                    else {
                        PVOID hd = NULL; DWORD64 ef = 0;
                        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, rip, fe, &cc, &hd, &ef, NULL);
                    }
                }
            } __except (1) { crash_put(f, "  (unwind failed)\r\n"); }
        }
    } else {
        crash_put(f, "code: (no exception record)\r\n");
        void* fr[32]; USHORT n = CaptureStackBackTrace(1, 32, fr, NULL);
        crash_put(f, "stack (%u frames):\r\n", (unsigned)n);
        for (USHORT i = 0; i < n; i++) crash_put_addr(f, "  ", fr[i]);
    }
    crash_put(f, "\r\n");
    FlushFileBuffers(f);
    CloseHandle(f);
    crash_write_minidump(ep, tid);
    fflush(stdout); fflush(stderr);
    fprintf(stderr, "[crash] %s: see log\\qfb_crash.txt\n", kind);
    fflush(stderr);
}

struct CrashJob { EXCEPTION_POINTERS* ep; DWORD tid; const char* kind; };
static DWORD WINAPI crash_job_thread(LPVOID p)
{
    CrashJob* j = (CrashJob*)p;
    crash_report(j->kind, j->ep, j->tid, NULL);
    return 0;
}

static LONG WINAPI crash_unhandled_filter(EXCEPTION_POINTERS* ep)
{
    const DWORD tid = GetCurrentThreadId();
    if (ep && ep->ExceptionRecord && ep->ExceptionRecord->ExceptionCode == 0xC00000FD) {
        /* stack overflow: no room to format on this stack, report from a helper thread */
        CrashJob j = { ep, tid, "unhandled exception (stack overflow)" };
        HANDLE h = CreateThread(NULL, 256 * 1024, crash_job_thread, &j, 0, NULL);
        if (h) { WaitForSingleObject(h, 10000); CloseHandle(h); }
    } else {
        crash_report("unhandled exception", ep, tid, NULL);
    }
    return EXCEPTION_CONTINUE_SEARCH;   /* the normal Windows handling (error report / exit code) follows */
}

static LONG CALLBACK crash_veh(EXCEPTION_POINTERS* ep)
{
    if (ep && ep->ExceptionRecord) {
        const DWORD c = ep->ExceptionRecord->ExceptionCode;
        if (c == 0xC0000409 || c == 0xC0000374)
            crash_report("exception 0xC0000409/0xC0000374 (vectored)", ep, GetCurrentThreadId(), NULL);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void crash_sigabrt(int)
{
    if (!s_crash_in_terminate) crash_report("abort() / SIGABRT", NULL, GetCurrentThreadId(), NULL);
}

static void crash_terminate_handler()
{
    InterlockedExchange(&s_crash_in_terminate, 1);
    crash_report("std::terminate (uncaught C++ exception or noexcept violation)", NULL, GetCurrentThreadId(), NULL);
    abort();
}

static void crash_invalid_param(const wchar_t* expr, const wchar_t* func, const wchar_t* file, unsigned line, uintptr_t)
{
    char info[400];
    _snprintf(info, sizeof info - 1, "%ls in %ls (%ls:%u)", expr ? expr : L"?", func ? func : L"?", file ? file : L"?", line);
    info[sizeof info - 1] = 0;
    InterlockedExchange(&s_crash_in_terminate, 1);
    crash_report("CRT invalid parameter", NULL, GetCurrentThreadId(), info);
    abort();   /* same outcome as the CRT's default (a fatal exit) */
}

static void tod_crash_install(void)
{
    SetUnhandledExceptionFilter(crash_unhandled_filter);
    AddVectoredExceptionHandler(0, crash_veh);   /* 0 = last: the runtime's own handlers (first=1) run before it */
    signal(SIGABRT, crash_sigabrt);
    _set_abort_behavior(0, _CALL_REPORTFAULT);
    std::set_terminate(crash_terminate_handler);
    _set_invalid_parameter_handler(crash_invalid_param);
}

static int crash_so_rec(int n)
{
    volatile char b[4096];
    b[0] = (char)n;
    return crash_so_rec(n + 1) + b[0];
}

static DWORD WINAPI crash_test_thread(LPVOID p)
{
    const char* what = (const char*)p;
    const char* ms = getenv("TOD_CRASH_TEST_MS");
    SetThreadDescription(GetCurrentThread(), L"crash test");
    Sleep(ms ? (DWORD)atol(ms) : 6000);
    fprintf(stderr, "[crash-test] provoking '%s'\n", what);
    if (!strcmp(what, "abort")) abort();
    else if (!strcmp(what, "av")) { *(volatile int*)(uintptr_t)0x10 = 1; }
    else if (!strcmp(what, "terminate")) std::terminate();
    else if (!strcmp(what, "invalid")) { char b[2]; strcpy_s(b, 0, "x"); }
    else if (!strcmp(what, "fastfail")) __fastfail(7);
    else if (!strcmp(what, "stackoverflow")) crash_so_rec(0);
    return 0;
}

static void tod_crash_config(void)
{
    const char* d = getenv("TOD_MINIDUMP");
    s_crash_minidump = (d && d[0] == '1');
    const char* t = getenv("TOD_CRASH_TEST");
    if (t && t[0]) CreateThread(NULL, 0, crash_test_thread, (LPVOID)t, 0, NULL);
}
#endif

#if defined(TOD_PGO_GEN) && defined(_WIN32)
/* RACiT 12/12: PGO training build (CMake TOD_PGO_GEN). The run scripts end tod.exe with a kill, so the profile runtime's
 * exit handler never runs: write the counters every TOD_PGO_DUMP_S seconds (default 10) to LLVM_PROFILE_FILE. */
extern "C" int __llvm_profile_write_file(void);
static DWORD WINAPI tod_pgo_dump_thread(LPVOID)
{
    const char* e = getenv("TOD_PGO_DUMP_S");
    int s = e ? atoi(e) : 10; if (s < 1) s = 1;
    for (;;) { Sleep((DWORD)s * 1000u); const int rc = __llvm_profile_write_file(); fprintf(stderr, "[pgo] profile written (rc %d)\n", rc); }
    return 0;
}
#endif
#ifndef QFB_STORE_TITLE
extern "C" void cellGame_write_gamedata_sfo(const char* path, const char* title_id, const char* title,
                                            const char* version, uint32_t parental_level);   /* cellGame.c */
/* The European disc's first boot copies the disc's USRDIR (71 files, 4.1 GB, byte for byte) to
 * /dev_hdd0/game/BCES00301/USRDIR, then creates game_data_installed.txt there, and from then on reads its files from
 * the hard drive (the check: cellFsStat of that file in func_0036E748; the copy: func_0036DEA0). RACiT skips the copy:
 * on a fresh install it makes the game-data directory as the copy leaves it (PARAM.SFO as the game writes it, USRDIR,
 * the empty marker; the XMB icons nothing reads are left out), and the runtime reads each file the hard drive does
 * not have from the disc (PS3_HDD_GAME_DISC_FALLBACK, ps3recomp sys_fs.c). A full copy made by an earlier version stays
 * in use; an unfinished one (files but no marker) is left to the game, which copies again. QFB_INSTALL=1: the game's
 * own copy, as before. */
static void qfb_disc_install_skip(void)
{
    const char* e = getenv("QFB_INSTALL");
    if (e && *e == '1') { fprintf(stderr, "[install] QFB_INSTALL=1: the game copies the disc to the hard drive itself\n"); return; }
    const char* hdd = getenv("PS3_HDD0_ROOT");
    if (!hdd || !*hdd) return;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = fs::path(hdd) / "game" / QFB_TITLE_ID, usr = dir / "USRDIR";
    const fs::path marker = usr / "game_data_installed.txt", sfo = dir / "PARAM.SFO";
    if (!getenv("PS3_HDD_GAME_DISC_FALLBACK")) _putenv_s("PS3_HDD_GAME_DISC_FALLBACK", QFB_TITLE_ID);
    if (fs::exists(marker, ec)) {
        if (fs::exists(usr / "packed" / "game" / "game.psarc", ec))   /* the copy made by test builds 1-4 */
            fprintf(stderr, "[install] the disc's copy in %s is used (deleting that USRDIR folder gives 4.1 GB back)\n",
                    usr.string().c_str());
        else
            fprintf(stderr, "[install] no copy of the disc in %s: the game reads its files from the disc\n", usr.string().c_str());
        return;
    }
    if (fs::is_directory(usr, ec) && !fs::is_empty(usr, ec)) {
        fprintf(stderr, "[install] an unfinished copy in %s: the game copies the disc again\n", usr.string().c_str());
        return;
    }
    fs::create_directories(usr, ec);
    if (!fs::exists(sfo, ec))
        cellGame_write_gamedata_sfo(sfo.string().c_str(), QFB_TITLE_ID, "Ratchet & Clank\xE2\x84\xA2: Quest for Booty", "01.00", 0);
    if (FILE* f = fopen(marker.string().c_str(), "wb")) fclose(f);
    if (!fs::exists(sfo, ec) || !fs::exists(marker, ec)) {
        fs::remove(marker, ec);
        fprintf(stderr, "[install] could not set up %s: the game copies the disc itself\n", dir.string().c_str());
        return;
    }
    fprintf(stderr, "[install] no first-boot copy of the disc (4.1 GB): the game reads its files from the disc (%s made)\n",
            dir.string().c_str());
}
#endif

#ifdef __ANDROID__
/* Android: libqfb.so's SDL_main (src/android/tod_android.cpp) sets the folders and the environment up, then calls
 * this on a thread with a big stack, argv = { "qfb", <EBOOT.elf> }. */
extern "C" int tod_main(int argc, char** argv)
#else
int main(int argc, char** argv)
#endif
{
#if defined(TOD_PGO_GEN) && defined(_WIN32)
    { HANDLE h = CreateThread(NULL, 0, tod_pgo_dump_thread, NULL, 0, NULL); if (h) CloseHandle(h); }
#endif
#ifdef _WIN32
    tod_crash_install();   /* before any thread is created */
    SetThreadDescription(GetCurrentThread(), L"ppu main");   /* the guest's main PPU thread runs here */
#endif
#if defined(TOD_X86_V3) && defined(_WIN32)
    if (!x86_v3_cpu()) {
        startup_fail("This build needs a CPU with AVX2, FMA and BMI2 (Intel 4th generation / AMD Ryzen or newer).");
        return 1;
    }
#endif
    /* qfb.ini first (QFB_INI, else qfb.ini next to the exe): it sets the environment everything below reads
     * (a variable already set in the environment wins over the file). */
    if (!getenv("TOD_INI")) { if (const char* qi = getenv("QFB_INI")) _putenv_s("TOD_INI", qi); else _putenv_s("TOD_INI", "qfb.ini"); }
    tod_settings_load(argc >= 1 ? argv[0] : NULL);
    spu_promote_settings();   /* SPU_PROMOTE_CHECK from qfb.ini; the promotion state into the log (spu_drain.c) */
#ifdef _WIN32
    /* RACiT's Settings menu (src/ui/qfb_ui.cpp): its options (saved to qfb.ini unless RACACIT_SETTINGS_FILE says
     * otherwise) set the engine's RSX_* environment before anything reads it, and its overlay hooks go in. */
    qfb_ui_env_init(tod_settings_path());
    qfb_discord_hook_install();   /* Discord: the level comes from the level archive the game opens */
    tod_discord_start();          /* Discord Rich Presence: own background thread (RACACIT_DISCORD=0 off, live) */
#endif
#ifdef __ANDROID__
    /* Android: the launcher's QfB page writes the RSX_* keys into qfb.ini itself; no Settings menu, no Discord.
     * Which core each thread runs on: src/android/tod_cpus.cpp (the job waits it watches are QfB's, qfb_release.h). */
    tod_cpus_start();
#endif
#ifdef _WIN32
    if (const char* e = getenv("RACACIT_PRELOAD"); !e || *e != '0')
        if (HANDLE h = CreateThread(NULL, 0, preload_thread, NULL, 0, NULL)) CloseHandle(h);
    pcores_setup();       /* TOD_PCORES: hybrid Intel CPUs run on the P-cores only */
    tod_crash_config();   /* TOD_MINIDUMP / TOD_CRASH_TEST */
#endif
    /* ToD's native animation command (runtime/spu/anim_hle.c) hooks ToD's lifted job jobmod_00b730f78d78, which QfB
     * does not have, so it never runs here; its watchdog thread would still scan ToD's PPU range 0x48DCB0..0x48DDB0
     * every 100 ms. Off unless asked for (SPU_HLE_WID0=1). */
    if (!getenv("SPU_HLE_WID0")) _putenv_s("SPU_HLE_WID0", "0");
    /* 44 of QfB's 45 Bink files are clips that loop in the pause menu (Mission tab, Inventory items, weapons, Moves
     * List); only s11_works_rt is a movie. START there closes the menu, and the game closes its clip itself; the movie
     * skip (sys_fs.c) fired on them anyway and its search for the clip's BINK struct cost one 100-230 ms frame each
     * time START closed the pause menu. They are left to the game; TOD_FMV_SKIP_EXCLUDE=- skips them again. */
    if (!getenv("TOD_FMV_SKIP_EXCLUDE")) _putenv_s("TOD_FMV_SKIP_EXCLUDE", "gadg_,inv_,miss_,move_,weap_");
    /* The pipeline map (ps3recomp rsx_pipemap.inc): QfB's RSX programs are in the EBOOT's data segment
     * (0x7F0000..0x9A6D80 file-backed, both releases), not where ToD's are; the map shipped with this exe is per
     * release, since the two EBOOTs place them a few bytes apart: <exe dir>\shaders\pipemap_<title id>.bin. */
    if (!getenv("RSX_PIPEMAP_WINDOW")) _putenv_s("RSX_PIPEMAP_WINDOW", "7F0000-9A6D80");
    /* Every new pipeline is also noted in <cache>\pipemap_rec.bin (numbers only, not loaded at start: pipes.bin already
     * warms this player's next start): a tester's file merged into the shipped map (tools/shaders/qfb_pipemap.py,
     * merge_cache.py) covers more of the game. TOD_SHADER_MAP=0 turns it off. */
    if (!getenv("TOD_SHADER_MAP")) _putenv_s("TOD_SHADER_MAP", "1");
    if (!getenv("RSX_PIPEMAP_RECORD_NAME")) _putenv_s("RSX_PIPEMAP_RECORD_NAME", "pipemap_rec.bin");
#ifdef _WIN32
    if (!getenv("TOD_SHADER_PIPEMAP")) {
        char exe[MAX_PATH]; const DWORD n = GetModuleFileNameA(NULL, exe, sizeof exe);
        if (n && n < sizeof exe) {
            if (char* sl = strrchr(exe, '\\')) *sl = 0;
            std::string pm = std::string(exe) + "\\shaders\\pipemap_" QFB_TITLE_ID ".bin";
            _putenv_s("TOD_SHADER_PIPEMAP", pm.c_str());
        }
    }
#endif
    anim_cap_init();      /* inert for QfB (no lifted SPU function carries the anim hook) */

    if (argc >= 2 && argv[1][0] == '-' && argv[1][1] == '-') {
        startup_fail("Quest for Booty is set up and started in the RACiT launcher.");
        return 2;
    }
    if (argc < 2) {
        std::string missing;
        if (!tod_files_in(".", &missing)) {
            const std::string msg = "Start Quest for Booty from the RACiT launcher, or pass the EBOOT.elf: qfb.exe <EBOOT.elf>.\n\n(Not found here: " + missing + ".)";
            startup_fail(msg.c_str());
            return 1;
        }
    }
    const char* elf = argc >= 2 ? argv[1] : TOD_DEFAULT_ELF;
#ifdef _WIN32
    tod_timer_fix();                    /* opt out of Windows 11 timer-resolution throttling + 1 ms timer resolution */
    setvbuf(stdout, NULL, _IONBF, 0);   /* unbuffered: do not lose prints on a kill */
#endif
    printf("=== Quest for Booty (RACiT) %s (%s) ===\n", QFB_VERSION, QFB_RELEASE_NAME);
#ifdef QFB_STORE_TITLE
    /* A PlayStation Store release (src/qfb_release.h): the game reads its files from /dev_hdd0/game/<title>/ once told
     * it was not booted from a disc; the runtime serves that from the package laid out as <disc root>/PS3_GAME. */
    if (!getenv("PS3_DISCGAME_BOOT")) _putenv_s("PS3_DISCGAME_BOOT", "0");
    if (!getenv("PS3_HDD_GAME_FROM_DISC")) _putenv_s("PS3_HDD_GAME_FROM_DISC", QFB_TITLE_ID);
#else
    qfb_disc_install_skip();   /* the European disc: no 4.1 GB first-boot copy */
#endif

    /* The runtime's GCM window (labels, reports, put/get/ref control block, IO offset tables): moved out of the
     * game's IO area, as in ToD (QfB's ioAddr still to be read from its _cellGcmInitBody call). */
    ppu_hle_inject_base = 0x8F000000u;
    if (const char* w = getenv("TOD_GCM_WINDOW")) ppu_hle_inject_base = (uint32_t)strtoul(w, NULL, 16);
    s_kick_event = CreateEventA(NULL, FALSE, FALSE, NULL);   /* auto-reset */
    g_gcm_fifo_kick_hook = fifo_kick;
    g_lv2_usleep_hook = guest_usleep_hook;
    CreateThread(NULL, 0, stall_monitor, NULL, 0, NULL);
#ifdef _WIN32
    if (const char* sm = getenv("TOD_STALL_MS")) { if (atol(sm) > 0) CreateThread(NULL, 0, stall_probe_ms, NULL, 0, NULL); }
    rsx_host_window_escape_closes(0);   /* Esc alone must not quit (Steam Input sends Esc for a pad's menu button) */
#endif
    set_default_env("PS3_TITLE", TOD_DEFAULT_TITLE);
    set_default_env("PS3_VFS_ROOT", TOD_DEFAULT_VFS_ROOT);
    /* SPURS readyCount as a level (real kernel semantics, cellSpurs.c), as in ToD: same WWS job manager. */
    set_default_env("SPURS_READY_LEVEL", "1");
    /* ToD's renderer defaults (generic RSX levers of its 1.2/1.3 releases; no game addresses in them).
     * QFB_PERF_DEFAULTS=0 turns the whole set off. ToD's SPU hand-written paths (TOD_FFA8_HAND, TOD_D647_HAND)
     * and the collision ring (SPU_COLL_RING) are NOT set: they are tied to ToD's own SPU programs. */
    { const char* e = getenv("QFB_PERF_DEFAULTS");
      if (!(e && e[0] == '0')) {
          static const char* const kPerf[][2] = {
              {"RSX_LANES", "3"}, {"RSX_REL_DEFER", "1"}, {"RSX_JOIN_LITE", "1"}, {"RSX_LANES_LABELQ", "1"}, {"RSX_LANES_ZOWN", "1"},
              {"RSX_LANES_ZLEAN", "1"}, {"RSX_LANES_ZOWN_LRU", "1"}, {"RSX_VPC_BLOCK", "1"}, {"RSX_WALK_PARSE2", "1"}, {"RSX_WALK_SNAP2", "1"},
              {"RSX_SURF_POOL", "1"}, {"RSX_SURF_POOL2", "1"}, {"RSX_PACE_VBLANK", "1"}, {"RSX_VRAM_GOV", "1"}, {"RSX_ZPRE_RECENT", "120"},
              {"RSX_FBDEPTH_LRU", "1"}, {"RSX_MS_FEWDRAW", "1"}, {"RSX_MS_TWIN_POOL", "1"}, {"RSX_MS_TWIN_PARK", "1"}, {"RSX_MS_TWIN_FIT", "1"},
              {"RSX_MS_TWIN_PARK_AGE", "216000"}, {"RSX_MS_TWIN_PARK_PRESS", "200"}, {"RSX_LANES_ZPRE_SAMP", "2"}, {"RSX_LANES_ARENA_MB", "4"},
              {"RSX_LANES_VCPRO", "1"}, {"RSX_RT_HEAP", "1"}, {"RSX_RT_HEAP_SPARE", "1"}, {"RSX_RT_HEAP_NOJOIN", "1"}, {"RSX_MS_NO_SHADOW", "28"},
              {"RSX_DISP_DIRECT", "1"}, {"RSX_LANES_K", "32"}, {"SPURS_PM_STARVE_MS", "40"},
              {"RSX_ZSNAP_KEEP", "1"}, {"RSX_GOV_MINKB", "4096"}, {"RSX_LANES_ZDEM_ASK", "1"}, {"RSX_LANES_ZPRESS_PCT", "97"},
              {"RSX_SURFVIEW_LAZYZOWN", "1"}, {"RSX_ZSNAP_ALT", "1"}, {"RSX_SURFVIEW_LAZYCOLOR", "1"},
          };
          for (const auto& kv : kPerf) set_default_env(kv[0], kv[1]);
      } }
    { const char* e = getenv("PPU_AUDIO_BOOST");
      if (!(e && e[0] == '0')) set_default_env("PPU_QOS_INTERACTIVE", "syn_tick_timer_thread,snd_stream_service_thread"); }
    mkdir("cache", 0755);

    if (!alloc_guest_vm()) {
#ifdef __ANDROID__
        startup_fail("Could not reserve the game's memory (the guest address space). Close other apps and try again.");
#else
        startup_fail("Could not reserve the game's memory (the guest address space).");
#endif
        return 1;
    }

    uint32_t entry = ppu_load_elf(elf);
    if (!entry) {
#ifdef __ANDROID__
        const std::string msg = std::string("Could not load ") + elf + ". In the RACiT launcher, open Quest for "
                                "Booty and set it up again (Set up > your game folder).";
#else
        const std::string msg = std::string("Could not load ") + elf + ".";
#endif
        startup_fail(msg.c_str());
        return 1;
    }
    {   /* One exe per release (src/qfb_release.h): the EBOOT must be the one this exe was recompiled from. */
        static const struct { uint32_t ea, word; } kCheck[] = QFB_CHECK_WORDS;
        for (const auto& c : kCheck) {
            const uint32_t got = vm_read32(c.ea);
            if (got != c.word) {
                fprintf(stderr, "[release] EBOOT word at 0x%08X is 0x%08X, this exe (%s) expects 0x%08X\n",
                        c.ea, got, QFB_RELEASE_NAME, c.word);
                const std::string msg = std::string("This EBOOT.elf is not the release this program was made for (")
                    + QFB_RELEASE_NAME + "). Start the game from the launcher, which picks the program for your dump.";
                startup_fail(msg.c_str());
                return 1;
            }
        }
        printf("[release] %s: EBOOT matches\n", QFB_RELEASE_NAME);
    }

    ppu_vfs_root = getenv("PS3_VFS_ROOT");
    printf("[boot] VFS root: %s\n", ppu_vfs_root);
    {   /* the title id from the dump's PARAM.SFO */
        std::string sfo = std::string(ppu_vfs_root) + "/PS3_GAME/PARAM.SFO";
        { std::error_code ec; if (!std::filesystem::exists(sfo, ec)) sfo = std::string(ppu_vfs_root) + "/PARAM.SFO"; }  /* a Store folder */
        cellGame_init_from_paramsfo(sfo.c_str());
    }

    ppu_recomp_register();   /* lifted function table -> address map */
    ps3_load_prx_modules();  /* the port's own HLE (src/stubs/missing_hle.cpp) */
    ppu_hle_init();          /* firmware import NID -> HLE handlers */
    ppu_sysprx_register();   /* boot-critical CRT */
    ppu_fs_register();       /* cellFs over the game directory */
    lv2_init_syscalls();     /* the lv2 syscall table */

    { extern void ps3_sampler_start(void); ps3_sampler_start(); }   /* PS3_SAMPLE=<ms> guest sampling profiler (no-op unless set) */
#ifdef __ANDROID__
    tod_overlay_init();      /* 2026-12-30: never called here before, so LOAD took the newest save without a list */
#endif
    tod_input_init();        /* keyboard + TOD_INPUT_SCRIPT into port 0 (src/input/host_input.cpp) */
    tod_prompts_init();      /* 2026-12-20: button prompts in the pad's glyphs, R1/R2 swapped with DualSense Plus "Fire on R2" */
    g_ps3_guest_caller = harness_guest_caller;
    CreateThread(NULL, 4u * 1024 * 1024, frame_clock, NULL, 0, NULL);

    printf("\n[boot] dispatching entry OPD 0x%08X (stack top 0x%08X)\n\n", entry, STACK_TOP);

    ps3_ccx_role(1);
    int rc = ppu_run(entry, STACK_TOP);
    printf("\n[boot] ppu_run returned %d (entry function unwound)\n", rc);
    return g_sys_process_exit_called ? (int)g_sys_process_exit_code : 0;
}
