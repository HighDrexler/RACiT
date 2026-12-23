/* What the Discord status says (Quest for Booty): the level that is loaded.
 *
 * Quest for Booty keeps no fixed path buffer as Tools of Destruction does: its loader builds the archive paths each
 * time. So the level comes from the files the game opens: each level load opens
 * "/.../packed/levels/<level>/level_cached.psarc" (the runtime's cellFsOpen calls g_ps3_fs_open_hook with each path;
 * qfb_discord_hook_install() sets it). "level_transitions" (the title screen's and the between-levels level) is not a
 * location: before the first real level it reads as the menu, after one the last real level stays shown.
 *
 * The hook runs on the game's opening thread: it only compares the path and stores an index (an atomic int); the
 * Discord thread reads that. Nothing is written to the game.
 */
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "discord_level.h"

namespace {

struct Level { const char* folder; const char* shown; };
const Level kLevels[] = {   /* packed/levels/<folder> -> the location's name in the game (planet Merdegraw) */
    { "prologue",        "Azorean Sea" },
    { "npc_island",      "Hoolefar Island" },
    { "viper_caverns",   "Morrow Caverns" },
    { "treasure_island", "Darkwater Cove" },
};
constexpr int kNumLevels = (int)(sizeof kLevels / sizeof kLevels[0]);

/* -3 none opened yet (boot, title), -1 an unknown level folder, else the index of the last real level opened */
std::atomic<int> g_level{ -3 };

void on_open(const char* p)
{
    const char* l = strstr(p, "/packed/levels/");
    if (!l) return;
    l += 15;
    const char* slash = strchr(l, '/');
    if (!slash || strcmp(slash, "/level_cached.psarc") != 0) return;
    const size_t n = (size_t)(slash - l);
    if (n == 17 && !strncmp(l, "level_transitions", 17)) return;
    int idx = -1;
    for (int i = 0; i < kNumLevels; i++)
        if (strlen(kLevels[i].folder) == n && !strncmp(l, kLevels[i].folder, n)) { idx = i; break; }
    if (g_level.exchange(idx, std::memory_order_relaxed) != idx)
        fprintf(stderr, "[discord] level %.*s -> %s\n", (int)n, l, idx >= 0 ? kLevels[idx].shown : "(not a known location)");
}

}  // namespace

extern "C" void (*g_ps3_fs_open_hook)(const char* guest_path);   /* ps3recomp runtime/ppu/ppu_fs.cpp */
extern "C" void qfb_discord_hook_install(void) { g_ps3_fs_open_hook = on_open; }

bool TodPresence::operator==(const TodPresence& o) const
{
    auto eq = [](const char* a, const char* b) { return a == b || (a && b && !strcmp(a, b)); };
    return eq(details, o.details) && eq(state, o.state);
}

TodPresence tod_discord_presence()
{
    const int lv = g_level.load(std::memory_order_relaxed);
    if (lv >= 0) return { kLevels[lv].shown, "Playing" };
    if (lv == -3) return { nullptr, "In the menu" };
    return { nullptr, "Playing" };
}

/* 1 while no level has been loaded since boot (title and first main menu). */
extern "C" int tod_no_level_yet(void) { return g_level.load(std::memory_order_relaxed) == -3 ? 1 : 0; }
