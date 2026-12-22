/*
 * Discord Rich Presence for A Crack in Time: which level, who is playing, which picture.
 * The talking to Discord is racit_presence.h, the same file in all four games.
 *
 * The profile shows the game, the place, what is going on and the time played. The Settings
 * menu's "Discord status" (RACACIT_DISCORD) switches it live. Place names are the game's own
 * (core_text_tags). RACACIT_DISCORD_APP_ID (CMake or environment) uses another application.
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

extern "C" uint8_t* vm_base;
extern "C" volatile unsigned g_racacit_movie_frames;   /* game/stubs.cpp: Bink frames played */

namespace {

enum Who { NOBODY, RATCHET, CLANK, APHELION };

/* By the level ids of the title's table at 0xDE1820. */
struct Level { const char* name; const char* art; const char* art_alt; Who who; };
const Level kLevels[] = {
    { nullptr,                             nullptr,              nullptr, NOBODY   },   /*  0 */
    { "The Great Clock: Sector One",       "great_clock",        nullptr, CLANK    },   /*  1 great_clock_a */
    { "Zolar Forest, Quantos",             "zolar_forest",       nullptr, RATCHET  },   /*  2 */
    { "Phylax Sector",                     "sector_phylax",      "space", APHELION },   /*  3 space_sector_1 */
    { "Vorselon's Ship",                   "vorselons_ship",     nullptr, RATCHET  },   /*  4 galacton_ship */
    { "The Great Clock: Sector Two",       "great_clock",        nullptr, CLANK    },   /*  5 great_clock_b */
    { "Vela Sector",                       "sector_vela",        "space", APHELION },   /*  6 space_sector_2 */
    { "Molonoth Fields, Torren IV",        "molonoth_fields",    nullptr, RATCHET  },   /*  7 */
    { "Axiom City, Terachnos",             "axiom_city",         nullptr, RATCHET  },   /*  8 */
    { "The Great Clock: Sector Three",     "great_clock",        nullptr, CLANK    },   /*  9 great_clock_c */
    { "Korthos Sector",                    "sector_korthos",     "space", APHELION },   /* 10 space_sector_3 */
    { "Krell Canyon, Lumos",               "krell_canyon",       nullptr, RATCHET  },   /* 11 */
    { "Agorian Battleplex",                "agorian_battleplex", nullptr, RATCHET  },   /* 12 */
    { "Tombli Outpost, Zanifar",           "tombli_outpost",     nullptr, RATCHET  },   /* 13 */
    { "The Great Clock: Sector Four",      "great_clock",        nullptr, CLANK    },   /* 14 great_clock_d */
    { "Bernilius Sector",                  "sector_bernilius",   "space", APHELION },   /* 15 space_sector_4 */
    { "Valkyrie Citadel, Vapedia",         "valkyrie_fleet",     nullptr, RATCHET  },   /* 16 */
    { "Nefarious Space Station",           "nefarious_station",  nullptr, RATCHET  },   /* 17 */
    { "Corvus Sector",                     "sector_corvus",      "space", APHELION },   /* 18 space_sector_5 */
    { "Gimlick Valley, Morklon",           "gimlick_valley",     nullptr, RATCHET  },   /* 19 */
    { "The Great Clock: Sector Five",      "great_clock",        nullptr, CLANK    },   /* 20 great_clock_e */
    { "Insomniac Museum",                  "insomniac_museum",   nullptr, RATCHET  },   /* 21 */
    { "Main menu",                         nullptr,              nullptr, NOBODY   },   /* 22 front_end */
};
const int kNumLevels = (int)(sizeof kLevels / sizeof kLevels[0]);
const uint32_t kFrontEnd = 22;

struct Badge { const char* art; const char* name; const char* doing; };
const Badge kBadges[] = { { nullptr, nullptr, nullptr }, { "ratchet", "Ratchet", "Playing as Ratchet" },
                          { "clank", "Clank", "Playing as Clank" }, { "aphelion", "Aphelion", "Flying Aphelion" } };

/* The current level id: the global func_0029A4F4 stores it in. */
uint32_t current_level()
{
    if (!vm_base) return 0;
    const uint8_t* p = vm_base + 0xEF7C90u;
    const uint32_t v = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    return v < (uint32_t)kNumLevels && kLevels[v].name ? v : 0;
}

/* A cutscene plays: movie frames moved in the last few looks (one a second), so a hitch
 * or a cut between two movies does not flip the status. */
bool in_movie()
{
    static unsigned last = g_racacit_movie_frames;
    static int left = 0;
    const unsigned f = g_racacit_movie_frames;
    if (f != last) { last = f; left = 3; } else if (left) left--;
    return left > 0;
}

presence::Status status()
{
    presence::Status s;
    const uint32_t lv = current_level();
    const Level& L = kLevels[lv];
    const bool movie = in_movie();
    if (!lv) { s.doing = "Starting up"; return s; }
    if (lv == kFrontEnd) { s.doing = "In the main menu"; return s; }
    s.place = L.name; s.image = L.art; s.image_alt = L.art_alt;
    s.badge = kBadges[L.who].art; s.badge_text = kBadges[L.who].name;
    s.doing = movie ? "Watching a cutscene" : kBadges[L.who].doing;
    return s;
}

bool enabled() { rsx_host_options o; rsx_host_ui_options(&o); return o.discord != 0; }

}  // namespace

/* For code mods (mods.cpp): the same level id. */
uint32_t racit_current_level() { return current_level(); }

extern "C" void racacit_discord_start(void)
{
    const char* id = getenv("RACACIT_DISCORD_APP_ID");
    presence::Config c = {};
    c.app_id = id && *id ? id : kAppId;
    c.title = "Ratchet & Clank Future: A Crack in Time";
    c.short_title = "A Crack in Time";
    c.logo = "logo";
    c.enabled = enabled;
    c.status = status;
    presence::start(c);
}
