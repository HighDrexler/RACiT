/*
 * Code mods: the DLLs of the enabled mods, loaded before the game's first
 * instruction, and the hooks they put on recompiled game functions.
 * The API mods see is game/racit_mod.h; how to write one, docs/MODDING.md.
 *
 * The launcher lists them in RACACIT_CODE_MODS, highest priority first:
 *     id|C:/.../mods/id/my_mod.dll;id2|...
 * (RACACIT_CODE_MODS_OFF=1, the launcher's safe mode, loads none.)
 *
 * Hooks. Every lifted function is built with -fpatchable-function-entry=16,14
 * (CMakeLists.txt): 14 bytes of nop before its entry and a 2-byte nop at it,
 * 16-aligned from the first pad byte. A hook turns them into
 *     pad+0   dq   target            (8-aligned: retargeted by one atomic store)
 *     pad+8   jmp  [rip-14]          (FF 25 F2 FF FF FF)
 *     entry   jmp  short pad+8       (EB F8)
 * and the code after the entry's 2 bytes is the game's own function, which is
 * what the innermost hook calls as its original. Chains: the newest hook is
 * the target; it is handed the previous target as its original.
 *
 * The lifted code hands a function only the registers it reads and takes back
 * only those it changes (the register pass; its table is ppu_fn_regs). A hook may
 * change more: it calls other game functions. So the target is a small stub that
 * goes through hook_guard, which puts the registers the function itself leaves
 * alone back after the hooks have run.
 *
 * LunaSDK mods (github.com/VELD-Dev/LunaSDK) are PS3 modules (.sprx), or DLLs
 * that export module_start instead of racit_mod_init: luna_compat.cpp gives
 * them LunaSDK's loader API on top of these hooks.
 */
#ifdef _WIN32
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include <mutex>
#include <unordered_map>
#include <cstddef>

#include "ppu_recomp.h"
#include "racit_mod.h"
#include "luna_host.h"

extern uint8_t* vm_base;
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);   /* ppu_loader.cpp: a tail call left for the caller */
uint32_t racit_current_level();   /* discord_rpc.cpp */
extern "C" void racit_luna_init(const racit_api* api, racit_mod* owner, const LunaEngine* engine);   /* luna_compat.cpp */
extern "C" int racit_luna_load(racit_mod* rm, const char* id, const char* dll_dir, void* module_start);
extern "C" int racit_luna_load_sprx(racit_mod* rm, const char* id, const char* dir, const char* path);
extern "C" int racit_luna_crash_note(char* buf, int cap);
/* Per function_table entry, from the register pass: bits 0-37 the volatile
 * registers a call may change in ctx (r0-r12, f0-f13, cr0-cr7, CA, the rest of
 * XER, CTR), bits 38-58 the arguments a call hands over (r3-r10, f1-f13). Absent
 * in a build of the plain lift, where every call hands over everything. */
extern "C" const uint64_t ppu_fn_regs[] __attribute__((weak));

static_assert(offsetof(racit_ppu, fpr) == offsetof(ppu_context, fpr), "racit_ppu layout");
static_assert(offsetof(racit_ppu, vr)  == offsetof(ppu_context, vr),  "racit_ppu layout");
static_assert(offsetof(racit_ppu, cr)  == offsetof(ppu_context, cr),  "racit_ppu layout");
static_assert(offsetof(racit_ppu, lr)  == offsetof(ppu_context, lr),  "racit_ppu layout");
static_assert(offsetof(racit_ppu, cia) == offsetof(ppu_context, cia), "racit_ppu layout");

struct racit_mod {
    std::string id, dir, dll;
    HMODULE h = NULL;
    bool alive = false;
};

namespace {

struct Hook { racit_mod* mod; racit_func fn; racit_func prev; };
struct Guard { racit_func top; uint64_t regs; };              /* never freed: a call may be inside it */
struct Site { uint8_t* entry; std::vector<Hook> chain; Guard* guard; void* stub; };   /* chain[0] innermost */

std::mutex g_mu;
std::vector<racit_mod*> g_mods;               /* load order: lowest priority first */
std::unordered_map<uint32_t, Site> g_sites;   /* guest address -> its patch site */
std::unordered_map<uint32_t, racit_func> g_funcs;
struct FrameCb { racit_mod* m; void (*cb)(uint32_t, void*); void* user; };
struct LevelCb { racit_mod* m; void (*cb)(uint32_t, uint32_t, void*); void* user; };
std::vector<FrameCb> g_frame_cbs;
std::vector<LevelCb> g_level_cbs;
uint32_t g_frame = 0, g_level = 0xFFFFFFFFu;
std::string g_game_version = "?";

void build_func_map()
{
    if (!g_funcs.empty()) return;
    g_funcs.reserve((size_t)function_table_count);
    for (uint64_t i = 0; i < function_table_count; i++)
        g_funcs.emplace((uint32_t)function_table[i].addr, (racit_func)function_table[i].func);
}

bool is_nop_pad(const uint8_t* e)
{
    for (int i = -14; i < 0; i++) if (e[i] != 0x90) return false;
    return e[0] == 0x66 && e[1] == 0x90;
}
bool is_our_patch(const uint8_t* e)
{
    static const uint8_t jmp[6] = { 0xFF, 0x25, 0xF2, 0xFF, 0xFF, 0xFF };
    return memcmp(e - 6, jmp, 6) == 0 && e[0] == 0xEB && e[1] == 0xF8;
}

/* Point the site at `target`, or (target == NULL) put the original nops back. */
void write_site(uint8_t* e, void* target)
{
    uint8_t* pad = e - 14;
    DWORD old;
    VirtualProtect(pad, 16, PAGE_EXECUTE_READWRITE, &old);
    if (target) {
        if (!is_our_patch(e)) {
            *(void* volatile*)pad = target;
            static const uint8_t jmp[6] = { 0xFF, 0x25, 0xF2, 0xFF, 0xFF, 0xFF };
            memcpy(pad + 8, jmp, 6);
            *(volatile uint16_t*)e = 0xF8EB;   /* EB F8: the last write, one aligned store */
        } else {
            *(void* volatile*)pad = target;    /* retarget a live chain atomically */
        }
    } else {
        *(volatile uint16_t*)e = 0x9066;       /* 66 90 first: nothing enters the pad after this */
        memset(pad, 0x90, 14);
    }
    VirtualProtect(pad, 16, old, &old);
    FlushInstructionCache(GetCurrentProcess(), pad, 16);
}

void mlog(racit_mod* m, const char* fmt, va_list ap)
{
    char buf[1024];
    vsnprintf(buf, sizeof buf, fmt, ap);
    size_t n = strlen(buf);
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
    fprintf(stderr, "[mod %s] %s%c", m ? m->id.c_str() : "?", buf, 10);
}
void glog(const char* fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    char buf[1024]; vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[mods] %s%c", buf, 10);
}

/* The hooks of one function, with the registers it does not change (g->regs)
 * put back behind them: its callers count on finding those in ctx as they were. */
void hook_guard(ppu_context* ctx, Guard* g)
{
    uint64_t r[13]; double f[14];
    memcpy(r, ctx->gpr, sizeof r); memcpy(f, ctx->fpr, sizeof f);
    const uint32_t cr = ctx->cr, xer = ctx->xer; const uint64_t ctr = ctx->ctr;
    ((racit_func)__atomic_load_n((void**)&g->top, __ATOMIC_ACQUIRE))((racit_ppu*)ctx);
    const uint64_t keep = ~g->regs;
    ctx->gpr[1] = r[1];                 /* the stack pointer comes back from every call */
    for (int i = 0; i < 13; i++) if (keep >> i & 1) ctx->gpr[i] = r[i];
    for (int i = 0; i < 14; i++) if (keep >> (13 + i) & 1) ctx->fpr[i] = f[i];
    uint32_t m = 0;
    for (int i = 0; i < 8; i++) if (keep >> (27 + i) & 1) m |= 0xF0000000u >> (4 * i);
    ctx->cr = (ctx->cr & ~m) | (cr & m);
    m = (keep >> 35 & 1 ? 1u << 29 : 0u) | (keep >> 36 & 1 ? ~(1u << 29) : 0u);
    ctx->xer = (ctx->xer & ~m) | (xer & m);
    if (keep >> 37 & 1) ctx->ctr = ctr;
}

/* mov rdx, g; mov rax, hook_guard; jmp rax -- ctx is already in rcx. */
void* make_stub(Guard* g)
{
    static uint8_t* page; static size_t used;
    if (!page || used + 32 > 0x1000) {
        page = (uint8_t*)VirtualAlloc(NULL, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        used = 0;
        if (!page) return NULL;
    }
    uint8_t* p = page + used; used += 32;
    void* fn = (void*)hook_guard;
    p[0] = 0x48; p[1] = 0xBA; memcpy(p + 2, &g, 8);
    p[10] = 0x48; p[11] = 0xB8; memcpy(p + 12, &fn, 8);
    p[20] = 0xFF; p[21] = 0xE0;
    FlushInstructionCache(GetCurrentProcess(), p, 32);
    return p;
}

/* The arguments a call hands over, for the log: a hook finds only those in ctx. */
std::string arg_names(uint64_t regs)
{
    std::string s;
    for (int i = 0; i < 21; i++)
        if (regs >> (38 + i) & 1) { char b[8]; snprintf(b, sizeof b, " %c%d", i < 8 ? 'r' : 'f', i < 8 ? i + 3 : i - 7); s += b; }
    return s.empty() ? " none" : s;
}

/* The site's newest hook goes live: behind the guard, or straight in a build of the plain lift. */
void point_site(Site& s, racit_func fn)
{
    if (!s.guard) { write_site(s.entry, (void*)fn); return; }
    __atomic_store_n((void**)&s.guard->top, (void*)fn, __ATOMIC_RELEASE);
    if (!is_our_patch(s.entry)) write_site(s.entry, s.stub);
}

/* ---- the API --------------------------------------------------------------- */
void api_log(racit_mod* self, const char* fmt, ...) { va_list ap; va_start(ap, fmt); mlog(self, fmt, ap); va_end(ap); }
const char* api_mod_dir(racit_mod* self) { return self ? self->dir.c_str() : ""; }
const char* api_mod_id(racit_mod* self) { return self ? self->id.c_str() : ""; }
const char* api_setting(racit_mod*, const char* name) { return name ? getenv(name) : NULL; }

racit_func api_find_function(uint32_t a)
{
    auto it = g_funcs.find(a);
    if (it == g_funcs.end()) return NULL;
    return (racit_func)((uint8_t*)(void*)it->second + 2);   /* past the entry's 2-byte nop/patch */
}

int api_hook(racit_mod* self, uint32_t a, racit_func fn, racit_func* original)
{
    if (!self || !fn) return -1;
    std::lock_guard<std::mutex> lk(g_mu);
    auto f = g_funcs.find(a);
    if (f == g_funcs.end()) return -1;
    uint8_t* e = (uint8_t*)(void*)f->second;
    Site& s = g_sites[a];
    if (!s.entry) {
        if (!is_nop_pad(e)) { g_sites.erase(a); glog("%s: 0x%08X has no hook pad -- not hookable in this build", self->id.c_str(), a); return -2; }
        s.entry = e;
        if (ppu_fn_regs) {
            uint64_t i = 0;
            while (i < function_table_count && (uint32_t)function_table[i].addr != a) i++;
            Guard* g = new Guard{ NULL, i < function_table_count ? ppu_fn_regs[i] : 0 };
            s.stub = make_stub(g);
            if (!s.stub) { delete g; g_sites.erase(a); glog("%s: 0x%08X: no memory for the hook", self->id.c_str(), a); return -2; }
            s.guard = g;
        }
    }
    for (auto& h : s.chain) if (h.fn == fn) return -3;
    const racit_func prev = s.chain.empty() ? (racit_func)(void*)(e + 2) : s.chain.back().fn;
    s.chain.push_back({ self, fn, prev });
    if (original) *original = prev;   /* before the site goes live: the hook may run at once */
    point_site(s, fn);
    glog("%s hooks 0x%08X%s%s%s", self->id.c_str(), a, s.chain.size() > 1 ? " (chained)" : "",
         s.guard ? "; its arguments:" : "", s.guard ? arg_names(s.guard->regs).c_str() : "");
    return 0;
}

/* Remove one hook; the hook above it (if any) gets its predecessor as original.
 * A mod that keeps `original` in a static is told about the change only through
 * a re-hook, so removal in the middle of a chain is allowed only at the top or
 * for a mod's own whole set during a failed init (both safe: nothing outside
 * holds the removed hook as its original). */
int unhook_locked(racit_mod* self, uint32_t a, racit_func fn)
{
    auto it = g_sites.find(a);
    if (it == g_sites.end()) return -1;
    Site& s = it->second;
    for (size_t i = 0; i < s.chain.size(); i++) {
        if (s.chain[i].fn != fn || s.chain[i].mod != self) continue;
        if (i + 1 != s.chain.size()) {
            glog("%s: unhook of 0x%08X refused -- another mod's hook wraps it", self->id.c_str(), a);
            return -2;
        }
        s.chain.pop_back();
        if (s.chain.empty()) { write_site(s.entry, NULL); g_sites.erase(it); }
        else point_site(s, s.chain.back().fn);
        return 0;
    }
    return -1;
}
int api_unhook(racit_mod* self, uint32_t a, racit_func fn)
{
    std::lock_guard<std::mutex> lk(g_mu);
    return unhook_locked(self, a, fn);
}

int api_guest_valid(uint32_t addr, uint32_t len)
{
    if (!vm_base || !len) return 0;
    uint64_t a = addr, end = (uint64_t)addr + len;
    if (end > 0x100000000ull) return 0;
    while (a < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(vm_base + a, &mbi, sizeof mbi)) return 0;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
        a = (uint64_t)((uint8_t*)mbi.BaseAddress + mbi.RegionSize - vm_base);
    }
    return 1;
}

int api_on_frame(racit_mod* self, void (*cb)(uint32_t, void*), void* user)
{
    if (!cb) return -1;
    std::lock_guard<std::mutex> lk(g_mu);
    g_frame_cbs.push_back({ self, cb, user });
    return 0;
}
int api_on_level(racit_mod* self, void (*cb)(uint32_t, uint32_t, void*), void* user)
{
    if (!cb) return -1;
    std::lock_guard<std::mutex> lk(g_mu);
    g_level_cbs.push_back({ self, cb, user });
    return 0;
}
uint32_t api_current_level(void) { return racit_current_level(); }

racit_api g_api;
racit_mod g_luna_owner;   /* holds the RACiT hook of every function LunaSDK mods hook */

/* A function's entry, through its hooks: how a mod calls a game function. */
racit_func entry_of(uint32_t a)
{
    auto it = g_funcs.find(a);
    return it == g_funcs.end() ? NULL : it->second;
}

/* What the LunaSDK layer needs of the game (luna_host.h). */
void drain(racit_ppu* c)
{
    while (g_trampoline_fn) { void (*fn)(void*) = g_trampoline_fn; g_trampoline_fn = 0; fn(c); }
}
void luna_syscall(racit_ppu* c) { lv2_syscall((ppu_context*)c); }

/* Guest memory for PS3 mods: a range nothing else uses, above the raw SPUs
 * (0xE0000000) and the GCM window (main.cpp: 0xE0100000, 16 MB). */
uint32_t luna_guest_alloc(uint32_t size)
{
    static uint32_t next = 0xE8000000u;
    const uint32_t end = 0xEC000000u;
    if (!size || size > end - next) return 0;
    size = (size + 0xFFFFu) & ~0xFFFFu;
    if (size > end - next || !VirtualAlloc(vm_base + next, size, MEM_COMMIT, PAGE_READWRITE)) return 0;
    const uint32_t a = next;
    next += size;
    return a;
}

bool is_ps3_module(const std::string& path)
{
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string e = path.substr(dot);
    for (char& ch : e) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
    return e == ".sprx" || e == ".prx";
}

void drop_mod_locked(racit_mod* m)
{
    /* Its hooks, newest first: during its own init nothing has wrapped them. */
    for (int pass = 0; pass < 64; pass++) {
        bool any = false;
        for (auto& kv : g_sites)
            for (size_t i = kv.second.chain.size(); i-- > 0; )
                if (kv.second.chain[i].mod == m) {
                    const uint32_t a = kv.first; const racit_func fn = kv.second.chain[i].fn;
                    if (unhook_locked(m, a, fn) == 0) { any = true; goto again; }
                }
        again:
        if (!any) break;
    }
    for (size_t i = g_frame_cbs.size(); i-- > 0; ) if (g_frame_cbs[i].m == m) g_frame_cbs.erase(g_frame_cbs.begin() + i);
    for (size_t i = g_level_cbs.size(); i-- > 0; ) if (g_level_cbs[i].m == m) g_level_cbs.erase(g_level_cbs.begin() + i);
}

/* The environment as UTF-8 (getenv is the ANSI code page: a mod path with any
 * other character would not load). */
std::string env_utf8(const wchar_t* name)
{
    DWORD n = GetEnvironmentVariableW(name, NULL, 0);
    if (!n) return std::string();
    std::wstring w(n, L' ');
    n = GetEnvironmentVariableW(name, &w[0], n);
    w.resize(n);
    int k = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    std::string o(k > 0 ? k : 0, ' ');
    if (k > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &o[0], k, NULL, NULL);
    return o;
}

std::wstring widen(const std::string& s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, NULL, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}

} // namespace

/* main(): after the game's image is in memory, before ppu_run. */
extern "C" void racit_mods_load(void)
{
    const char* off = getenv("RACACIT_CODE_MODS_OFF");
    const std::string list = env_utf8(L"RACACIT_CODE_MODS");
    if (list.empty()) return;
    if (off && *off && *off != '0') { glog("safe mode: code mods not loaded"); return; }
#ifdef RACACIT_BCES00511
    /* Mods hook guest functions by address, and the addresses they know are the
     * US disc's: on this build they would hook the wrong code. */
    glog("European disc (BCES00511) build: code mods use the US disc's addresses, not loaded");
    return;
#endif
    if (const char* v = getenv("RACIT_GAME_VERSION")) g_game_version = v;

    build_func_map();
    g_api.api_version = RACIT_API_VERSION;
    g_api.size = sizeof g_api;
    g_api.game_version = g_game_version.c_str();
    g_api.log = api_log; g_api.mod_dir = api_mod_dir; g_api.mod_id = api_mod_id; g_api.setting = api_setting;
    g_api.hook = api_hook; g_api.unhook = api_unhook; g_api.find_function = api_find_function;
    g_api.guest_base = vm_base; g_api.guest_valid = api_guest_valid;
    g_api.on_frame = api_on_frame; g_api.on_level = api_on_level; g_api.current_level = api_current_level;
    g_luna_owner.id = "lunasdk";
    const LunaEngine engine = { entry_of, drain, luna_guest_alloc, luna_syscall };
    racit_luna_init(&g_api, &g_luna_owner, &engine);

    /* Highest priority first in the list; load the other way round. */
    std::vector<racit_mod*> order;
    const std::string& s = list;
    for (size_t i = 0; i < s.size(); ) {
        size_t j = s.find(';', i); if (j == std::string::npos) j = s.size();
        const std::string item = s.substr(i, j - i);
        const size_t bar = item.find('|');
        if (bar != std::string::npos && bar + 1 < item.size()) {
            racit_mod* m = new racit_mod;
            m->id = item.substr(0, bar); m->dll = item.substr(bar + 1);
            const size_t sl = m->dll.find_last_of("/\\");
            m->dir = sl == std::string::npos ? std::string(".") : m->dll.substr(0, sl);
            order.insert(order.begin(), m);
        }
        i = j + 1;
    }

    for (racit_mod* m : order) {
        if (is_ps3_module(m->dll)) {
            { std::lock_guard<std::mutex> lk(g_mu); g_mods.push_back(m); }
            /* The launcher looks for "(LunaSDK, PS3 module)" in this program (Store::runs_ps3_mods). */
            glog("%s: loading %s (LunaSDK, PS3 module)", m->id.c_str(), m->dll.c_str());
            if (racit_luna_load_sprx(m, m->id.c_str(), m->dir.c_str(), m->dll.c_str()) != 0) {
                glog("%s: not loaded", m->id.c_str());
                std::lock_guard<std::mutex> lk(g_mu);
                g_mods.pop_back();   /* m itself stays: the LunaSDK layer logs through it */
                continue;
            }
            m->alive = true;
            continue;
        }
        /* The mod's folder is searched for its own dependencies. */
        m->h = LoadLibraryExW(widen(m->dll).c_str(), NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!m->h) { glog("%s: could not load %s (error %lu)", m->id.c_str(), m->dll.c_str(), GetLastError()); delete m; continue; }
        typedef uint32_t (*VerFn)(void);
        typedef int (*InitFn)(const racit_api*, racit_mod*);
        VerFn ver = (VerFn)(void*)GetProcAddress(m->h, "racit_mod_api_version");
        InitFn init = (InitFn)(void*)GetProcAddress(m->h, "racit_mod_init");
        void* luna_start = (void*)GetProcAddress(m->h, "module_start");
        if ((!ver || !init) && luna_start) {
            /* A LunaSDK mod: its hooks belong to g_luna_owner, its log lines to it. */
            { std::lock_guard<std::mutex> lk(g_mu); g_mods.push_back(m); }
            glog("%s: loading %s (LunaSDK)", m->id.c_str(), m->dll.c_str());
            const int rc = racit_luna_load(m, m->id.c_str(), m->dir.c_str(), luna_start);
            if (rc != 0) {
                glog("%s: module_start returned %d -- unloaded", m->id.c_str(), rc);
                std::lock_guard<std::mutex> lk(g_mu);
                g_mods.pop_back();
                FreeLibrary(m->h); delete m; continue;
            }
            m->alive = true;
            continue;
        }
        if (!ver || !init) {
            glog("%s: %s exports no racit_mod_api_version / racit_mod_init (or LunaSDK's module_start) -- not a code mod", m->id.c_str(), m->dll.c_str());
            FreeLibrary(m->h); delete m; continue;
        }
        const uint32_t want = ver();
        if (want > RACIT_API_VERSION || want == 0) {
            glog("%s: needs mod API %u, this game has %u -- update the game", m->id.c_str(), want, RACIT_API_VERSION);
            FreeLibrary(m->h); delete m; continue;
        }
        {
            std::lock_guard<std::mutex> lk(g_mu);
            g_mods.push_back(m);
        }
        glog("%s: loading %s (API %u)", m->id.c_str(), m->dll.c_str(), want);
        const int rc = init(&g_api, m);
        if (rc != 0) {
            glog("%s: init returned %d -- unloaded", m->id.c_str(), rc);
            std::lock_guard<std::mutex> lk(g_mu);
            drop_mod_locked(m);
            g_mods.pop_back();
            FreeLibrary(m->h); delete m; continue;
        }
        m->alive = true;
    }
    if (!g_mods.empty()) glog("%u code mod(s) loaded", (unsigned)g_mods.size());
}

/* The frame thread, once per presented frame. */
extern "C" void racit_mods_frame(void)
{
    if (g_mods.empty()) return;
    std::vector<FrameCb> f; std::vector<LevelCb> l;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        f = g_frame_cbs; l = g_level_cbs;
    }
    const uint32_t frame = ++g_frame;
    for (auto& c : f) c.cb(frame, c.user);
    if (!l.empty()) {
        const uint32_t lv = racit_current_level();
        if (g_level == 0xFFFFFFFFu) g_level = lv;   /* the first frame: a start, not a change */
        if (lv != g_level) {
            const uint32_t old = g_level;
            g_level = lv;
            for (auto& c : l) c.cb(old, lv, c.user);
        }
    }
}

/* The crash report: which code mods were in, and the hooks they held. */
extern "C" int racit_mods_crash_note(char* buf, int cap)
{
    if (g_mods.empty() || cap <= 0) return 0;
    int n = snprintf(buf, cap, "\n[CRASH] code mods:");
    for (racit_mod* m : g_mods) {
        if (n >= cap) break;
        n += snprintf(buf + n, cap - n, " %s", m->id.c_str());
        int k = 0;
        for (auto& kv : g_sites) for (auto& h : kv.second.chain)
            if (h.mod == m && n < cap) n += snprintf(buf + n, cap - n, "%s0x%08X", k++ ? "," : " (hooks ", kv.first);
        if (k && n < cap) n += snprintf(buf + n, cap - n, ")");
    }
    if (n < cap - 1) n += racit_luna_crash_note(buf + n, cap - n);
    return n < cap ? n : cap - 1;
}
#else
extern "C" void racit_mods_load(void) {}
extern "C" void racit_mods_frame(void) {}
extern "C" int racit_mods_crash_note(char*, int) { return 0; }
#endif
