/*
 * ds_sound.cpp (RACiT 12/11) -- the player's weapon sounds on the DualSense speaker, as in A Crack in Time (owner:
 * "weapon sounds are not being pushed through the dualsense speaker").
 *
 * Quest for Booty: QfB's copy; SCREAM's sound start is func_005DA3F0 there (ToD func_006EC318: 495 words, 99.8% equal
 * by tools/qfb_match.py, the same arguments).
 *
 * The hook: SCREAM's "play a bank sound by index" func_005DA3F0. r3 = the klBS bank (sound count at +0x16, sounds at
 * [+0x1C], 12 bytes each: the layout ps3recomp/libs/audio/ds_player.c reads in A Crack in Time and Into the Nexus),
 * r4 = the sound index, r8 = the start parameters; it returns the SCREAM handle in r3. CMakeLists.txt renames the
 * lifted definition to func_005DA3F0_lifted; this file provides func_005DA3F0.
 *
 * Which sounds. ToD's sounds have no names to route by (A Crack in Time's way). The first try (learn any sound that
 * started near 2 shots, play every start of it) put footsteps, jumps, crates and enemy shots on the speaker (owner:
 * "pretty scuffed, picking up a lot crate smashing, footsteps, jump sounds"; their log: six sounds learned for the
 * Combuster, and its real one, 452, started 7 times for 4 of the player's shots -- enemies use it too). Now:
 *  - A start only ever plays when the player's own shot (the ammo going down, tod_dualsense.cpp -> tod_ds_sound_shot)
 *    comes within kWinUs after it: a sound nobody fired never reaches the speaker, whatever was learned.
 *  - Each weapon has its own shot sound(s): a sound that started in the window before at least 7 of the weapon's last
 *    10 shots that matched nothing yet (and at least 3). Footsteps and the like come with a few shots, not 7 of 10.
 *    One sound per weapon per level (the level's bank: the key holds the bank's sound count and the index).
 *  - Learned ones are kept in tod\data\ds_speaker_weapons.txt ("<weapon> <key>"; the first try's ds_speaker_sounds.txt
 *    is not read).
 * The player plays a start late by the window at most (~one frame). When the weapon has not fired for 300 ms its sounds
 * are released (a one-shot plays to its end, a loop fades). Not handled: an automatic weapon whose sound is one loop per
 * burst (one start, many shots) is never 7 of 10 -- it stays off the speaker.
 *
 * 2026-12-20 (owner: "dualsense plus weapon noises only working properly for the combuster"): the learner had taken enemy
 * sounds. Owner's log, prologue bank: Combuster = sound 280 "burst1" (right), "Grenade" = 394 "FootMainSkinPir" (a skeleton
 * pirate's footstep), Predator = 392 "SkinPirServoR_4" (its servo); Tornado and Ravager were fired too few times to learn.
 * QfB's banks DO name their sounds (a table at [bank+0x38]: {name[16], u16 index, u16} entries from +[table+8]; every
 * sound named, the weapon ones in one block in all four levels). So now:
 *  - Weapons with named shot sounds play them by name from the first shot (kByName: burst1, Tornado Fire, wea_RavSw*,
 *    GooopMineThrow, WEP/WPN_FLAMETHRO*). TOD_DS_SPK_NAMES=0 = the old learner only.
 *  - The learner (weapons without a named sound, e.g. the Predator) takes only sounds named "new sound..." (the unnamed
 *    block) and the known keys of ds_speaker_weapons.txt play only when their sound passes the same test: the bad keys
 *    already learned in players' files (footsteps, servos) are ignored.
 *  - TOD_DS_NAMES=1: a "[ds-name]" line per sound start in a shot's window (name, bank, index), to tune the table by ear.
 *
 * Cost on the game thread per sound start: one cached switch check, a small key (a few dozen guest reads), a ring
 * write under a mutex. The player's work (ds_player_scream) happens on the pad thread, at the shot.
 *
 * Switches (live): TOD_DS_SPEAKER=0|1 (default 1), TOD_DS_SPEAKER_VOLUME=0..100 (ds_haptics.c, default 30; F1 page > Controller).
 * TOD_SND_TRACE=1: a "[snd]" line per start. TOD_DS_SPK_RAW=<file>: test runs without a controller -- the speaker's
 * output (48 kHz mono float) written to <file> by a thread of its own.
 */
#include "ppu_recomp.h"
#include "qfb_release.h"   /* this release's addresses */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <mutex>
#include <thread>
#include <chrono>
#include <atomic>
#include <windows.h>

void QFB_FN_SCREAM_PLAY_LIFTED(ppu_context* ctx);
extern "C" uint32_t g_rsx_engine_frame;
extern "C" void ds_player_enable(int on);
extern "C" int  ds_player_enabled(void);
extern "C" void ds_player_scream(uint32_t bank_ea, uint32_t sound, float spk, float felt, uint32_t owner, const char* name);
extern "C" void ds_player_release(uint32_t owner);
extern "C" void ds_player_render(float* speaker, float* felt, unsigned n);
extern "C" int  cellPad_host_ds_plus(void);
extern "C" volatile uint32_t g_cellPad_fire_ms;   /* cellPad.c: fire (R1) last down */
extern "C" { volatile int g_ds_sound_weapon = -1; }   /* the weapon in hand (the DualSense poll sets it) */

namespace {

const int64_t kPostUs = 60000;  /* ... and up to 60 ms after it (the grenade's, the leeches': the ammo drops first) */
const int64_t kWinUs = 90000;   /* a start counts for a shot detected up to 90 ms after it (the shot check runs every pad poll) */

bool gp(uint32_t a) { return a >= 0x10000u && a < 0x40000000u; }
int64_t now_us() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

int env_int(const char* k, int def)
{
    char b[32];
    const DWORD n = GetEnvironmentVariableA(k, b, sizeof b);   /* the F1 page sets these from another thread */
    if (!n || n >= sizeof b) return def;
    return b[0] ? atoi(b) : def;
}

/* A sound's identity across loads: the bank's sound count, the index, the record's volume and grain count, the grain
 * TYPES (the game rewrites grain arguments: run 12/11 spk1 gave one sound two keys). FNV-1a. */
uint64_t sound_key(uint32_t bank, uint32_t idx)
{
    const uint32_t tab = vm_read32(bank + 0x1C);
    if (!gp(tab)) return 0;
    const uint32_t rec = tab + idx * 12u;
    const uint32_t ng = vm_read8(rec + 4), g = vm_read32(rec + 8);
    if (!ng || !gp(g)) return 0;
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint32_t w) { for (int k = 0; k < 4; k++) { h ^= (w >> (24 - 8 * k)) & 0xFF; h *= 1099511628211ull; } };
    mix(vm_read32(rec) & 0xFF000000u); mix(ng); mix(vm_read16(bank + 0x16)); mix(idx);
    for (uint32_t i = 0; i < ng && i < 32; i++) mix(vm_read32(g + i * 8) >> 24);
    return h;
}

/* ---- the bank's sound names (2026-12-20) ---- */
struct BankNames { uint32_t bank = 0, count = 0, sig = 0; std::string* names = nullptr; };
BankNames s_bn[4]; unsigned s_bn_next;
std::mutex s_bn_mx;   /* SCREAM starts come from more than one game thread */

uint32_t bank_ptr(uint32_t bank, uint32_t field) { return field && field < bank ? bank + field : field; }   /* relocated or not */

/* The name into out[17] (copied under the lock); false when the bank has none for it. */
bool bank_name(uint32_t bank, uint32_t idx, char* out)
{
    const uint32_t count = vm_read16(bank + 0x16), sig = vm_read32(bank + 0x18);
    out[0] = 0;
    if (!count || idx >= count) return false;
    std::lock_guard<std::mutex> lk(s_bn_mx);
    BankNames* b = nullptr;
    for (auto& e : s_bn) if (e.bank == bank && e.count == count && e.sig == sig) b = &e;
    if (!b) {
        b = &s_bn[s_bn_next++ % 4];
        delete[] b->names;
        b->bank = bank; b->count = count; b->sig = sig; b->names = new std::string[count];
        const uint32_t nt = bank_ptr(bank, vm_read32(bank + 0x38));
        uint32_t named = 0;
        if (gp(nt)) {
            const uint32_t eo = vm_read32(nt + 8);
            const uint32_t e0 = eo < 0x10000u ? nt + eo : bank_ptr(bank, eo);
            /* a hash table: empty slots (all zero) between entries; stop after 64 bad slots in a row or all named */
            for (uint32_t i = 0, bad = 0; gp(e0) && i < count * 2u + 256u && bad < 64u && named < count; i++) {
                const uint32_t e = e0 + i * 0x14u;
                char nm[17]; int len = 0; bool ok = true;
                for (; len < 16; len++) { const uint8_t c = vm_read8(e + len); if (!c) break; if (c < 0x20 || c > 0x7E) { ok = false; break; } nm[len] = (char)c; }
                const uint32_t ix = vm_read16(e + 16);
                if (!ok || len == 0 || ix >= count) { bad++; continue; }
                bad = 0;
                nm[len] = 0;
                if (b->names[ix].empty()) { b->names[ix] = nm; named++; }
            }
        }
        fprintf(stderr, "[ds-spk] bank %08X: %u sounds, %u named%c", bank, count, named, 10);
    }
    if (b->names[idx].empty()) return false;
    snprintf(out, 17, "%s", b->names[idx].c_str());
    return true;
}

/* The player's shot sounds, by QfB weapon id (src/input/qfb_dualsense.cpp kWeapon): the sound `off` places after the one
 * named `anchor`. The others (Alpha Nova, Predator, launcher ...) are unnamed here: the learner finds them. */
/* live = 1: the sound plays as it starts while fire is held (a swing, a charge, a beam: its ammo drops much later or in
 * crumbs); 0: with a shot of the weapon, from kWinUs before it to kPostUs after it. */
const struct ShotRow { int8_t weapon; int8_t off; int8_t live; const char* anchor; } kShot[] = {
    { 2, 0, 0, "burst1" },                                                       /* COMBUSTER */
    { 3, 0, 0, "Explode" },                                                      /* GRENADE: the throw, as measured in ToD (GooopMineThrow was a wrong guess) */
    { 4, 0, 1, "wea_RavSw*" },                                                   /* RAVAGER: every swing */
    { 5, 0, 0, "Tornado Fire" },                                                 /* TORNADO */
    { 7, 0, 1, "WEP_FLAMETHRO*" }, { 7, 0, 1, "WPN_FLAMETHRO*" },                /* FLAMETHROWER */
    { 12, 0, 1, "GooopMineThrow" }, { 12, 0, 1, "GoopMineFired" },               /* GELANATOR */
};
bool in_table(int weapon) { for (const auto& k : kShot) if (k.weapon == weapon) return true; return false; }
/* 0 not this weapon's shot sound, 1 it is, 2 it is and plays as it starts (live) */
int by_name(int weapon, uint32_t bank, uint32_t idx)
{
    char n[17];
    for (const auto& k : kShot) {
        if (k.weapon != weapon || (int)idx - k.off < 0 || !bank_name(bank, (uint32_t)((int)idx - k.off), n)) continue;
        const size_t len = strlen(k.anchor);
        if (k.anchor[len - 1] == '*' ? strncmp(n, k.anchor, len - 1) == 0 : strcmp(n, k.anchor) == 0) return k.live ? 2 : 1;
    }
    return 0;
}

/* What the learner may take, and what a learned key may play: unnamed ("new sound...") or no names table at all. */
bool learnable(const char* n) { return !n[0] || strncmp(n, "new sound", 9) == 0; }

struct Start { int64_t t; uint64_t key; uint32_t bank, idx, handle; bool played; bool named_ok; bool want; char name[17]; };
std::mutex s_mx;
Start s_recent[128]; unsigned s_rn;

/* per weapon: its shot sounds (one per level) and, while it has none for this level, the candidates of its last
 * 10 unmatched shots */
struct Weapon {
    uint64_t keys[24]; int nkeys;
    uint64_t hist[10][8]; int hn[10]; int hpos, hcount;
};
Weapon s_w[32];
struct Active { uint32_t owner; };
Active s_active[32]; int s_an;
int64_t s_last_shot; int s_last_weapon = -1;
std::atomic<bool> s_want{ false };
std::string s_file;
bool s_loaded;

void load_file()
{
    if (s_loaded) return;
    s_loaded = true;
    char exe[MAX_PATH]; const DWORD n = GetModuleFileNameA(NULL, exe, MAX_PATH);
    std::string d = n ? std::string(exe, n) : std::string();
    /* tod\builds\vN\tod.exe -> tod\data\ (the launcher's layout); else beside the exe */
    size_t c = d.find_last_of("\\/"); d = c == std::string::npos ? std::string() : d.substr(0, c);
    std::string up = d; for (int k = 0; k < 2; k++) { c = up.find_last_of("\\/"); up = c == std::string::npos ? up : up.substr(0, c); }
    s_file = GetFileAttributesA((up + "\\data").c_str()) != INVALID_FILE_ATTRIBUTES ? up + "\\data\\ds_speaker_weapons.txt"
                                                                                    : d + "\\ds_speaker_weapons.txt";
    FILE* f = fopen(s_file.c_str(), "r");
    int got = 0;
    if (f) {
        char line[80];
        while (fgets(line, sizeof line, f)) {
            int w = -1; unsigned long long k = 0;
            if (sscanf(line, "%d %llx", &w, &k) == 2 && w >= 0 && w < 32 && k && s_w[w].nkeys < 24) { s_w[w].keys[s_w[w].nkeys++] = k; got++; }
        }
        fclose(f);
    }
    fprintf(stderr, "[ds-spk] %d weapon shot sounds known from %s%c", got, s_file.c_str(), 10);
}

void save_key(int w, uint64_t key)
{
    FILE* f = fopen(s_file.c_str(), "a");
    if (!f) return;
    fprintf(f, "%d %016llx\n", w, (unsigned long long)key);
    fclose(f);
}

std::atomic<int> s_spk_cached{ -1 };
bool speaker_on()
{
    static std::atomic<int64_t> next{ 0 };
    const int64_t t = now_us();
    if (t >= next.load(std::memory_order_relaxed) || s_spk_cached.load(std::memory_order_relaxed) < 0) {
        next.store(t + 500000, std::memory_order_relaxed);
        static int raw = -1;
        if (raw < 0) { const char* e = getenv("TOD_DS_SPK_RAW"); raw = (e && *e) ? 1 : 0; }
        s_spk_cached.store(((raw || cellPad_host_ds_plus()) && env_int("TOD_DS_SPEAKER", 1) != 0) ? 1 : 0, std::memory_order_relaxed);
    }
    return s_spk_cached.load(std::memory_order_relaxed) == 1;
}

void raw_thread(std::string path)
{
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return;
    fprintf(stderr, "[ds-spk] test: the speaker's output (48 kHz mono float) -> %s%c", path.c_str(), 10);
    static float spk[480], felt[480];
    auto next = std::chrono::steady_clock::now();
    for (;;) {
        next += std::chrono::milliseconds(10);
        std::this_thread::sleep_until(next);
        memset(spk, 0, sizeof spk); memset(felt, 0, sizeof felt);   /* it adds into them */
        ds_player_render(spk, felt, 480);
        fwrite(spk, sizeof(float), 480, f);
        fflush(f);
    }
}

bool has_key(const Weapon& w, uint64_t k) { for (int i = 0; i < w.nkeys; i++) if (w.keys[i] == k) return true; return false; }

}  // namespace

/* A shot of the player's weapon (tod_dualsense.cpp, pad thread). */
extern "C" void tod_ds_sound_shot(int weapon)
{
    static int trace = -1;
    if (trace < 0) { const char* e = getenv("TOD_SND_TRACE"); trace = (e && *e && *e != '0') ? 1 : 0; }
    if (trace) fprintf(stderr, "[snd-shot] t=%llu weapon %d%c", (unsigned long long)GetTickCount64(), weapon, 10);
    if (weapon < 0 || weapon >= 32 || !speaker_on()) return;
    const int64_t now = now_us();
    Start play[4]; int np = 0;
    {
        std::lock_guard<std::mutex> lk(s_mx);
        load_file();
        if (!ds_player_enabled()) ds_player_enable(1);
        s_last_shot = now; s_last_weapon = weapon;
        Weapon& w = s_w[weapon];
        static int names_on = -1, names_log = -1;
        if (names_on < 0) { names_on = env_int("TOD_DS_SPK_NAMES", 1) != 0; names_log = env_int("TOD_DS_NAMES", 0) != 0; }
        /* the weapon's own sound in the window: play it (each start once) -- by name first, then a learned key whose sound may be learned */
        bool named_hit = false;
        for (unsigned i = 0; i < 128 && np < 4; i++) {
            Start& s = s_recent[i];
            if (!s.key || s.played || s.want || now - s.t > kWinUs || now < s.t) continue;
            if (names_log) { static unsigned nl; if (nl++ < 4000) fprintf(stderr, "[ds-name] weapon %d shot: '%s' bank %08X sound %u%c", weapon, s.name, s.bank, s.idx, 10); }
            if (names_on && by_name(weapon, s.bank, s.idx)) {
                s.played = true; play[np++] = s; named_hit = true;
                static uint32_t said; if (!(said & (1u << weapon))) { said |= 1u << weapon;
                    fprintf(stderr, "[ds-spk] weapon %d: shot sound '%s' (by name) -> controller speaker%c", weapon, s.name, 10); }
            } else if (has_key(w, s.key) && (!names_on || s.named_ok)) { s.played = true; play[np++] = s; }
        }
        if (!np && !(names_on && (named_hit || in_table(weapon)))) {   /* nothing known matched: learn from this shot */
            uint64_t* h = w.hist[w.hpos]; int& hn = w.hn[w.hpos]; hn = 0;
            for (unsigned i = 0; i < 128 && hn < 8; i++) {
                const Start& s = s_recent[i];
                if (!s.key || now - s.t > kWinUs || now < s.t) continue;
                if (names_on && !s.named_ok) continue;   /* footsteps, servos, crates ... have names: never learned */
                bool dup = false; for (int k = 0; k < hn; k++) dup |= h[k] == s.key;
                if (!dup) h[hn++] = s.key;
            }
            w.hpos = (w.hpos + 1) % 10; if (w.hcount < 10) w.hcount++;
            uint64_t best = 0; int bestn = 0;
            for (int a = 0; a < w.hcount; a++) for (int b = 0; b < w.hn[a]; b++) {
                const uint64_t k = w.hist[a][b]; int n = 0;
                for (int c = 0; c < w.hcount; c++) for (int d = 0; d < w.hn[c]; d++) n += w.hist[c][d] == k;
                if (n > bestn) { bestn = n; best = k; }
            }
            const int need = w.hcount < 10 ? (w.hcount * 7 + 9) / 10 : 7;
            if (best && w.hcount >= 3 && bestn >= need && bestn >= 3 && w.nkeys < 24) {
                w.keys[w.nkeys++] = best;
                save_key(weapon, best);
                for (int a = 0; a < 10; a++) w.hn[a] = 0;
                w.hcount = 0;
                uint32_t bk = 0, ix = 0;
                for (unsigned i = 0; i < 128; i++) if (s_recent[i].key == best) { bk = s_recent[i].bank; ix = s_recent[i].idx; }
                fprintf(stderr, "[ds-spk] weapon %d: its shot sound is bank %08X sound %u (before %d of its last shots) -> controller speaker%c",
                        weapon, bk, ix, bestn, 10);
            }
        }
        for (int i = 0; i < np && s_an < 32; i++) s_active[s_an++] = { play[i].handle };
    }
    for (int i = 0; i < np; i++) {
        char nm[48]; snprintf(nm, sizeof nm, "weapon %d shot %08llX", weapon, (unsigned long long)(play[i].key & 0xFFFFFFFFull));
        ds_player_scream(play[i].bank, play[i].idx, 1.0f, 0.0f, play[i].handle, nm);
    }
}

/* Pad thread, every poll: the weapon stopped firing -> its sounds are let go. */
extern "C" void tod_ds_sound_poll(void)
{
    /* starts the game thread marked: a live weapon's sound, or one just after its shot */
    if (s_want.exchange(false, std::memory_order_acquire)) {
        Start play[8]; int np = 0; const int64_t now = now_us(); const int w = g_ds_sound_weapon;
        {
            std::lock_guard<std::mutex> lk(s_mx);
            if (!ds_player_enabled()) ds_player_enable(1);
            for (auto& s : s_recent) if (s.want && np < 8) {
                s.want = false; s.played = true; play[np++] = s;
                if (s_an < 32) s_active[s_an++] = { s.handle };
            }
            if (np) { s_last_shot = now; s_last_weapon = w; }
        }
        for (int i = 0; i < np; i++) {
            char nm[48]; snprintf(nm, sizeof nm, "weapon %d start %08llX", w, (unsigned long long)(play[i].key & 0xFFFFFFFFull));
            ds_player_scream(play[i].bank, play[i].idx, 1.0f, 0.0f, play[i].handle, nm);
            static uint32_t said; if (w >= 0 && w < 32 && !(said & (1u << w))) { said |= 1u << w;
                fprintf(stderr, "[ds-spk] weapon %d: sound %u '%s' (as it starts) -> controller speaker%c", w, play[i].idx, play[i].name, 10); }
        }
    }
    if (!s_an) return;
    const int64_t now = now_us();
    std::lock_guard<std::mutex> lk(s_mx);
    if (g_ds_sound_weapon == s_last_weapon && (uint32_t)GetTickCount() - g_cellPad_fire_ms < 100u) s_last_shot = now;   /* fire held: loops go on */
    if (now - s_last_shot < 300000) return;
    for (int i = 0; i < s_an; i++) ds_player_release(s_active[i].owner);
    s_an = 0;
}

void QFB_FN_SCREAM_PLAY(ppu_context* ctx)
{
    static int trace = -1;
    if (trace < 0) { const char* e = getenv("TOD_SND_TRACE"); trace = (e && *e && *e != '0') ? 1 : 0; }
    const bool spk = speaker_on();
    if (!trace && !spk) { QFB_FN_SCREAM_PLAY_LIFTED(ctx); return; }
    const uint32_t bank = (uint32_t)ctx->gpr[3], idx = (uint32_t)ctx->gpr[4];
    const uint32_t r8 = (uint32_t)ctx->gpr[8], lr = (uint32_t)ctx->lr;
    QFB_FN_SCREAM_PLAY_LIFTED(ctx);
    const uint32_t handle = (uint32_t)ctx->gpr[3];
    if (trace) {
        static unsigned lines = 0;
        if (lines++ < 20000) {
            uint32_t rec[3] = { 0, 0, 0 };
            const uint32_t tab = gp(bank) ? vm_read32(bank + 0x1C) : 0;
            if (gp(tab)) for (int k = 0; k < 3; k++) rec[k] = vm_read32(tab + idx * 12u + k * 4u);
            char tn[17] = "";
            if (gp(bank) && vm_read32(bank) == 0x6B6C4253u) bank_name(bank, idx, tn);
            fprintf(stderr, "[snd] t=%llu f=%u bank=%08X idx=%u flags=%08X lr=%08X -> %08X rec %08X %08X %08X '%s'%c",
                    (unsigned long long)GetTickCount64(), g_rsx_engine_frame, bank, idx, gp(r8) ? vm_read32(r8 + 0x10) : 0,
                    lr, handle, rec[0], rec[1], rec[2], tn, 10);
        }
    }
    if (!spk || !gp(bank) || vm_read32(bank) != 0x6B6C4253u || !handle || handle == 0xFFFFFFFFu) return;   /* "klBS" */
    const uint64_t key = sound_key(bank, idx);
    if (!key) return;
    static std::atomic<bool> raw_started{ false };
    if (!raw_started.exchange(true)) {
        const char* e = getenv("TOD_DS_SPK_RAW");
        if (e && *e) std::thread(raw_thread, std::string(e)).detach();
    }
    char nm[17];
    bank_name(bank, idx, nm);   /* guest reads: before s_mx (cached after the first sight of a bank) */
    std::lock_guard<std::mutex> lk(s_mx);
    Start& st = s_recent[s_rn++ % 128];
    st = { now_us(), key, bank, idx, handle, false, learnable(nm), false, {} };
    memcpy(st.name, nm, sizeof st.name);
    const int w = g_ds_sound_weapon;
    if (w >= 0 && env_int("TOD_DS_SPK_NAMES", 1) != 0) {
        const bool held = (uint32_t)GetTickCount() - g_cellPad_fire_ms < 500u;
        const bool after = s_last_weapon == w && st.t - s_last_shot < kPostUs;
        if (held || after) {
            const int k = by_name(w, bank, idx);
            if ((k == 2 && held) || (k && after)) { st.want = true; s_want.store(true, std::memory_order_release); }
        }
    }
}
