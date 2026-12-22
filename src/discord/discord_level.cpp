/* What the Discord status says (Quest for Booty): the level that is loaded.
 *
 * Quest for Booty keeps no fixed path buffer as Tools of Destruction does: its loader builds the archive paths each
 * time. So the level comes from the files the game opens: each level load opens
 * "/.../packed/levels/<level>/level_cached.psarc" (the runtime's cellFsOpen calls g_ps3_fs_open_hook with each path;
 * qfb_discord_hook_install() sets it). "level_transitions" is the title screen's and the between-levels level: before
 * the first real level it reads as the menu; after one the last real level stays shown, unless no other level follows
 * within kMenuAfterMs (back at the title).
 *
 * The hook runs on the game's opening thread: it only compares the path and stores two atomics; the
 * Discord thread reads them. Nothing is written to the game.
 */
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "discord_level.h"

namespace {

struct Level { const char* folder; const char* shown; const char* art; };
const Level kLevels[] = {   /* packed/levels/<folder> -> the location's name in the game (planet Merdegraw), picture */
    { "prologue",        "Azorean Sea, Merdegraw",     "qfb_azorean_sea" },
    { "npc_island",      "Hoolefar Island, Merdegraw", "qfb_hoolefar_island" },
    { "viper_caverns",   "Morrow Caverns, Merdegraw",  "qfb_morrow_caverns" },
    { "treasure_island", "Darkwater Cove, Merdegraw",  "qfb_darkwater_cove" },
};
constexpr int kNumLevels = (int)(sizeof kLevels / sizeof kLevels[0]);
constexpr long long kMenuAfterMs = 60000;

/* -3 none opened yet (boot, title), -1 an unknown level folder, else the index of the last real level opened */
std::atomic<int> g_level{ -3 };
std::atomic<long long> g_transition{ 0 };   /* when level_transitions was opened last; 0 = a real level came after it */

long long now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void on_open(const char* p)
{
    const char* l = strstr(p, "/packed/levels/");
    if (!l) return;
    l += 15;
    const char* slash = strchr(l, '/');
    if (!slash || strcmp(slash, "/level_cached.psarc") != 0) return;
    const size_t n = (size_t)(slash - l);
    if (n == 17 && !strncmp(l, "level_transitions", 17)) { g_transition.store(now_ms(), std::memory_order_relaxed); return; }
    g_transition.store(0, std::memory_order_relaxed);
    int idx = -1;
    for (int i = 0; i < kNumLevels; i++)
        if (strlen(kLevels[i].folder) == n && !strncmp(l, kLevels[i].folder, n)) { idx = i; break; }
    if (g_level.exchange(idx, std::memory_order_relaxed) != idx)
        fprintf(stderr, "[discord] level %.*s -> %s\n", (int)n, l, idx >= 0 ? kLevels[idx].shown : "(not a known location)");
}

}  // namespace

extern "C" void (*g_ps3_fs_open_hook)(const char* guest_path);   /* ps3recomp runtime/ppu/ppu_fs.cpp */
extern "C" void qfb_discord_hook_install(void) { g_ps3_fs_open_hook = on_open; }

presence::Status tod_discord_status()
{
    presence::Status s;
    const int lv = g_level.load(std::memory_order_relaxed);
    const long long tr = g_transition.load(std::memory_order_relaxed);
    if (lv == -3 || (tr && now_ms() - tr > kMenuAfterMs)) { s.doing = "In the main menu"; return s; }
    s.doing = "Playing as Ratchet";
    s.badge = "ratchet"; s.badge_text = "Ratchet";
    if (lv >= 0) { s.place = kLevels[lv].shown; s.image = kLevels[lv].art; }
    return s;
}

/* 1 while no level has been loaded since boot (title and first main menu). */
extern "C" int tod_no_level_yet(void) { return g_level.load(std::memory_order_relaxed) == -3 ? 1 : 0; }
