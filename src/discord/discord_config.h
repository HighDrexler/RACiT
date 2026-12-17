/* Discord Rich Presence: the two values set for the release.
 *
 * TOD_DISCORD_APP_ID  the Application ID of the project's Discord application
 *                     (https://discord.com/developers/applications). It is public, not a
 *                     secret: every copy of the game uses the same one. The application's
 *                     name is what Discord prints after "Playing", and the large image key
 *                     "icon" is uploaded there (Rich Presence > Art Assets).
 *                     "0" (as in a build with no Discord application) keeps the feature inactive, silently.
 * TOD_REPO_URL        target of the "GitHub" button (left out if it still holds a
 *                     user-name placeholder, which Discord would reject). */
#pragma once

/* RACiT (2026-12-11): this tod.exe is RACiT's build, started from the RACiT launcher beside A Crack in Time and Into the
 * Nexus, so it shows under RACiT's application as they do -- "Playing RACiT", "Tools of Destruction: Cobalia" -- with
 * TeRo17's recompilation named in the picture's caption and the button (discord_rpc.cpp set_activity). RACiT's
 * application has art for A Crack in Time only: "ratchet" is the picture. TeRo17's own application ("Tools of
 * Destruction Recompiled", no art): TOD_DISCORD_APP_ID=1566836486777606384 (debug environment). */
#define TOD_DISCORD_APP_ID "1564760311637213254"   /* RACiT */
/* Quest for Booty (RACiT): RACiT's repository on the button (QfB is RACiT's port, built on the ToD port above). */
#define TOD_REPO_URL "https://github.com/HighDrexler/RACiT"
