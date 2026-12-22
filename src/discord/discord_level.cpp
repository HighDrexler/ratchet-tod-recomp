/* What the Discord status says: the level that is loaded, read from guest memory.
 *
 * The game's level loader keeps the paths of the level's three archives in a static
 * buffer (EBOOT .bss): "<level>/level_cached", "<level>/level_uncached",
 * "<level>/level_textures", 0x114 bytes apart. It is rewritten at every level load
 * (-level on the command line and the in-game transitions alike), so the first one names
 * the level that is loaded now. <level> is the folder under packed/levels/.
 *
 * Read from the Discord thread without any lock: the buffer is plain bytes, a torn read
 * just fails to match a known level (racit_presence.h shows a change only once it was seen
 * twice in a row). Nothing is written to the game. */
#include <cstdint>
#include <cstring>

#include "discord_level.h"

#ifdef _WIN32

extern "C" uint8_t* vm_base;
extern "C" int tod_fe_quit_state(int* n, float* x, float* y);   /* tod_settings_menu.cpp: not 0 on the main menu bar */
extern "C" uint32_t tod_hero_handle(void);                      /* tod_cheat.cpp: 0 = no hero (menus, loading) */

namespace {

constexpr uint32_t kLevelPathAddr = 0x101E7E50u;    /* "<level>/level_cached" (EBOOT .bss) */
const char kLevelPathSuffix[] = "/level_cached";

/* Engine folder name -> place (names from the game's own text, core_text_tags) and picture.
 * The pictures are the game's save pictures (disc/savedata/savegame_01..19). */
struct Level { const char* folder; const char* shown; const char* art; bool space; };
const Level kLevels[] = {
    { "metropolis",           "Metropolis, Kerwan",               "tod_metropolis",           false },
    { "cobalia",              "Planet Cobalia",                   "tod_cobalia",              false },
    { "stratus city",         "Stratus City, Kortog",             "tod_stratus_city",         false },
    { "fastoon",              "Planet Fastoon",                   "tod_fastoon",              false },
    { "space combat i",       "Voron Asteroid Belt",              "tod_voron_asteroid_belt",  true  },
    { "imperial fight fest",  "Imperial Fight Festival, Mukow",   "tod_mukow",                false },
    { "apogee space station", "Apogee Space Station",             "tod_apogee_space_station", false },
    { "pirate base",          "Pirate Base, Ardolis",             "tod_pirate_base",          false },
    { "space combat ii",      "Rakar Star Cluster",               "tod_rakar_star_cluster",   true  },
    { "rykan v",              "Rykan V",                          "tod_rykan_v",              false },
    { "sargasso",             "Planet Sargasso",                  "tod_sargasso",             false },
    { "iris",                 "IRIS Supercomputer, Kreeli Comet", "tod_iris",                 false },
    { "zordoom prison",       "Zordoom Prison, Viceron",          "tod_zordoom_prison",       false },
    { "space combat iii",     "Verdigris Black Hole",             "tod_verdigris_black_hole", true  },
    { "kerchu city",          "Kerchu City, Jasindu",             "tod_kerchu_city",          false },
    { "slags_fleet",          "Slag's Fleet, Ublik Passage",      "tod_slags_fleet",          false },
    { "cragmite ruins",       "Cragmite Ruins, Reepor",           "tod_cragmite_ruins",       false },
    { "meridian city",        "Meridian City, Igliak",            "tod_meridian_city",        false },
    { "fastoon_return",       "Return to Fastoon",                "tod_fastoon_return",       false },
};
constexpr int kNumLevels = (int)(sizeof kLevels / sizeof kLevels[0]);

/* Index in kLevels of the loaded level; -1 not a known level (or "level_transitions", the
 * loading level between planets), -2 guest memory not readable yet, -3 no level loaded. */
int read_level()
{
    if (!vm_base) return -2;
    const uint8_t* p = vm_base + kLevelPathAddr;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(p, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
        (const uint8_t*)mbi.BaseAddress + mbi.RegionSize < p + 48)
        return -2;
    char buf[48];
    memcpy(buf, p, 47);
    buf[47] = 0;
    if (!buf[0]) return -3;                              /* nothing loaded yet: boot / main menu */
    for (int i = 0; i < kNumLevels; i++) {
        const size_t n = strlen(kLevels[i].folder);
        if (!strncmp(buf, kLevels[i].folder, n) && !strcmp(buf + n, kLevelPathSuffix)) return i;
    }
    return -1;
}

}  // namespace

presence::Status tod_discord_status()
{
    /* The buffer still names the last level after "quit to main menu": the menu bar tells.
     * The menu ends when a hero is there again or another level loads. */
    static bool menu = false;
    static int menu_level = -3, last = -3;
    const int now = read_level();
    int n = 0; float x = 0, y = 0;
    if (tod_fe_quit_state(&n, &x, &y) != 0) { menu = true; menu_level = now; }
    else if (menu && (now != menu_level || (now >= 0 && tod_hero_handle() != 0))) menu = false;
    if (now >= 0) last = now;

    presence::Status s;
    if (menu || now == -3) { s.doing = "In the main menu"; return s; }
    if (now == -2 || last < 0) { s.doing = "Starting up"; return s; }
    const Level& L = kLevels[last];                      /* between two planets: the last one stays */
    s.place = L.shown; s.image = L.art;
    s.badge = L.space ? "aphelion" : "ratchet";
    s.badge_text = L.space ? "Aphelion" : "Ratchet";
    s.doing = L.space ? "Flying Aphelion" : "Playing as Ratchet";
    return s;
}

/* 1 while no level has been loaded since boot (the buffer is still empty: boot and first main menu).
 * Any thread; the overlay's version tag shows only then. After a level has loaded it stays 0, also back in the menu. */
extern "C" int tod_no_level_yet(void)
{
    static bool loaded = false;
    if (loaded) return 0;
    const int now = read_level();
    if (now == -3 || now == -2) return 1;
    loaded = true;
    return 0;
}

#else

presence::Status tod_discord_status() { return {}; }
extern "C" int tod_no_level_yet(void) { return 1; }

#endif
