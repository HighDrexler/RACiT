/*
 * Discord Rich Presence for Into the Nexus: which level, who is playing, which picture.
 * The talking to Discord is racit_presence.h, the same file in all four games.
 *
 * The level: a level loading opens its levels/<name>/level_uncached.psarc once
 * (runtime/ppu/ppu_fs.cpp calls nexus_level_file); "lobby" is the main menu. The Settings
 * menu's "Discord status" switches it live. RACACIT_DISCORD_APP_ID (CMake or environment)
 * uses another application.
 */
#include "racit_presence.h"

#include "rsx_host_ui.h"   /* the "Discord status" switch in the Settings menu */

#define RACACIT_STR2(x) #x
#define RACACIT_STR(x) RACACIT_STR2(x)
#ifdef RACACIT_DISCORD_APP_ID
static const char kAppId[] = RACACIT_STR(RACACIT_DISCORD_APP_ID);
#else
static const char kAppId[] = "1564760311637213254";   /* the RACiT app */
#endif

namespace {

/* Into the Nexus's levels, by their folder under packed/levels (names from the game's
 * own text: core_text_tags, rac-nexus HANDOFF 4v). Index 0 = starting up. The indices are
 * the code mods' level ids: keep the order. */
struct Level { const char* dir; const char* name; const char* art; bool clank; };
const Level kLevels[] = {
    { "",                 nullptr,                      nullptr,            false },   /* 0 */
    { "lobby",            "Main menu",                  nullptr,            false },   /* 1 */
    { "prison_transport", "The Prison Transport",       "prison_transport", false },
    { "meridian_city",    "Meridian City, Igliak",      "meridian_city",    false },
    { "haunted_city",     "Weeblesnog City, Silox",     "silox",            false },
    { "swamp_wasteland",  "Hagrow Swampland, Thram",    "thram",            false },
    { "battle_arena",     "Destructapalooza, Kragg",    "kragg",            false },
    { "vendra_homeworld", "Planet Yerek",               "yerek",            false },
    { "clank_puzzles",    "The Netherverse",            "netherverse",      true  },
};
const int kNumLevels = (int)(sizeof kLevels / sizeof kLevels[0]);
const int kMenu = 1;

volatile int g_level = 0;   /* nexus_level_file */

presence::Status status()
{
    presence::Status s;
    const int lv = g_level;
    if (!lv) { s.doing = "Starting up"; return s; }
    if (lv == kMenu) { s.doing = "In the main menu"; return s; }
    const Level& L = kLevels[lv];
    s.place = L.name; s.image = L.art;
    s.badge = L.clank ? "clank" : "ratchet";
    s.badge_text = L.clank ? "Clank" : "Ratchet";
    s.doing = L.clank ? "Playing as Clank" : "Playing as Ratchet";
    return s;
}

bool enabled() { rsx_host_options o; rsx_host_ui_options(&o); return o.discord != 0; }

}  // namespace

/* Code mods' level id (stubs.cpp racit_current_level): this table's index. */
uint32_t nexus_level_index() { return (uint32_t)g_level; }

/* ppu_fs.cpp: a level's level_uncached.psarc was opened (".../packed/levels/<dir>/..."). */
void nexus_level_file(const char* path)
{
    const char* p = strstr(path, "/levels/");
    if (!p) return;
    p += 8;
    for (int i = 1; i < kNumLevels; i++) {
        const size_t n = strlen(kLevels[i].dir);
        if (!strncmp(p, kLevels[i].dir, n) && p[n] == '/') {
            if (g_level != i) fprintf(stderr, "[discord] level: %s\n", kLevels[i].name);
            g_level = i;
            return;
        }
    }
}

extern "C" void racacit_discord_start(void)
{
    const char* id = getenv("RACACIT_DISCORD_APP_ID");
    presence::Config c = {};
    c.app_id = id && *id ? id : kAppId;
    c.title = "Ratchet & Clank: Into the Nexus";
    c.short_title = "Into the Nexus";
    c.logo = "nexus_logo";
    c.enabled = enabled;
    c.status = status;
    presence::start(c);
}
