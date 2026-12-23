/*
 * Android only: the dual-screen companion's link to Tools of Destruction -- the natives of the RACiT app's
 * NativeBridge.java (com.racacit.recomp), in libtod.so. The companion (Companion.java) runs in the game's process and
 * shows this game the pages A Crack in Time has: the weapons (tap one to equip it), the map, Actions, Status, Clock.
 * What it needs from here:
 *   - presses: a button pressed for a number of guest flips (press) or held while a finger is down (hold), merged into
 *     port 0 beside the controller by the port's host input (src/input/host_input.cpp, tod_companion_buttons), never
 *     while one of the port's Android dialogs is open
 *   - the snapshot (stats): flips, frames presented, the clock and the flags, the level, the weapons the player owns
 *     (in the quick-select slots), the equipped one, and where Ratchet stands and which way he faces
 *   - equip: a weapon tapped on the second screen, equipped on the guest thread at its next pad poll
 *     (tod_companion_guest -> tod_cheat_equip_slot, the core of Lua hero_equip); dropped after a second
 *   - the screen's refresh rate (setRefreshRate), the shader prepare's progress (none)
 *
 * Guest state (all found and used on Windows first; see src/input/tod_dualsense.cpp, tod_cheat.cpp, discord_level.cpp):
 *   level      "<folder>/level_cached" at 0x101E7E50 (the loader's path buffer, rewritten at each level load)
 *   player     [0x89F1B8] = the player data: slot table (weapon id n at n*20: +8 float ammo, +0x10 u8 1 = owned,
 *              +0x11 level), the equipped slot u32 at +0x42C
 *   mode       u32 [0x10731D00]: 0 gameplay, 2 the pause menu or the game's own weapon ring
 *   cinematic  u32 [0x101B88F4] = 1 while an in-engine scene plays
 *   Ratchet    the live entity (384-byte rows of the table [[0x898F3C]], count at +0x10) whose object [ent+0x40] has the
 *              vtable 0x0084A3F8; its handle at +0x64, its world matrix at +0 (row 0 at +0, y up), position at +0x30
 * Every read goes through the kernel (process_vm_readv): a stale pointer between levels gives EFAULT, never a signal.
 * The reads run on the caller's thread (the companion's), at most every 40 ms; nothing here runs on a game thread
 * except tod_companion_guest, which only takes a pending equip.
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

extern "C" uint8_t* vm_base;
extern "C" uint32_t cellGcm_flip_request_count(void);   /* cellGcmSys.c */
extern "C" unsigned ppu_boot_frames_presented(void);    /* main.cpp */
extern "C" int tod_overlay_open(void);                   /* tod_android_ui.cpp: one of the port's dialogs is up */
extern "C" int tod_cheat_equip_slot(int slot);           /* tod_cheat.cpp: guest thread, 1 = taken */

namespace {
enum { NB_OK = 0, NB_NOT_READY = -1, NB_BUSY = -2, NB_CONTEXT = -3, NB_INVALID = -4, NB_STALLED = -5 };
enum { PHASE_IDLE = 0, PHASE_PRESS = 1 };
enum { STATUS_IDLE = 0, STATUS_ACTIVE = 1, STATUS_COMPLETE = 2, STATUS_CANCELLED = 3 };
const unsigned kStart = 0x0008;          /* CELL_PAD_CTRL_START */
const unsigned kMaxFrames = 30;          /* a press never lasts more than half a second of game */
const int QS = 24;                       /* NativeBridge.QUICK_SLOT_COUNT */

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
bool plausible(uint32_t p) { return p >= 0x10000u && p < 0xF0000000u; }
bool object_ptr(uint32_t p) { return p >= 0x10000000u && p < 0x40000000u && !(p & 3); }

const uint32_t kLevelPath = 0x101E7E50u, kPlayerData = 0x0089F1B8u, kMode = 0x10731D00u, kCinematic = 0x101B88E0u + 0x74u;
const uint32_t kEntTable = 0x00898F3Cu, kRatchetVtable = 0x0084A3F8u;

/* Level ids for the companion (Companion.java TOD_LEVELS keeps the same order): 1 + the index here. */
const char* const kFolders[] = { "metropolis", "cobalia", "fastoon", "fastoon_return", "cragmite ruins", "apogee space station",
    "imperial fight fest", "iris", "kerchu city", "meridian city", "pirate base", "rykan v", "sargasso", "slags_fleet",
    "stratus city", "zordoom prison", "space combat i", "space combat ii", "space combat iii" };
const int kNumFolders = (int)(sizeof kFolders / sizeof kFolders[0]);

/* 1.. a level, 0 none loaded or the loading level between planets, -1 not readable or not known. */
int read_level()
{
    char buf[48];
    if (!guest_read(kLevelPath, buf, 47)) return -1;
    buf[47] = 0;
    if (!buf[0]) return 0;
    static const char kSuffix[] = "/level_cached";
    if (!strcmp(buf, "level_transitions/level_cached")) return 0;
    for (int i = 0; i < kNumFolders; i++) {
        const size_t n = strlen(kFolders[i]);
        if (!strncmp(buf, kFolders[i], n) && !strcmp(buf + n, kSuffix)) return i + 1;
    }
    return -1;
}

/* The weapons the second screen offers, in this order: the weapons and devices (the Lua WPN_* enum 1..22), then the
 * Geo-Laser and the Gelanator. 24, as many as the page's three rings hold. */
const int kOffer[QS] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 26, 27 };

/* Ratchet's entity: the last one found is checked first; a new search runs in slices (a bounded amount of work per
 * call), and rests 2 s after a full pass that found none. */
struct HeroSearch {
    uint32_t index = 0xFFFFFFFFu;   /* the entity found, or none */
    uint32_t next = 0;              /* the search's next entity */
    uint64_t pause_until = 0;
} s_search;

bool ratchet_row(const uint8_t* row, uint32_t i)
{
    const uint32_t h = be32(row + 0x64), obj = be32(row + 0x40);
    uint32_t vt;
    return h && (h & 0xFFFF) == i && object_ptr(obj) && word(obj, &vt) && vt == kRatchetVtable;
}

bool find_ratchet(uint64_t now, uint8_t row[0x68])
{
    uint32_t T, base, count;
    if (!word(kEntTable, &T) || !plausible(T) || !word(T, &base) || !plausible(base) || !word(T + 0x10, &count) ||
        count > 0x4000)
        return false;
    if (s_search.index <= count && guest_read(base + s_search.index * 384u, row, 0x68) && ratchet_row(row, s_search.index))
        return true;
    s_search.index = 0xFFFFFFFFu;
    if (now < s_search.pause_until) return false;
    /* a slice: 16 reads of 32 rows */
    static uint8_t block[32 * 384];
    for (int reads = 0; reads < 16; reads++) {
        if (s_search.next > count) { s_search.next = 0; s_search.pause_until = now + 2000000; return false; }
        const uint32_t first = s_search.next, left = count + 1 - first, n = left < 32 ? left : 32;
        s_search.next += n;
        if (!guest_read(base + first * 384u, block, n * 384u)) continue;
        for (uint32_t k = 0; k < n; k++) {
            if (!ratchet_row(block + k * 384u, first + k)) continue;
            s_search.index = first + k; s_search.next = 0;
            memcpy(row, block + k * 384u, 0x68);
            return true;
        }
    }
    return false;
}

/* One sample of the game, kept for 40 ms. */
struct State {
    uint64_t at = 0;
    int level = -1, weapon = -1;
    bool hero = false, paused = false, movie = false;
    int slots[QS];
    uint32_t pos[5] = {};           /* float bits: x, y (up), z, then row 0's x and z (Companion.java learns the facing) */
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
        s.paused = word(kMode, &mode) && mode != 0;
        s.movie = word(kCinematic, &cine) && cine == 1;
        uint8_t row[0x68];
        if (s.level > 0 && find_ratchet(now, row)) {
            s.hero = true;
            s.pos[0] = be32(row + 0x30); s.pos[1] = be32(row + 0x34); s.pos[2] = be32(row + 0x38);
            s.pos[3] = be32(row + 0x00); s.pos[4] = be32(row + 0x08);
        }
        uint32_t pd;
        static uint8_t table[31 * 20];
        if (s.hero && word(kPlayerData, &pd) && plausible(pd) && guest_read(pd, table, sizeof table)) {
            int n = 0;
            for (int k = 0; k < QS; k++) {
                const int id = kOffer[k], owned = table[id * 20 + 0x10];
                if (owned >= 1 && owned < 0x80) s.slots[n++] = id;
            }
            uint32_t cur;
            if (word(pd + 0x42C, &cur) && cur < 31) s.weapon = (int)cur;
        }
    }
    { static int said_level = -2; static bool said_hero;   /* each change, for the play tests' logs */
      if (s.level != said_level || s.hero != said_hero) {
          said_level = s.level; said_hero = s.hero;
          fprintf(stderr, "[companion] level %d (%s), Ratchet %s\n", s.level,
                  s.level > 0 ? kFolders[s.level - 1] : s.level == 0 ? "none" : "unknown", s.hero ? "found" : "not found");
      } }
    { static int said[QS]; static bool init;
      if (!init || memcmp(said, s.slots, sizeof said)) {
          init = true; memcpy(said, s.slots, sizeof said);
          char line[QS * 4 + 32]; int n = snprintf(line, sizeof line, "[companion] weapons:");
          for (int i = 0; i < QS && s.slots[i] >= 0; i++) n += snprintf(line + n, sizeof line - (size_t)n, " %d", s.slots[i]);
          fprintf(stderr, "%s\n", line);
      } }
    s_state = s;
    pthread_mutex_unlock(&s_state_mu);
    return s;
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
    if (!word(kMode, &mode) || mode != 0 || !word(kCinematic, &cine) || cine == 1) {
        fprintf(stderr, "[companion] equip %d dropped: the game is not in play\n", weapon);
        return;
    }
    if (!tod_cheat_equip_slot(weapon)) fprintf(stderr, "[companion] equip %d not taken\n", weapon);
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
    if (weapon < 0 || weapon >= 31) return NB_INVALID;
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
