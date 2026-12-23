/*
 * QUEST FOR BOOTY (rac-qfb-android): the dual-screen companion's link -- the natives of the RACiT app's NativeBridge.java
 * (com.racacit.recomp), in libqfb.so. Tools of Destruction Android's (0.3.35) with Quest for Booty's own guest state
 * (2026-12-20). The companion (Companion.java) runs in the game's process and shows the pages A Crack in Time has: the
 * weapons (tap one to equip it), the map, Actions, Status, Clock. What it needs from here:
 *   - presses: a button pressed for a number of guest flips (press) or held while a finger is down (hold), merged into
 *     port 0 beside the controller by the port's host input (src/input/host_input.cpp, tod_companion_buttons), never
 *     while one of the port's Android dialogs is open
 *   - the snapshot (stats): flips, frames presented, the clock and the flags, the level, the weapons the player owns
 *     (in the quick-select slots), the equipped one, and where Ratchet stands and which way he faces
 *   - equip: a weapon tapped on the second screen, equipped on the guest thread at its next pad poll
 *     (tod_companion_guest -> the core of Lua hero_equip); dropped after a second
 *   - the screen's refresh rate (setRefreshRate), the shader prepare's progress (none)
 *
 * Guest state (Quest for Booty USA NPUA80145; the slots are qfb_release.h's, found for the Windows port):
 *   level      the level archive the game opens: "/.../packed/levels/<folder>/level_cached.psarc" through the runtime's
 *              file-open hook (g_ps3_fs_open_hook; on Windows src/discord/discord_level.cpp has it, not built here)
 *   Ratchet    player 0's handle from the player records [QFB_PLAYER_RECS_SLOT] (+8: the index at +0x4C, the handle
 *              word at +0x20 + 8*index, masked and shifted by [QFB_HANDLE_MASK_SLOT] / [QFB_HANDLE_SHIFT_SLOT]), its
 *              entity in the table [QFB_ENT_TAB_SLOT] (0x180-byte rows, count at +0x10, handle at +0x64, object at
 *              +0x40): world matrix at +0 (row 0 at +0, y up), position at +0x30 (src/input/qfb_dualsense.cpp)
 *   weapons    the object's inventory [obj+0x1AC4]: 20 bytes a weapon (the WPN_* order), ammo float at +8, +0x10 u8
 *              1 = owned (ToD's slot table); the equipped one: the weapon handle [obj+0x1F3C] in the table
 *              [QFB_WEAP_ENT_TAB_SLOT], its object's [[wobj+0x30]] = the WPN_* id
 *   mode       the game clock G = [QFB_CLOCK_SLOT], u32 [G]: 0 gameplay, else the pause menu or the game's ring
 *   cinematic  the cutscene record T = [QFB_CINE_T_SLOT], T+QFB_CINE_FLAG_OFF = 1 while one plays
 *   equip      Lua hero_equip = func_001ED6A0 (the name 0x7B2570 at 0x848DC8 -> OPD 0x817740); its core is reached
 *              through the TOC stub func_00720B98 (r2 0x84DA18 -> 0x8400F0, func_001C65E8; ToD func_00289108), called
 *              with (handle, WPN_* id) as ToD's tod_cheat_equip_slot does
 * Every read goes through the kernel (process_vm_readv): a stale pointer between levels gives EFAULT, never a signal.
 * The reads run on the caller's thread (the companion's), at most every 40 ms; nothing here runs on a game thread
 * except tod_companion_guest, which only takes a pending equip, and the file-open hook, which compares a path.
 */
#ifdef __ANDROID__
#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/uio.h>
#include <unistd.h>

#include "ppu_recomp.h"                                   /* ppu_context, vm_write64, func_00720B98 */
#include "qfb_release.h"                                  /* QfB: the clock, cutscene, player and entity slots */
extern "C" uint32_t cellGcm_flip_request_count(void);   /* cellGcmSys.c */
extern "C" unsigned ppu_boot_frames_presented(void);    /* main.cpp */
extern "C" int tod_overlay_open(void);                   /* tod_android_ui.cpp: one of the port's dialogs is up */
extern "C" PPU_THREAD_LOCAL ppu_context* g_active_ctx;
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
extern "C" void (*g_ps3_fs_open_hook)(const char* guest_path);   /* ps3recomp runtime/ppu/ppu_fs.cpp */

namespace {
enum { NB_OK = 0, NB_NOT_READY = -1, NB_BUSY = -2, NB_CONTEXT = -3, NB_INVALID = -4, NB_STALLED = -5 };
enum { PHASE_IDLE = 0, PHASE_PRESS = 1 };
enum { STATUS_IDLE = 0, STATUS_ACTIVE = 1, STATUS_COMPLETE = 2, STATUS_CANCELLED = 3 };
const unsigned kStart = 0x0008;          /* CELL_PAD_CTRL_START */
const unsigned kMaxFrames = 30;          /* a press never lasts more than half a second of game */
const int QS = 24;                       /* NativeBridge.QUICK_SLOT_COUNT */
const int kWeapons = 15;                 /* QfB's WPN_* ids 0..14 (src/input/qfb_dualsense.cpp kWeapon) */

uint64_t now_us()
{
    timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000u;
}

/* ---- guest memory, through the kernel ---------------------------------------------------------------------- */

bool guest_read(uint32_t address, void* out, size_t n)
{
    if (!vm_base) return false;
    iovec local = { out, n }, remote = { vm_base + address, n };
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)n;
}
uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
bool word(uint32_t address, uint32_t* v)
{
    uint8_t b[4];
    if (!guest_read(address, b, 4)) return false;
    *v = be32(b);
    return true;
}
bool dword(uint32_t address, uint64_t* v)
{
    uint8_t b[8];
    if (!guest_read(address, b, 8)) return false;
    *v = (uint64_t)be32(b) << 32 | be32(b + 4);
    return true;
}
bool plausible(uint32_t p) { return p >= 0x10000u && p < 0xF0000000u; }
bool object_ptr(uint32_t p) { return p >= 0x10000000u && p < 0x40000000u && !(p & 3); }

/* QfB: the game clock G = [QFB_CLOCK_SLOT], its mode word [G] (0 play, 2 pause); the cutscene record T = [QFB_CINE_T_SLOT],
 * T+QFB_CINE_FLAG_OFF = 1 while one plays (src/stubs/qfb_cine_skip.cpp). */
bool read_mode(uint32_t* mode)
{
    uint32_t G;
    return word(QFB_CLOCK_SLOT, &G) && plausible(G) && word(G, mode);
}
bool read_movie(uint32_t* cine)
{
    uint32_t T;
    return word(QFB_CINE_T_SLOT, &T) && plausible(T) && word(T + QFB_CINE_FLAG_OFF, cine);
}

/* ---- the level: the level archive the game opens ------------------------------------------------------------ */

/* Level ids for the companion (Companion.java QFB levels keep the same order): 1 + the index here. */
const char* const kFolders[] = { "prologue", "npc_island", "viper_caverns", "treasure_island" };
const int kNumFolders = (int)(sizeof kFolders / sizeof kFolders[0]);
/* 0 none yet (boot, title), -1 an unknown folder, else 1 + the last real level opened. "level_transitions" (the title's
 * and the between-levels level) changes nothing: Ratchet is not found there, and the map waits for him. */
int s_level = 0;

void on_open(const char* p)
{
    const char* l = p ? strstr(p, "/packed/levels/") : nullptr;
    if (!l) return;
    l += 15;
    const char* slash = strchr(l, '/');
    if (!slash || strcmp(slash, "/level_cached.psarc") != 0) return;
    const size_t n = (size_t)(slash - l);
    if (n == 17 && !strncmp(l, "level_transitions", 17)) return;
    int id = -1;
    for (int i = 0; i < kNumFolders; i++)
        if (strlen(kFolders[i]) == n && !strncmp(l, kFolders[i], n)) { id = i + 1; break; }
    __atomic_store_n(&s_level, id, __ATOMIC_RELAXED);
}
/* Installed when the library loads: before the game opens anything. Nothing else sets the hook on Android. */
__attribute__((constructor)) void install_open_hook() { if (!g_ps3_fs_open_hook) g_ps3_fs_open_hook = on_open; }

int read_level() { return __atomic_load_n(&s_level, __ATOMIC_RELAXED); }

/* ---- Ratchet and his weapons --------------------------------------------------------------------------------- */

/* The object of handle h in the entity table at [slot] (0x180-byte rows), and its row; false without one. */
bool ent_of(uint32_t slot, uint32_t h, uint32_t* ent, uint32_t* obj)
{
    uint32_t T, base, count;
    if (!h || !word(slot, &T) || !plausible(T) || !word(T, &base) || !plausible(base) || !word(T + 0x10, &count)) return false;
    if ((h & 0xFFFFu) > count || count > 0x4000u) return false;
    const uint32_t e = base + (h & 0xFFFFu) * 0x180u;
    uint32_t hh, o;
    if (!word(e + 0x64, &hh) || hh != h || !word(e + 0x40, &o) || !object_ptr(o)) return false;
    *ent = e; *obj = o;
    return true;
}

/* Player 0's entity handle (the player records), 0 without one (menus, loading). */
uint32_t player_handle()
{
    uint32_t recs, idx, mp, sp;
    if (!word(QFB_PLAYER_RECS_SLOT, &recs) || !plausible(recs)) return 0;
    const uint32_t rec = recs + 8;
    if (!word(rec + 0x4C, &idx) || (int32_t)idx < 0 || idx > 16) return 0;
    uint64_t w, mask, shift;
    if (!word(QFB_HANDLE_MASK_SLOT, &mp) || !plausible(mp) || !word(QFB_HANDLE_SHIFT_SLOT, &sp) || !plausible(sp)) return 0;
    if (!dword(rec + 0x20 + idx * 8, &w) || !dword(mp, &mask) || !dword(sp, &shift)) return 0;
    shift &= 127;
    return shift >= 64 ? 0 : (uint32_t)((w & mask) >> shift);
}

/* The weapons the second screen offers, in this order (WPN_*): Alpha Disruptor .. Groovitron, then the Gelanator. Not
 * the wrench (0), the Swingshot (11), the Holo-Pirate Disguise (13) or the Decryptor (14): no ring weapons. */
const int kOffer[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 12 };
const int kNumOffer = (int)(sizeof kOffer / sizeof kOffer[0]);

/* One sample of the game, kept for 40 ms. */
struct State {
    uint64_t at = 0;
    int level = -1, weapon = -1;
    bool hero = false, paused = false, movie = false;
    int slots[QS];
    uint32_t pos[5] = {};           /* float bits: x, y (up), z, then row 0's x and z (Companion.java learns the facing) */
    uint32_t handle = 0;            /* player 0's handle, for the equip */
};
pthread_mutex_t s_state_mu = PTHREAD_MUTEX_INITIALIZER;
State s_state;

State sample()
{
    pthread_mutex_lock(&s_state_mu);
    const uint64_t now = now_us();
    if (s_state.at && now - s_state.at < 40000) { State s = s_state; pthread_mutex_unlock(&s_state_mu); return s; }
    State s;
    s.at = now;
    for (int i = 0; i < QS; i++) s.slots[i] = -1;
    if (ppu_boot_frames_presented() > 0) {
        s.level = read_level();
        uint32_t mode = 0, cine = 0;
        s.paused = read_mode(&mode) && mode != 0;
        s.movie = read_movie(&cine) && cine == 1;
        const uint32_t h = player_handle();
        uint32_t ent = 0, obj = 0;
        uint8_t row[0x40];
        if (s.level > 0 && ent_of(QFB_ENT_TAB_SLOT, h, &ent, &obj) && guest_read(ent, row, sizeof row)) {
            s.hero = true; s.handle = h;
            s.pos[0] = be32(row + 0x30); s.pos[1] = be32(row + 0x34); s.pos[2] = be32(row + 0x38);
            s.pos[3] = be32(row + 0x00); s.pos[4] = be32(row + 0x08);
            uint32_t inv;
            static uint8_t table[kWeapons * 20];
            if (word(obj + 0x1AC4, &inv) && plausible(inv) && guest_read(inv, table, sizeof table)) {
                int n = 0;
                for (int k = 0; k < kNumOffer && n < QS; k++) {
                    const int id = kOffer[k], owned = table[id * 20 + 0x10];
                    if (owned >= 1 && owned < 0x80) s.slots[n++] = id;
                }
            }
            uint32_t wh, went, wobj, p, id;
            if (word(obj + 0x1E80 + 0xBC, &wh) && ent_of(QFB_WEAP_ENT_TAB_SLOT, wh, &went, &wobj) &&
                word(wobj + 0x30, &p) && plausible(p) && word(p, &id) && id < (uint32_t)kWeapons)
                s.weapon = (int)id;
        }
    }
    { static int said_level = -2; static bool said_hero;   /* each change, for the play tests' logs */
      if (s.level != said_level || s.hero != said_hero) {
          said_level = s.level; said_hero = s.hero;
          fprintf(stderr, "[companion] level %d (%s), Ratchet %s\n", s.level,
                  s.level > 0 ? kFolders[s.level - 1] : s.level == 0 ? "none" : "unknown", s.hero ? "found" : "not found");
      } }
    { static int said[QS]; static int said_w = -2; static bool init;
      if (!init || memcmp(said, s.slots, sizeof said) || said_w != s.weapon) {
          init = true; memcpy(said, s.slots, sizeof said); said_w = s.weapon;
          char line[QS * 4 + 48]; int n = snprintf(line, sizeof line, "[companion] weapons:");
          for (int i = 0; i < QS && s.slots[i] >= 0; i++) n += snprintf(line + n, sizeof line - (size_t)n, " %d", s.slots[i]);
          snprintf(line + n, sizeof line - (size_t)n, "; equipped %d", s.weapon);
          fprintf(stderr, "%s\n", line);
      } }
    s_state = s;
    pthread_mutex_unlock(&s_state_mu);
    return s;
}

/* A guest call on the calling guest thread (tod_cheat.cpp gcall): a copy of the thread's context, r1 0x1000 below its
 * stack pointer, r2 = the main TOC, trampolines drained, the thread's own context and trampoline put back. */
uint64_t gcall(void (*fn)(ppu_context*), uint64_t a0, uint64_t a1)
{
    ppu_context* cur = g_active_ctx;
    if (!cur) return 0;
    ppu_context c = *cur;
    const uint32_t sp = ((uint32_t)cur->gpr[1] - 0x1000u) & ~0xFu;
    vm_write64(sp, (uint32_t)cur->gpr[1]);    /* back chain */
    c.gpr[1] = sp; c.gpr[2] = QFB_TOC_MAIN; c.gpr[3] = a0; c.gpr[4] = a1; c.lr = 0; c.cr = 0;
    void (*saved_tf)(void*) = g_trampoline_fn;
    g_trampoline_fn = nullptr;
    g_active_ctx = &c;
    fn(&c);
    while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = nullptr; tf(&c); }
    g_active_ctx = cur;
    g_trampoline_fn = saved_tf;
    return c.gpr[3];
}

/* ---- input ----------------------------------------------------------------------------------------------------- */

/* All sections are bounded state updates: no guest reads or JNI while this is held. */
pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
struct Guard { Guard() { pthread_mutex_lock(&s_mu); } ~Guard() { pthread_mutex_unlock(&s_mu); } };
bool s_active;                 /* the companion is on screen (setActive) */
unsigned s_hold;               /* held while a finger is down (hold) */
unsigned s_press, s_press_end; /* a press: its buttons until flip s_press_end */
unsigned s_phase, s_status, s_generation, s_press_start;

/* A weapon tapped on the second screen, until the guest thread takes it; dropped after a second: a tap must never
 * equip seconds later, mid-scene. */
const uint64_t kEquipLife = 1000000;
int s_equip = -1;
uint64_t s_equip_at;

/* Called with s_mu held: a press whose flips have passed is over. */
void expire(unsigned flip)
{
    if (s_press && (int)(flip - s_press_end) >= 0) { s_press = 0; s_phase = PHASE_IDLE; s_status = STATUS_COMPLETE; }
}
bool guest_ready() { return ppu_boot_frames_presented() > 0; }
}  // namespace

/* The pad buttons the companion holds now (CELL_PAD_CTRL_*), for port 0: src/input/host_input.cpp ORs them in. */
extern "C" unsigned tod_companion_buttons(void)
{
    Guard g;
    if (!s_active) return 0;
    expire(cellGcm_flip_request_count());
    if (tod_overlay_open()) return 0;
    return s_hold | s_press;
}

/* host_input.cpp, on the guest thread that polls the pad: a pending weapon tap is equipped here. The game must still be
 * in play (no pause, ring or scene: checked again, the tap may be up to a second old). */
extern "C" void tod_companion_guest(void)
{
    if (__atomic_load_n(&s_equip, __ATOMIC_RELAXED) < 0) return;
    int weapon;
    {
        Guard g;
        weapon = s_equip; s_equip = -1;
        if (weapon < 0 || now_us() - s_equip_at > kEquipLife) return;
    }
    uint32_t mode = 1, cine = 1;
    if (!read_mode(&mode) || mode != 0 || !read_movie(&cine) || cine == 1) {
        fprintf(stderr, "[companion] equip %d dropped: the game is not in play\n", weapon);
        return;
    }
#if QFB_RELEASE == QFB_RELEASE_NPUA80145
    const uint32_t h = player_handle();
    if (!h) { fprintf(stderr, "[companion] equip %d dropped: no player handle\n", weapon); return; }
    gcall(func_00720B98, h, (uint64_t)(int64_t)weapon);   /* the core of Lua hero_equip (through its TOC stub) */
    pthread_mutex_lock(&s_state_mu); s_state.at = 0; pthread_mutex_unlock(&s_state_mu);   /* the next sample reads anew */
    fprintf(stderr, "[companion] equip %d with the player handle %08X: called\n", weapon, h);
#else
    fprintf(stderr, "[companion] equip %d dropped: this release's hero_equip is not known\n", weapon);
#endif
}

/* The game screen's refresh rate as Android runs it (RecompActivity's display listener). */
extern "C" { volatile float g_tod_display_hz = 0.0f; }

extern "C" {

JNIEXPORT void JNICALL Java_com_racacit_recomp_NativeBridge_setRefreshRate(JNIEnv*, jclass, jfloat hz)
{
    if (hz != g_tod_display_hz) fprintf(stderr, "[cadence] game screen at %.1f Hz\n", (double)hz);
    g_tod_display_hz = hz;
}

/* No shader prepare mode for this game yet (its pipelines are built in the background, pipes.bin). */
JNIEXPORT jintArray JNICALL Java_com_racacit_recomp_NativeBridge_prepareProgress(JNIEnv* env, jclass)
{
    const jint v[5] = { 4, 0, 0, 0, 0 };
    jintArray a = env->NewIntArray(5);
    if (a) env->SetIntArrayRegion(a, 0, 5, v);
    return a;
}

JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_press(JNIEnv*, jclass, jint mask, jint frames)
{
    if (mask <= 0 || mask > 0xFFFF || frames <= 0) return NB_INVALID;
    if (!guest_ready()) return NB_NOT_READY;
    Guard g;
    if (!s_active) return NB_NOT_READY;
    if (tod_overlay_open()) return NB_CONTEXT;
    const unsigned flip = cellGcm_flip_request_count();
    expire(flip);
    if (s_press) return NB_BUSY;
    s_press = (unsigned)mask;
    s_press_start = flip;
    s_press_end = flip + ((unsigned)frames < kMaxFrames ? (unsigned)frames : kMaxFrames);
    s_phase = PHASE_PRESS; s_status = STATUS_ACTIVE; s_generation++;
    return NB_OK;
}

JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_hold(JNIEnv*, jclass, jint mask, jboolean down)
{
    if (mask <= 0 || mask > 0xFFFF) return NB_INVALID;
    if (down && !guest_ready()) return NB_NOT_READY;
    Guard g;
    if (down && !s_active) return NB_NOT_READY;
    if (down && tod_overlay_open()) return NB_CONTEXT;
    if (down) s_hold |= (unsigned)mask; else s_hold &= ~(unsigned)mask;
    return NB_OK;
}

/* The game's own ring is not driven from here: the page equips with a tap (equip). */
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_quickSelect(JNIEnv*, jclass, jint) { return NB_INVALID; }
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_beginQuickSelect(JNIEnv*, jclass) { return NB_INVALID; }
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_updateQuickSelect(JNIEnv*, jclass, jfloat, jfloat) { return NB_INVALID; }
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_endQuickSelect(JNIEnv*, jclass, jboolean) { return NB_INVALID; }
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_pageQuickSelect(JNIEnv*, jclass, jint) { return NB_INVALID; }

/* Equip a weapon the player owns, at the guest thread's next pad poll. Refused in the pause menu, the game's ring, a
 * scene, or with one of the port's dialogs open. */
JNIEXPORT jint JNICALL Java_com_racacit_recomp_NativeBridge_equip(JNIEnv*, jclass, jint weapon)
{
    if (!guest_ready()) return NB_NOT_READY;
    if (weapon < 0 || weapon >= kWeapons) return NB_INVALID;
    const State st = sample();
    Guard g;
    if (!s_active) return NB_NOT_READY;
    if (tod_overlay_open() || !st.hero || st.paused || st.movie) return NB_CONTEXT;
    for (int i = 0; i < QS; i++) if (st.slots[i] == weapon) {
        s_equip_at = now_us();
        __atomic_store_n(&s_equip, (int)weapon, __ATOMIC_RELAXED);
        return NB_OK;
    }
    return NB_INVALID;
}

JNIEXPORT void JNICALL Java_com_racacit_recomp_NativeBridge_cancel(JNIEnv*, jclass)
{
    Guard g;
    if (s_press) { s_press = 0; s_phase = PHASE_IDLE; s_status = STATUS_CANCELLED; }
    s_hold = 0;
    s_equip = -1;
}

JNIEXPORT void JNICALL Java_com_racacit_recomp_NativeBridge_setActive(JNIEnv*, jclass, jboolean active)
{
    Guard g;
    s_active = active != 0;
    if (!s_active) { s_hold = 0; s_press = 0; s_phase = PHASE_IDLE; s_equip = -1; }
}

/* This game's settings are on its own Options page, in the pause menu: START opens it. */
JNIEXPORT void JNICALL Java_com_racacit_recomp_NativeBridge_openMenu(JNIEnv* env, jclass c)
{
    Java_com_racacit_recomp_NativeBridge_press(env, c, (jint)kStart, 6);
}

/* The snapshot (NativeBridge.java): FLIPS, PRESENTED, NOW_US, WEAPON_ID, FLAGS, LEVEL_ID, PHASE, STATUS,
 * GENERATION, SNAPSHOT_AGE_US, TRANSACTION_FRAMES, GUEST_WHEEL_PAGE, GUEST_WHEEL_SLOT, 24 quick-select slots (here the
 * weapons the player owns), HERO (6), MAIN_WAIT (2), AB (6). FLAG_RATCHET_LEVEL = Ratchet in play (found, no pause or
 * ring), FLAG_MOVIE = an in-engine scene. */
JNIEXPORT jlongArray JNICALL Java_com_racacit_recomp_NativeBridge_stats(JNIEnv* env, jclass)
{
    const int HERO = 13 + QS, MAIN_WAIT = HERO + 6, AB = MAIN_WAIT + 2, N = AB + 6;
    jlong v[N];
    for (int i = 0; i < N; i++) v[i] = 0;
    v[11] = -1; v[12] = -1;
    const State st = sample();
    for (int i = 0; i < QS; i++) v[13 + i] = st.slots[i];
    v[HERO] = st.hero ? 1 : 0;
    for (int i = 0; i < 5; i++) v[HERO + 1 + i] = st.pos[i];
    v[3] = st.hero ? st.weapon : -1;
    v[5] = st.level;
    const unsigned flip = cellGcm_flip_request_count();
    const unsigned presented = ppu_boot_frames_presented();
    {
        Guard g;
        expire(flip);
        v[0] = flip; v[1] = presented; v[2] = (jlong)now_us();
        v[4] = (s_active ? 1 : 0) | 2 /* fresh */ | (tod_overlay_open() ? 4 : 0) |
               (st.hero && !st.paused && !st.movie ? 8 : 0) | (st.movie ? 32 : 0) | (presented ? 64 : 0);
        v[6] = s_phase; v[7] = s_status; v[8] = s_generation; v[9] = 0;
        v[10] = s_press ? (jlong)(uint32_t)(flip - s_press_start) : 0;
    }
    jlongArray out = env->NewLongArray(N);
    if (out) env->SetLongArrayRegion(out, 0, N, v);
    return out;
}

}  // extern "C"
#endif
