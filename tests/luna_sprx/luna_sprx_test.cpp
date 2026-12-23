/* Tests LunaSDK mods in their PS3 form (game/luna_sprx.cpp and what it uses)
 * against a fake game: no game data. Built and run by run.sh.
 *
 *   luna_sprx_test.exe <folder with hello.sprx, compute_*.prx, sdk_mod.prx>
 */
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
#include "luna_prx.h"

extern "C" void racit_luna_init(const racit_api* api, racit_mod* owner, const LunaEngine* engine);
extern "C" int racit_luna_load_sprx(racit_mod* rm, const char* id, const char* dir, const char* path);
extern "C" { typedef void (*Emit)(void* u, const char* name, uint64_t v); void compute(Emit emit, void* u, uint64_t seed); }

static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

/* ---- the fake game: 4 GB of guest memory, committed on the first touch ------------ */
static uint8_t* g_base;
static std::string g_log, g_trace;
static racit_api g_api;
static std::map<uint32_t, racit_func> g_impl, g_installed;
static racit_func g_pending;
constexpr uint32_t kSizeOf = 0x003DF530u, kSizeOfOpd = 0x00CF4FE8u, kUpdate = 0x00669740u;   /* luna_symbols.inc */
static uint32_t g_hero, g_hero_opd;

static LONG WINAPI commit(EXCEPTION_POINTERS* e)
{
    const ULONG_PTR a = e->ExceptionRecord->ExceptionInformation[1], b = (ULONG_PTR)g_base;
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || a < b || a >= b + 0x100000000ull) return EXCEPTION_CONTINUE_SEARCH;
    return VirtualAlloc((void*)(a & ~(ULONG_PTR)0xFFFF), 0x10000, MEM_COMMIT, PAGE_READWRITE) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
static void w32(uint32_t a, uint32_t v) { for (int i = 0; i < 4; i++) g_base[a + i] = (uint8_t)(v >> (24 - 8 * i)); }
static uint32_t r32(uint32_t a) { return (uint32_t)g_base[a] << 24 | g_base[a + 1] << 16 | g_base[a + 2] << 8 | g_base[a + 3]; }
static float rf(uint32_t a) { uint32_t u = r32(a); float f; memcpy(&f, &u, 4); return f; }

/* A game function: uses its frame, and changes every register it may. */
static void clobber(racit_ppu* c)
{
    for (int i : { 0, 4, 5, 6, 7, 8, 9, 10, 11, 12 }) c->gpr[i] = 0xDEADDEADDEADDEADull;
    for (int i = 0; i < 14; i++) if (i != 1) c->fpr[i] = -12345.0;
    for (int i = 0; i < 20; i++) memset(c->vr[i].b, 0xEE, 16);
    c->ctr = 0xBAD; c->lr = 0xBAD; c->xer = ~0u; c->cr = (c->cr & 0x00FFF000u) | 0xAA000AAAu;
    CHECK(c->gpr[2] == 0x00D349C8u);
    CHECK((c->gpr[1] & 15) == 0);
}
static void size_of_tail(racit_ppu* c) { g_trace += "tail;"; c->gpr[3] = c->gpr[3] * 2; clobber(c); }
/* Its last call is left pending, as recompiled functions may do. */
static void size_of(racit_ppu* c) { g_trace += "sizeof(" + std::to_string((uint32_t)c->gpr[3]) + ");"; g_pending = size_of_tail; }
static void hero_get(racit_ppu* c) { g_trace += "hero(" + std::to_string((uint32_t)c->gpr[3]) + ");"; c->gpr[3] = 0x00900000u; clobber(c); }
static void update(racit_ppu* c) { g_trace += "update;"; c->gpr[3] = 0x77; clobber(c); }

static void drain(racit_ppu* c) { while (g_pending) { racit_func f = g_pending; g_pending = nullptr; f(c); } }
static void log_(racit_mod*, const char* fmt, ...)
{
    char b[600]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    g_log += b; g_log += '\n';
}
static int hook(racit_mod*, uint32_t a, racit_func fn, racit_func* original)
{
    auto it = g_impl.find(a);
    if (it == g_impl.end()) return -1;
    *original = it->second; g_installed[a] = fn; return 0;
}
static racit_func find(uint32_t a) { auto it = g_impl.find(a); return it == g_impl.end() ? nullptr : it->second; }
static racit_func entry(uint32_t a) { auto it = g_installed.find(a); return it != g_installed.end() ? it->second : find(a); }
static int valid(uint32_t, uint32_t) { return 1; }
static uint32_t alloc(uint32_t n)
{
    static uint32_t next = 0xE8000000u;
    n = (n + 0xFFFF) & ~0xFFFFu;
    if (!VirtualAlloc(g_base + next, n, MEM_COMMIT, PAGE_READWRITE)) return 0;
    next += n; return next - n;
}
static bool logged(const std::string& s) { if (g_log.find(s) != std::string::npos) return true; std::printf("not in the log: %s\n%s", s.c_str(), g_log.c_str()); return false; }

/* A game thread calls `code`; what it may count on afterwards is checked. */
static uint64_t game_call(uint32_t code, uint64_t arg)
{
    static racit_ppu c;
    memset(&c, 0, sizeof c);
    for (int i = 14; i < 32; i++) { c.gpr[i] = 0x1111111100000000ull + i; c.fpr[i] = i * 1.5; }
    for (int i = 20; i < 32; i++) memset(c.vr[i].b, i, 16);
    c.gpr[1] = 0x00800000u; c.gpr[2] = 0x00D349C8u; c.gpr[3] = arg; c.gpr[4] = 1; c.cr = 0x00123000u; c.vscr = 0x10000;
    entry(code)(&c); drain(&c);
    for (int i = 14; i < 32; i++) { CHECK(c.gpr[i] == 0x1111111100000000ull + i); CHECK(c.fpr[i] == i * 1.5); }
    for (int i = 20; i < 32; i++) for (int k = 0; k < 16; k++) CHECK(c.vr[i].b[k] == i);
    CHECK(c.gpr[1] == 0x00800000u && c.gpr[2] == 0x00D349C8u && (c.cr & 0x00FFF000u) == 0x00123000u);
    return c.gpr[3];
}
static void emit(void* u, const char* name, uint64_t v) { char b[80]; snprintf(b, sizeof b, "%s=%016llx\n", name, (unsigned long long)v); *(std::string*)u += b; }

int main(int argc, char** argv)
{
    const std::string dir = argc > 1 ? argv[1] : ".";
    g_base = (uint8_t*)VirtualAlloc(nullptr, 0x100010000ull, MEM_RESERVE, PAGE_READWRITE);
    AddVectoredExceptionHandler(1, commit);
    /* Class_SizeOf, GameStates_Update and Hero_Get where luna_symbols.inc has them. */
    if (argc > 4) { g_hero = strtoul(argv[2], 0, 16); g_hero_opd = strtoul(argv[3], 0, 16); w32(g_hero, strtoul(argv[4], 0, 16)); }
    w32(kSizeOf, 0xF821FF81u); w32(kUpdate, 0xF821FF71u);
    w32(kSizeOfOpd, kSizeOf); w32(kSizeOfOpd + 4, 0x00D349C8u); w32(g_hero_opd, g_hero); w32(g_hero_opd + 4, 0x00D349C8u);
    g_impl = { { kSizeOf, size_of }, { kUpdate, update }, { g_hero, hero_get } };
    g_api.api_version = RACIT_API_VERSION; g_api.size = sizeof g_api; g_api.game_version = "test";
    g_api.log = log_; g_api.hook = hook; g_api.find_function = find; g_api.guest_base = g_base; g_api.guest_valid = valid;
    const LunaEngine engine = { entry, drain, alloc, nullptr };
    racit_mod* const me = (racit_mod*)&g_api;
    racit_luna_init(&g_api, me, &engine);

    /* LunaSDK's own .sprx, made by its real toolchain (tests/host/fixtures). */
    CHECK(racit_luna_load_sprx(me, "hello", dir.c_str(), (dir + "/hello.sprx").c_str()) == 0);
    CHECK(logged("[LunaSDK] hello from a GCC-built PRX"));

    /* The same C on the PC and in the interpreter. */
    std::string want;
    compute(emit, &want, 0x1234567); compute(emit, &want, 0xFEDCBA9876543ull);
    int variants = 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "/compute_*.prx").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) do {
        g_log.clear();
        CHECK(racit_luna_load_sprx(me, fd.cFileName, dir.c_str(), (dir + "/" + fd.cFileName).c_str()) == 0);
        std::string got = g_log;
        size_t p = got.find("ints=");
        got = p == std::string::npos ? "" : got.substr(p);
        if (got != want) { failures++; std::printf("FAIL %s: the values differ\n--- PC\n%s--- interpreter\n%s", fd.cFileName, want.c_str(), got.empty() ? g_log.c_str() : got.c_str()); }
        variants++;
    } while (FindNextFileA(h, &fd));
    CHECK(variants >= 5);

    /* A mod on LunaSDK's C++ API. */
    char tmp[MAX_PATH]; GetTempPathA(MAX_PATH, tmp);
    const std::string root = std::string(tmp) + "luna_sprx_test", mod = root + "/mods/me.sdk";
    for (const std::string& d : { root, root + "/mods", mod }) CreateDirectoryA(d.c_str(), nullptr);
    auto put = [](const std::string& p, const char* s) { FILE* f = fopen(p.c_str(), "wb"); fputs(s, f); fclose(f); };
    put(mod + "/mod.json", "{ \"name\": \"SDK test\", \"guid\": \"me.sdk\", \"author\": \"us\", \"version\": \"1.0.0\", \"module\": \"sdk_mod.prx\" }");
    put(mod + "/table.json", "{ \"n\": 42, \"x\": 0.25 }");
    CopyFileA((dir + "/sdk_mod.prx").c_str(), (mod + "/sdk_mod.prx").c_str(), FALSE);
    g_log.clear();
    CHECK(racit_luna_load_sprx(me, "me.sdk", mod.c_str(), (mod + "/sdk_mod.prx").c_str()) == 0);
    CHECK(logged("game acit BCUS98124"));
    CHECK(logged("guid me.sdk"));
    CHECK(logged("SDK test by us, folder me.sdk, lang '', state 0"));
    CHECK(logged("level at 0xEF7C90"));
    CHECK(logged("lives 3"));
    CHECK(logged("n 42, x 0.25"));
    CHECK(logged("bad json -10 at 1:7 expected ':'"));
    CHECK(logged("entry table.json 0") && logged("entries 3"));
    CHECK(logged("before the game runs: it gets 0") && logged("hero 0x0\n"));

    /* Its hooks, from a game thread. The game function's pending last call is
     * part of it: 2 * argument, then the mod's change. */
    g_trace.clear();
    CHECK(game_call(kSizeOf, 5) == 11);
    CHECK(g_trace == "sizeof(5);tail;");
    CHECK(game_call(kSizeOf, 100) == 7);
    CHECK(g_trace == "sizeof(5);tail;");
    CHECK(game_call(kSizeOf, 200) == 1402);
    CHECK(game_call(kSizeOf, 300) == 601 + 0x10000);
    g_trace.clear();
    CHECK(game_call(g_hero, 2) == 0x00900000u && g_trace == "hero(3);");
    CHECK(game_call(g_hero, 9) == 0 && g_trace == "hero(3);");

    /* Frames: a call of the game from a hook, a game object by reference; on the
     * third the mod's own bug stops the mod, and the game goes on without it. */
    w32(0x00900000, 9); w32(0x00900004, 0x42C80000 /* 100.0f */); w32(0x00900008, 0x00010000);
    g_log.clear(); g_trace.clear();
    CHECK(game_call(kUpdate, 1) == 0x77);
    CHECK(g_trace == "update;sizeof(5);tail;");
    CHECK(logged("frame 1 size 11 hp 51"));
    CHECK(rf(0x00900004) == 51.0f && r32(0x00900008) >> 16 == 10);
    game_call(kUpdate, 1);
    CHECK(rf(0x00900004) == 26.5f && r32(0x00900008) >> 16 == 19);
    CHECK(game_call(kUpdate, 1) == 0x77);
    CHECK(logged("the mod is stopped: bad address"));
    g_log.clear();
    CHECK(game_call(kUpdate, 1) == 0x77 && game_call(kSizeOf, 5) == 10 && g_log.empty());

    /* Damaged and foreign files: a reason, no crash. */
    std::vector<uint8_t> f; { FILE* x = fopen((dir + "/hello.sprx").c_str(), "rb"); int ch; while ((ch = fgetc(x)) != EOF) f.push_back((uint8_t)ch); fclose(x); }
    LunaPrx out; std::string error;
    auto scratch = [](uint32_t n) -> uint32_t { memset(g_base + 0xF0000000u, 0, (n + 0xFFFF) & ~0xFFFFu); return 0xF0000000u; };
    CHECK(luna_prx_load(f.data(), f.size(), g_base, scratch, &out, &error));
    for (size_t n = 0; n < f.size(); n += 7) { error.clear(); if (!luna_prx_load(f.data(), n, g_base, scratch, &out, &error)) CHECK(!error.empty()); }
    uint32_t s = 1;
    for (int i = 0; i < 200000; i++) {
        std::vector<uint8_t> d = f;
        for (int k = 0; k < 1 + i % 4; k++) { s = s * 1664525 + 1013904223; const size_t at = (s >> 8) % d.size(); s = s * 1664525 + 1013904223; d[at] = (uint8_t)(s >> 16); }
        luna_prx_load(d.data(), d.size(), g_base, scratch, &out, &error);
    }

    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("luna_sprx: all checks passed (%d compiled variants)\n", variants);
    return failures ? 1 : 0;
}
