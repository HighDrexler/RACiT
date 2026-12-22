/*
 * Discord Rich Presence for Quest for Booty. The talking to Discord is racit_presence.h
 * (the same file in all four games); what it says comes from discord_level.cpp.
 *
 * Environment: TOD_DISCORD=0 keeps it off for the whole run (test runs); RACACIT_DISCORD is
 * the Settings menu's "Discord status", live. For developers TOD_DISCORD_APP_ID=<digits>
 * uses another application.
 */
#include "discord_config.h"
#include "discord_level.h"

static bool discord_enabled()
{
    const char* e = getenv("RACACIT_DISCORD");
    return !(e && *e == '0');
}

extern "C" void tod_discord_start(void)
{
    const char* off = getenv("TOD_DISCORD");
    if (off && *off == '0') return;
    const char* id = getenv("TOD_DISCORD_APP_ID");
    presence::Config c = {};
    c.app_id = id && *id ? id : TOD_DISCORD_APP_ID;
    c.title = "Ratchet & Clank Future: Quest for Booty";
    c.short_title = "Quest for Booty";
    c.logo = "qfb_logo";
    c.button_label = "RACiT on GitHub";
    c.button_url = TOD_REPO_URL;
    c.enabled = discord_enabled;
    c.status = tod_discord_status;
    presence::start(c);
}
