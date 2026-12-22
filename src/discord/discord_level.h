/* What the Discord status says right now, derived from the running game. */
#pragma once
#include "racit_presence.h"

/* Called from the Discord thread only. Static strings; never blocks, never takes a game lock. */
presence::Status tod_discord_status();
