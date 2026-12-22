/*
 * Discord Rich Presence for Tools of Destruction. The talking to Discord is racit_presence.h
 * (RACiT, the same file in all four games); what it says comes from discord_level.cpp.
 *
 * It shows under RACiT's application with the game's own name, and names TeRo17's
 * recompilation in the picture's caption and the button.
 *
 * Environment: TOD_DISCORD=0 turns it off (launcher Settings > Game > Discord status);
 * for developers TOD_DISCORD_APP_ID=<digits> uses another application.
 */
#include "discord_config.h"
#include "discord_level.h"

static bool discord_enabled()
{
    const char* e = getenv("TOD_DISCORD");
    return !(e && *e == '0');
}

extern "C" void tod_discord_start(void)
{
    if (!discord_enabled()) return;
    const char* id = getenv("TOD_DISCORD_APP_ID");
    presence::Config c = {};
    c.app_id = id && *id ? id : TOD_DISCORD_APP_ID;
    c.title = "Ratchet & Clank Future: Tools of Destruction";
    c.short_title = "Tools of Destruction";
    c.caption = "Ratchet & Clank Future: Tools of Destruction (Tools of Destruction Recompiled by TeRo17)";
    c.logo = "tod_logo";
    c.button_label = "Tools of Destruction Recompiled";
    c.button_url = TOD_REPO_URL;
    c.enabled = discord_enabled;
    c.status = tod_discord_status;
    presence::start(c);
}
