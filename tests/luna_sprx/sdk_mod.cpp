// A mod on LunaSDK's C++ API, as a mod author writes one, for luna_sprx_test.cpp.
#define LUNA_ALLOW_NAMED
#include <luna/games/acit/functions.h>
#include <luna/games/acit/game.h>
#include <luna/luna.h>

using namespace Luna::Games::ACIT;
using namespace Luna::Games::ACIT::Functions;

// An object of the game, big-endian in its memory: used by reference.
struct Thing { std::uint32_t id; float hp; std::uint16_t count; };

LUNA_HOOK(Class_SizeOf, std::uint32_t, (std::uint32_t c)) {
    if (c == 100) return 7;                       // the game function does not run
    if (c == 200) return original(c + 1) + 1000;  // around it, with another argument
    return original(c) + 1;
}
LUNA_PREFIX(Hero_Get, (std::uint32_t & player)) {
    if (player > 3) return Luna::Skip(Luna::Ptr32<IGGGameObjectUpdate>{});
    player += 1;
    return Luna::Continue;
}
LUNA_POSTFIX_PRIO(Class_SizeOf, 5, (std::uint32_t c), std::uint32_t& result) {
    if (c == 300) result += 0x10000;
}

static void entry(const char* name, std::int32_t folder, void* user) {
    ++*static_cast<int*>(user);
    Luna::Log("entry %s %d", name, folder);
}

LUNA_ON_FRAME() {
    static int frame = 0;
    ++frame;
    // A game function from a hook, through its own hooks, and a game object by reference.
    const std::uint32_t size = Luna::Call<Class_SizeOf>(5u);
    auto* t = reinterpret_cast<Thing*>(static_cast<std::uintptr_t>(0x00900000));
    float& hp = t->hp;
    hp = hp * 0.5f + 1.0f;
    t->count = static_cast<std::uint16_t>(t->count + t->id);
    Luna::Log("frame %d size %u hp %f", frame, size, static_cast<double>(hp));
    if (frame == 3) *reinterpret_cast<volatile int*>(8) = 1;   // a mod's bug: a null pointer
}

void Luna::OnLoad() {
    Luna::Log("game %s %s", Luna::GameInfo().game, Luna::GameInfo().title_id);
    Luna::Log("mods %u guid %s", Luna::Api().mod_count(), Luna::Api().mod_guid(Luna::Self()));
    LunaModInfo info;
    if (Luna::Api().mod_info(Luna::Api().mod_count() - 1, &info) == LUNA_OK) Luna::Log("mod %s by %s, folder %s, lang '%s', state %d", info.name, info.author, info.folder, info.lang, info.state);
    Luna::Log("level at %x", Luna::Api().resolve_global(Luna::Self(), "Level_Current"));

    auto lives = Luna::ConfigManager::InitConfig().Bind("lives", 3, "Extra lives");
    Luna::Log("lives %d", static_cast<int>(lives));

    char text[256];
    if (Luna::Files::ReadText("table.json", text, sizeof text) == LUNA_OK) {
        Luna::Json::Document<16> doc;
        if (doc.Parse(text)) Luna::Log("n %d, x %f", static_cast<int>(doc.Root().Get("n").AsInt()), doc.Root().Get("x").AsFloat());
        char bad[] = "{ \"a\" 1 }";
        LunaJsonError e;
        LunaJsonNode nodes[4];
        const int rc = Luna::Api().json_parse(bad, sizeof bad - 1, nodes, 4, &e);
        Luna::Log("bad json %d at %u:%u %s", rc, e.line, e.column, e.message);
    }
    int n = 0;
    Luna::Api().file_list(Luna::Self(), LUNA_ROOT_MOD, "", entry, &n);
    Luna::Log("entries %d", n);
    Luna::Log("hero %x", Luna::Call<Hero_Get>(0u).address());   // before the game runs: 0
}
