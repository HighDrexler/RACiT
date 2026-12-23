/* Unit test for game/luna_compat.cpp (LunaSDK's loader API on RACiT hooks)
 * against a fake game: needs no game data. Windows (the file API is).
 *   zig c++ -target x86_64-windows-gnu -std=c++20 -Igame -Itools/ps3recomp/runtime/ppu tests/luna_compat_test.cpp game/luna_compat.cpp game/luna_sprx.cpp game/luna_prx.cpp game/luna_ppu.cpp -o luna_compat_test.exe
 * The chain cases are LunaSDK's own (tests/host/loader_core/test_hook.cpp):
 * call_original runs the rest of the chain once; skip stops only the game
 * function. */
#include <windows.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "racit_mod.h"
#include "luna_host.h"
#include "luna/racit_luna.h"

extern "C" void racit_luna_init(const racit_api* api, racit_mod* owner, const LunaEngine* engine);
extern "C" int racit_luna_load(racit_mod* rm, const char* id, const char* dll_dir, void* module_start);

static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

/* ---- the fake game --------------------------------------------------------------- */
constexpr uint32_t kSizeOf = 0x003DF530u, kSizeOfOpd = 0x00CF4FE8u;   /* Class_SizeOf, as in luna_symbols.inc */
constexpr uint32_t kUpdate = 0x00669740u;                             /* GameStates_Update */
static std::vector<uint8_t> g_mem(0x1000000);
static std::map<uint32_t, racit_func> g_impl, g_installed;
static std::string g_trace;
static racit_api g_api;

static void wr32(uint32_t a, uint32_t v) { for (int i = 0; i < 4; i++) g_mem[a + i] = (uint8_t)(v >> (24 - 8 * i)); }

static void size_of(racit_ppu* c) { g_trace += "orig;"; c->gpr[3] = c->gpr[3] * 2; c->gpr[5] = 0xDEAD; }
static void update(racit_ppu* c) { g_trace += "update;"; c->gpr[3] = 0; }

static void fake_log(racit_mod*, const char* fmt, ...)
{
    va_list ap; va_start(ap, fmt); std::vprintf(fmt, ap); va_end(ap); std::printf("\n");
}
static int fake_hook(racit_mod*, uint32_t a, racit_func fn, racit_func* original)
{
    auto it = g_impl.find(a);
    if (it == g_impl.end()) return -1;
    *original = it->second;
    g_installed[a] = fn;
    return 0;
}
static racit_func fake_find(uint32_t a) { auto it = g_impl.find(a); return it == g_impl.end() ? nullptr : it->second; }
static racit_func fake_entry(uint32_t a)
{
    auto it = g_installed.find(a);
    return it != g_installed.end() ? it->second : fake_find(a);
}
static void fake_drain(racit_ppu*) {}
static int fake_valid(uint32_t a, uint32_t n) { return (uint64_t)a + n <= g_mem.size(); }

/* A game call of `code`, as the recompiled caller makes it. */
static uint64_t game_call(uint32_t code, racit_ppu& c) { fake_entry(code)(&c); return c.gpr[3]; }

/* ---- the mod --------------------------------------------------------------------- */
static const LunaApi* L;
static LunaMod* M;
static const LunaRacit* X;
static int fake_start(uint64_t, void* argp)
{
    auto* s = (const LunaStartRacit*)argp;
    if (s->start.magic != LUNA_START_MAGIC || s->start.size < sizeof(LunaStartRacit)) return -1;
    L = s->start.api; M = s->start.mod; X = s->racit;
    return 0;
}

static int g_mode;   /* what prefix A does */
static void pre_a(LunaHookContext* c, void*)
{
    g_trace += "A;";
    if (g_mode == 1) { L->call_original(c); g_trace += "A-after=" + std::to_string(c->ret) + ";"; L->call_original(c); }
    if (g_mode == 2) { c->skip_original = 1; c->ret = 42; }
    if (g_mode == 3) c->gpr[0] = 100;   /* changes the argument */
}
static void pre_b(LunaHookContext*, void*) { g_trace += "B;"; }
static void pre_c(LunaHookContext*, void* user) { g_trace += (const char*)user; }
static void post_p(LunaHookContext* c, void*) { g_trace += "P;"; c->ret += 1; }

static int32_t g_inner_rc;
static uint64_t g_inner_ret;
static void on_frame(LunaHookContext*, void*)
{
    LunaHookContext a{};
    a.gpr[0] = 7;
    g_inner_rc = X->call(M, kSizeOfOpd, &a);   /* by descriptor, as LunaSDK resolves */
    g_inner_ret = a.ret;
}

static std::string read_file(const std::string& p)
{
    FILE* f = std::fopen(p.c_str(), "rb"); if (!f) return "";
    std::string s; char b[256]; size_t n;
    while ((n = std::fread(b, 1, sizeof b, f))) s.append(b, n);
    std::fclose(f); return s;
}

int main()
{
    wr32(kSizeOf, 0xF821FF81u);
    wr32(kUpdate, 0xF821FF71u);
    wr32(kSizeOfOpd, kSizeOf); wr32(kSizeOfOpd + 4, 0x00D349C8u);
    g_impl[kSizeOf] = size_of;
    g_impl[kUpdate] = update;
    g_api.api_version = RACIT_API_VERSION; g_api.size = sizeof g_api; g_api.game_version = "test";
    g_api.log = fake_log; g_api.hook = fake_hook; g_api.find_function = fake_find;
    g_api.guest_base = g_mem.data(); g_api.guest_valid = fake_valid;

    /* A mod folder: <tmp>/luna_test/mods/me.test/bin/x.dll, with its mod.json. */
    char tmp[MAX_PATH]; GetTempPathA(MAX_PATH, tmp);
    const std::string root = std::string(tmp) + "luna_compat_test";
    const std::string moddir = root + "/mods/me.test";
    CreateDirectoryA(root.c_str(), NULL); CreateDirectoryA((root + "/mods").c_str(), NULL);
    CreateDirectoryA(moddir.c_str(), NULL); CreateDirectoryA((moddir + "/bin").c_str(), NULL);
    FILE* mj = std::fopen((moddir + "/mod.json").c_str(), "wb");
    std::fputs("{ // a LunaSDK manifest\n \"name\": \"Test\", \"guid\": \"me.test\", \"version\": \"1.0.0\", \"api\": 2,\n"
               " \"games\": [\"NPUA80966\",], }\n", mj);
    std::fclose(mj);

    const LunaEngine engine = { fake_entry, fake_drain, nullptr, nullptr };
    racit_luna_init(&g_api, (racit_mod*)&g_api, &engine);
    CHECK(racit_luna_load((racit_mod*)&g_api, "me.test", (moddir + "/bin").c_str(), (void*)fake_start) == 0);
    CHECK(L && M && X);
    if (!L) return 1;
    CHECK(L->size == sizeof(LunaApi) && L->api_version == 3);
    CHECK(std::string(L->mod_guid(M)) == "me.test");
    CHECK(std::string(L->game->title_id) == "BCUS98124");
    CHECK(X->guest_base == g_mem.data());

    /* Names. */
    CHECK(L->resolve(M, "Class_SizeOf") == kSizeOfOpd);
    CHECK(L->resolve(M, "Hero_Get") == 0);              /* in the table, but its code is not in this fake game */
    CHECK(L->resolve(M, "No_Such_Function") == 0);
    CHECK(L->resolve_global(M, "Level_Current") == 0x00EF7C90u);
    CHECK(L->resolve_global(M, "Game_Clocks") == 0);
    CHECK(L->hook_function(M, "No_Such_Function", pre_b, nullptr, nullptr, 0, nullptr) == LUNA_E_NO_SYMBOL);
    CHECK(L->hook_function(M, "Hero_Get", pre_b, nullptr, nullptr, 0, nullptr) == LUNA_E_NO_SYMBOL);
    CHECK(L->hook_function(M, "Class_SizeOf", nullptr, nullptr, nullptr, 0, nullptr) == LUNA_E_ARGS);
    CHECK(L->hook_vtable(M, 0x5A3, 1, pre_b, nullptr, nullptr, 0, nullptr) == LUNA_E_NO_VTABLE);
    CHECK(L->hook_address(M, kSizeOf, pre_b, nullptr, nullptr, 0, nullptr) == LUNA_E_UNSAFE);
    char bytes[4] = { 1, 2, 3, 4 };
    CHECK(L->write_memory(M, 0x100, bytes, 4) == LUNA_E_UNSAFE);

    /* Chain order: priority, then installation order; postfixes last. */
    LunaHook *ha, *hb, *hc, *hp;
    CHECK(L->hook_function(M, "Class_SizeOf", pre_a, nullptr, nullptr, 0, &ha) == LUNA_OK);
    CHECK(L->hook_function(M, "Class_SizeOf", pre_b, nullptr, nullptr, 0, &hb) == LUNA_OK);
    CHECK(L->hook_function(M, "Class_SizeOf", pre_c, nullptr, (void*)"C;", -1, &hc) == LUNA_OK);
    CHECK(L->hook_function(M, "Class_SizeOf", nullptr, post_p, nullptr, 0, &hp) == LUNA_OK);
    racit_ppu c{};
    c.gpr[3] = 5; c.gpr[2] = 0x00D349C8u;
    g_mode = 0; g_trace.clear();
    CHECK(game_call(kSizeOf, c) == 11);
    CHECK(g_trace == "C;A;B;orig;P;");

    /* call_original from A runs B and the game function once, and the walk stops. */
    g_mode = 1; g_trace.clear(); c.gpr[3] = 5;
    CHECK(game_call(kSizeOf, c) == 11);
    CHECK(g_trace == "C;A;B;orig;A-after=10;P;");

    /* skip_original: the game function does not run; the later prefixes do. */
    g_mode = 2; g_trace.clear(); c.gpr[3] = 5;
    CHECK(game_call(kSizeOf, c) == 43);
    CHECK(g_trace == "C;A;B;P;");

    /* A prefix's change of an argument reaches the game function. */
    g_mode = 3; g_trace.clear(); c.gpr[3] = 5;
    CHECK(game_call(kSizeOf, c) == 201);

    /* Unhooked: out of the chain. */
    CHECK(L->unhook(hb) == LUNA_OK);
    CHECK(L->unhook(hb) == LUNA_E_ARGS);
    g_mode = 0; g_trace.clear(); c.gpr[3] = 5;
    game_call(kSizeOf, c);
    CHECK(g_trace == "C;A;orig;P;");

    /* Calling a game function from a hook on the game thread (LUNA_ON_FRAME is a
     * postfix of GameStates_Update): it runs through its hooks, and the
     * caller's registers come back as they were. */
    LunaHookContext outside{};
    CHECK(X->call(M, kSizeOf, &outside) == LUNA_E_ARGS);   /* not in a hook */
    CHECK(L->hook_function(M, "GameStates_Update", nullptr, on_frame, nullptr, 0, nullptr) == LUNA_OK);
    racit_ppu u{};
    u.gpr[1] = 0x00800000u; u.gpr[2] = 0x00D349C8u; u.gpr[3] = 0x1234; u.gpr[4] = 1; u.gpr[5] = 0x55;
    g_trace.clear();
    game_call(kUpdate, u);
    CHECK(g_inner_rc == LUNA_OK);
    CHECK(g_inner_ret == 15);                  /* (7 * 2) + 1 from the postfix */
    CHECK(g_trace == "update;C;A;orig;P;");
    CHECK(u.gpr[1] == 0x00800000u && u.gpr[4] == 1 && u.gpr[5] == 0x55);
    uint64_t chain = 0; for (int i = 0; i < 8; i++) chain = chain << 8 | g_mem[0x00800000u - 0x200 + i];
    CHECK(chain == 0x00800000u);               /* the back chain of the call's frame */

    /* JSON: LunaSDK's nodes, comments and trailing commas. */
    char doc[] = "/* c */ {\"a\": [1, 2.5, \"x\\u00e9\\n\", true, null,], // x\n \"b\": {\"k\": -3},}";
    LunaJsonNode n[32]; LunaJsonError e;
    const int32_t cnt = L->json_parse(doc, (uint32_t)strlen(doc), n, 32, &e);
    CHECK(cnt == 9);
    if (cnt == 9) {
        CHECK(n[0].type == LUNA_JSON_OBJECT && n[0].count == 2);
        const LunaJsonNode& a = n[n[0].first];
        CHECK(a.type == LUNA_JSON_ARRAY && a.count == 5 && std::string(a.key, a.key_size) == "a");
        const LunaJsonNode& i1 = n[a.first];
        CHECK(i1.type == LUNA_JSON_INT && i1.integer == 1);
        const LunaJsonNode& f = n[i1.next];
        CHECK(f.type == LUNA_JSON_FLOAT && f.number == 2.5);
        const LunaJsonNode& s = n[f.next];
        CHECK(s.type == LUNA_JSON_STRING && std::string(s.text, s.text_size) == "x\xC3\xA9\n");
        const LunaJsonNode& b = n[a.next];
        CHECK(b.type == LUNA_JSON_OBJECT && n[b.first].integer == -3 && b.next == -1);
    }
    char bad[] = "{\n  \"a\": tru }";
    CHECK(L->json_parse(bad, (uint32_t)strlen(bad), n, 32, &e) == LUNA_E_JSON && e.line == 2 && e.message);
    char big[] = "[1,2,3,4,5]";
    CHECK(L->json_parse(big, (uint32_t)strlen(big), n, 3, &e) == LUNA_E_TOO_LARGE);

    /* Files: under the mod's folder (above bin/) and modconfigs/ beside mods/. */
    CHECK(L->file_write(M, LUNA_ROOT_CONFIG, "me.test/settings.cfg", "v=1", 3) == LUNA_OK);
    CHECK(read_file(root + "/modconfigs/me.test/settings.cfg") == "v=1");
    char buf[64]; uint32_t got = 0;
    CHECK(L->file_read(M, LUNA_ROOT_MOD, "mod.json", buf, sizeof buf, &got) == LUNA_E_TOO_LARGE && got > 64);
    CHECK(L->file_read(M, LUNA_ROOT_CONFIG, "me.test/settings.cfg", buf, sizeof buf, &got) == LUNA_OK && got == 3);
    CHECK(L->file_read(M, LUNA_ROOT_MOD, "../x", buf, sizeof buf, &got) == LUNA_E_PATH);
    CHECK(L->file_read(M, LUNA_ROOT_MOD, "/abs", buf, sizeof buf, &got) == LUNA_E_PATH);
    CHECK(L->file_read(M, LUNA_ROOT_MOD, "a\\b", buf, sizeof buf, &got) == LUNA_E_PATH);
    CHECK(L->file_read(M, LUNA_ROOT_MOD, "missing.txt", buf, sizeof buf, &got) == LUNA_E_IO);
    std::string listed;
    CHECK(L->file_list(M, LUNA_ROOT_MOD, "", [](const char* nm, int32_t dir, void* u) {
        *(std::string*)u += std::string(nm) + (dir ? "/;" : ";"); }, &listed) == LUNA_OK);
    CHECK(listed.find("mod.json;") != std::string::npos && listed.find("bin/;") != std::string::npos);

    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("luna_compat: all checks passed\n");
    return failures ? 1 : 0;
}
