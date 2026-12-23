/*
 * luna_sprx.cpp -- LunaSDK mods in their PS3 form (.sprx).
 *
 * luna_prx.cpp puts the module in guest memory and luna_ppu.cpp runs its code,
 * on the registers of the game thread that reached a hook. So a mod sees the
 * game as on the PS3: big-endian memory, 32-bit addresses in 8-byte pointers,
 * structs and vtables where the game has them.
 *
 * This file is what is between the two sides: a LunaApi in guest memory whose
 * functions are addresses the interpreter hands back here (kThunks), and a
 * guest copy of LunaHookContext for each hook call. The structs of
 * loader_api.h have the same layout on both sides (8-byte pointers, natural
 * alignment); only the byte order and what a pointer means differ.
 *
 * A mod whose code fails (an unknown instruction, a null pointer) is stopped:
 * the reason goes to the log, its hooks do nothing from then on, and the game
 * goes on.
 */
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "luna_host.h"
#include "luna_ppu.h"
#include "luna_prx.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

struct SprxMod {
    LunaMod* m = nullptr;
    LunaPrx prx;
    LunaPpuHost host;
    std::atomic<bool> stopped{ false };
    bool warned_early = false;
};

/* One hook of a mod: the host's hook functions get this as their user. */
struct SprxHook { SprxMod* p; uint32_t prefix, postfix; uint64_t user; };

/* The hook contexts of this thread that mod code is running on. */
struct Active { uint32_t guest; LunaHookContext* host; Active* outer; };
thread_local Active* t_active = nullptr;
thread_local std::string t_why;

std::mutex g_mu;
std::vector<LunaHook*> g_hooks;                         /* a guest LunaHook* is an index + 1 */
std::unordered_map<std::string, uint32_t> g_strings;    /* host strings handed to mods */
uint32_t g_arena = 0, g_arena_left = 0;
uint32_t g_shared = 0;                                  /* thunks, their descriptors, LunaApi, LunaGameInfo */

/* ---- guest memory --------------------------------------------------------------- */

uint8_t* at(uint32_t ea) { return luna_racit().guest_base + ea; }
void w32(uint32_t ea, uint32_t v) { uint8_t* p = at(ea); for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i)); }
void w64(uint32_t ea, uint64_t v) { w32(ea, (uint32_t)(v >> 32)); w32(ea + 4, (uint32_t)v); }
uint32_t r32(uint32_t ea) { const uint8_t* p = at(ea); return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint64_t r64(uint32_t ea) { return (uint64_t)r32(ea) << 32 | r32(ea + 4); }
uint64_t bits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
double real(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
const char* text(uint64_t ea) { return (uint32_t)ea ? (const char*)at((uint32_t)ea) : nullptr; }

/* Small guest blocks that stay for the whole run. Under g_mu. */
uint32_t block(uint32_t size)
{
    size = (size + 15) & ~15u;
    if (size > g_arena_left) {
        const uint32_t n = size > 0x10000 ? size : 0x10000;
        g_arena = luna_engine().guest_alloc(n);
        g_arena_left = g_arena ? n : 0;
        if (!g_arena) return 0;
    }
    const uint32_t a = g_arena;
    g_arena += size; g_arena_left -= size;
    return a;
}
/* A host string as guest memory; equal strings share it. */
uint32_t guest_string(const char* s)
{
    if (!s) return 0;
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_strings.find(s);
    if (it != g_strings.end()) return it->second;
    const uint32_t n = (uint32_t)strlen(s) + 1, a = block(n);
    if (a) { memcpy(at(a), s, n); g_strings.emplace(s, a); }
    return a;
}

/* ---- LunaHookContext ------------------------------------------------------------ */

static_assert(offsetof(LunaHookContext, ret) == 0xA8 && offsetof(LunaHookContext, _pos) == 0xCC && sizeof(LunaHookContext) == 0xD0,
              "LunaHookContext is laid out as on the PS3");

void put_context(uint32_t ea, const LunaHookContext& x)
{
    for (int i = 0; i < 8; i++) w64(ea + 8 * i, x.gpr[i]);
    for (int i = 0; i < 13; i++) w64(ea + 0x40 + 8 * i, bits(x.fpr[i]));
    w64(ea + 0xA8, x.ret); w64(ea + 0xB0, bits(x.fret));
    w32(ea + 0xB8, x.skip_original); w32(ea + 0xBC, x._ran_from); w32(ea + 0xC0, x._site);
    w32(ea + 0xC4, x._orig_code); w32(ea + 0xC8, x._orig_toc); w32(ea + 0xCC, x._pos);
}
void get_context(uint32_t ea, LunaHookContext& x)
{
    for (int i = 0; i < 8; i++) x.gpr[i] = r64(ea + 8 * i);
    for (int i = 0; i < 13; i++) x.fpr[i] = real(r64(ea + 0x40 + 8 * i));
    x.ret = r64(ea + 0xA8); x.fret = real(r64(ea + 0xB0));
    x.skip_original = r32(ea + 0xB8);
    /* The fields with an underscore are the loader's: the host copy keeps them. */
}

/* ---- running mod code ------------------------------------------------------------- */

/* Every register a call may change, put back at the end. */
struct Saved {
    racit_ppu* c;
    unsigned char r[offsetof(racit_ppu, cia)];
    explicit Saved(racit_ppu* c_) : c(c_) { memcpy(r, c, sizeof r); }
    ~Saved() { memcpy(c, r, sizeof r); }
    Saved(const Saved&) = delete;
};

/* A stack frame for a call we make, with `room` bytes of our own at +0x70 (the
 * first 0x70 are the ABI's: back chain, link area, argument area). */
uint32_t push_frame(racit_ppu* c, uint32_t room)
{
    const uint64_t sp = c->gpr[1];
    const uint32_t nsp = ((uint32_t)sp - room - 0x70 - 288) & ~15u;   /* 288: the red zone */
    w64(nsp, sp);
    c->gpr[1] = nsp;
    return nsp;
}

/* Calls the function of a guest descriptor {u64 code, toc, env}; the arguments
 * are in c already. false: the mod is stopped. */
bool call_mod(SprxMod* p, racit_ppu* c, uint32_t opd)
{
    LunaPpuFault f;
    if (opd < 0x10000) f.what = "a null function pointer";
    else {
        c->gpr[2] = r64(opd + 8);
        c->gpr[11] = r64(opd + 16);
        if (luna_ppu_run(p->host, c, (uint32_t)r64(opd), &f)) return true;
    }
    if (!p->stopped.exchange(true)) {
        char where[96];
        if (f.pc >= p->host.code_lo && f.pc < p->host.code_hi) snprintf(where, sizeof where, "module+0x%X, instruction %08X", f.pc - p->prx.base, f.insn);
        else snprintf(where, sizeof where, "0x%08X", f.pc);
        luna_log(p->m, "the mod is stopped: %s (at %s, address 0x%08X)", f.what, where, f.ea);
    }
    return false;
}

void run_hook(SprxHook* h, uint32_t fn, LunaHookContext* ctx)
{
    racit_ppu* c = luna_current();
    if (!c || h->p->stopped) return;
    Saved keep(c);
    const uint32_t ea = push_frame(c, sizeof(LunaHookContext)) + 0x70;
    put_context(ea, *ctx);
    Active a{ ea, ctx, t_active };
    t_active = &a;
    c->gpr[3] = ea;
    c->gpr[4] = h->user;
    const bool ok = call_mod(h->p, c, fn);
    t_active = a.outer;
    if (ok) get_context(ea, *ctx);
}
void host_prefix(LunaHookContext* ctx, void* user) { SprxHook* h = (SprxHook*)user; run_hook(h, h->prefix, ctx); }
void host_postfix(LunaHookContext* ctx, void* user) { SprxHook* h = (SprxHook*)user; run_hook(h, h->postfix, ctx); }

/* ---- the API, as the mod calls it: arguments from gpr[3], result in gpr[3] ------- */

typedef const char* (*Thunk)(SprxMod* p, racit_ppu* c);
#define ARG(n) (c->gpr[3 + (n)])
#define ARG32(n) ((uint32_t)c->gpr[3 + (n)])
#define RET(v) do { c->gpr[3] = (uint64_t)(int64_t)(v); return nullptr; } while (0)

/* Installs through `install`, which calls the host API with our functions. */
template <class F> int32_t add_hook(SprxMod* p, uint64_t prefix, uint64_t postfix, uint64_t user, uint64_t out, F install)
{
    SprxHook* h = new SprxHook{ p, (uint32_t)prefix, (uint32_t)postfix, user };
    LunaHook* made = nullptr;
    const int32_t rc = install(h->prefix ? host_prefix : nullptr, h->postfix ? host_postfix : nullptr, h, &made);
    if (rc != LUNA_OK) { delete h; return rc; }
    if ((uint32_t)out) {
        std::lock_guard<std::mutex> lk(g_mu);
        g_hooks.push_back(made);
        w64((uint32_t)out, g_hooks.size());
    }
    return rc;
}

const char* t_log(SprxMod* p, racit_ppu* c) { luna_api().log(p->m, text(ARG(1))); return nullptr; }
const char* t_hook_function(SprxMod* p, racit_ppu* c)
{
    const char* name = text(ARG(1)); const int32_t prio = (int32_t)ARG32(5);
    RET(add_hook(p, ARG(2), ARG(3), ARG(4), ARG(6), [&](LunaHookFn a, LunaHookFn b, void* u, LunaHook** o) { return luna_api().hook_function(p->m, name, a, b, u, prio, o); }));
}
const char* t_hook_vtable(SprxMod* p, racit_ppu* c)
{
    const uint32_t cls = ARG32(1), slot = ARG32(2); const int32_t prio = (int32_t)ARG32(6);
    RET(add_hook(p, ARG(3), ARG(4), ARG(5), ARG(7), [&](LunaHookFn a, LunaHookFn b, void* u, LunaHook** o) { return luna_api().hook_vtable(p->m, cls, slot, a, b, u, prio, o); }));
}
const char* t_hook_table(SprxMod* p, racit_ppu* c)
{
    const char* name = text(ARG(1)); const uint32_t slot = ARG32(2); const int32_t prio = (int32_t)ARG32(6);
    RET(add_hook(p, ARG(3), ARG(4), ARG(5), ARG(7), [&](LunaHookFn a, LunaHookFn b, void* u, LunaHook** o) { return luna_api().hook_table(p->m, name, slot, a, b, u, prio, o); }));
}
const char* t_hook_address(SprxMod* p, racit_ppu* c)
{
    const uint32_t code = ARG32(1); const int32_t prio = (int32_t)ARG32(5);
    RET(add_hook(p, ARG(2), ARG(3), ARG(4), ARG(6), [&](LunaHookFn a, LunaHookFn b, void* u, LunaHook** o) { return luna_api().hook_address(p->m, code, a, b, u, prio, o); }));
}
const char* t_unhook(SprxMod*, racit_ppu* c)
{
    LunaHook* h = nullptr;
    { std::lock_guard<std::mutex> lk(g_mu); if (ARG(0) && ARG(0) <= g_hooks.size()) h = g_hooks[(size_t)ARG(0) - 1]; }
    RET(h ? luna_api().unhook(h) : LUNA_E_ARGS);
}
const char* t_call_original(SprxMod*, racit_ppu* c)
{
    Active* a = t_active;
    while (a && a->guest != ARG32(0)) a = a->outer;
    if (!a) return "call_original outside its hook";
    get_context(a->guest, *a->host);
    {
        /* The game function runs with the game's TOC, on a frame below the mod's. */
        Saved keep(c);
        push_frame(c, 0);
        c->gpr[2] = a->host->_orig_toc;
        luna_api().call_original(a->host);
    }
    put_context(a->guest, *a->host);
    return nullptr;
}
const char* t_resolve(SprxMod* p, racit_ppu* c) { RET(luna_api().resolve(p->m, text(ARG(1)))); }
const char* t_mod_guid(SprxMod* p, racit_ppu* c) { RET(guest_string(luna_api().mod_guid(p->m))); }
const char* t_resolve_global(SprxMod* p, racit_ppu* c) { RET(luna_api().resolve_global(p->m, text(ARG(1)))); }

/* Files go through a host buffer: Windows itself does not write into guest
 * memory that has not been touched yet. */
template <class F> int32_t read_into(uint64_t buffer, uint32_t cap, uint64_t size_out, F read)
{
    std::vector<uint8_t> b(cap < (64u << 20) ? cap : 64u << 20);
    uint32_t n = 0;
    const int32_t rc = !(uint32_t)buffer && cap ? LUNA_E_ARGS : read(b.data(), (uint32_t)b.size(), &n);
    if (rc == LUNA_OK && n) memcpy(at((uint32_t)buffer), b.data(), n);
    if ((uint32_t)size_out && (rc == LUNA_OK || rc == LUNA_E_TOO_LARGE)) w32((uint32_t)size_out, n);
    return rc;
}
const char* t_file_read(SprxMod* p, racit_ppu* c)
{
    const int32_t root = (int32_t)ARG32(1); const char* path = text(ARG(2));
    RET(read_into(ARG(3), ARG32(4), ARG(5), [&](void* b, uint32_t cap, uint32_t* n) { return luna_api().file_read(p->m, root, path, b, cap, n); }));
}
const char* t_mod_file_read(SprxMod*, racit_ppu* c)
{
    const uint32_t index = ARG32(0); const char* path = text(ARG(1));
    RET(read_into(ARG(2), ARG32(3), ARG(4), [&](void* b, uint32_t cap, uint32_t* n) { return luna_api().mod_file_read(index, path, b, cap, n); }));
}
const char* t_file_write(SprxMod* p, racit_ppu* c)
{
    const uint32_t ea = ARG32(3), n = ARG32(4);
    if (!ea && n) RET(LUNA_E_ARGS);
    const std::vector<uint8_t> b(at(ea), at(ea) + n);
    RET(luna_api().file_write(p->m, (int32_t)ARG32(1), text(ARG(2)), b.data(), n));
}
struct ListCall { SprxMod* p; racit_ppu* c; uint32_t fn; uint64_t user; };
void list_entry(const char* name, int32_t folder, void* user)
{
    ListCall* l = (ListCall*)user;
    if (l->p->stopped) return;
    Saved keep(l->c);
    const uint32_t n = (uint32_t)strlen(name) + 1, ea = push_frame(l->c, n) + 0x70;
    memcpy(at(ea), name, n);
    l->c->gpr[3] = ea; l->c->gpr[4] = (uint64_t)(int64_t)folder; l->c->gpr[5] = l->user;
    call_mod(l->p, l->c, l->fn);
}
const char* t_file_list(SprxMod* p, racit_ppu* c)
{
    if (!ARG32(3)) RET(LUNA_E_ARGS);
    ListCall l{ p, c, ARG32(3), ARG(4) };
    const int32_t rc = luna_api().file_list(p->m, (int32_t)ARG32(1), text(ARG(2)), list_entry, &l);
    if (p->stopped) return "an error in a function called by file_list";
    RET(rc);
}
static_assert(sizeof(LunaJsonNode) == 72 && offsetof(LunaJsonNode, first) == 56, "LunaJsonNode is laid out as on the PS3");
const char* t_json_parse(SprxMod*, racit_ppu* c)
{
    char* s = (char*)text(ARG(0));
    const uint32_t size = ARG32(1), nodes = ARG32(2), cap = ARG32(3), err = ARG32(4);
    if (!s || !nodes || !cap) RET(LUNA_E_ARGS);
    /* A value takes at least a character, so no text needs more nodes than that. */
    std::vector<LunaJsonNode> n((size_t)(cap < size + 1ull ? cap : size + 1ull));
    LunaJsonError e{};
    const int32_t rc = luna_api().json_parse(s, size, n.data(), (uint32_t)n.size(), &e);
    if (err) { w32(err, e.line); w32(err + 4, e.column); w64(err + 8, guest_string(e.message)); }
    auto ptr = [](const char* q) { return q ? (uint64_t)((const uint8_t*)q - luna_racit().guest_base) : 0; };
    for (int32_t i = 0; i < rc; i++) {
        const LunaJsonNode& x = n[(size_t)i];
        const uint32_t a = nodes + 72 * (uint32_t)i;
        w32(a, (uint32_t)x.type << 24 | (uint32_t)x.boolean << 16); w32(a + 4, 0);
        w64(a + 8, (uint64_t)x.integer); w64(a + 16, bits(x.number));
        w64(a + 24, ptr(x.text)); w64(a + 32, x.text_size); w64(a + 40, ptr(x.key)); w64(a + 48, x.key_size);
        w32(a + 56, (uint32_t)x.first); w32(a + 60, (uint32_t)x.next); w32(a + 64, (uint32_t)x.count); w32(a + 68, 0);
    }
    RET(rc);
}
const char* t_write_memory(SprxMod* p, racit_ppu* c) { RET(luna_api().write_memory(p->m, ARG32(1), text(ARG(2)), ARG32(3))); }
const char* t_mod_count(SprxMod*, racit_ppu* c) { RET(luna_api().mod_count()); }
static_assert(sizeof(LunaModInfo) == 224 && offsetof(LunaModInfo, state) == 72 && offsetof(LunaModInfo, inject_count) == 76 &&
              offsetof(LunaModInfo, override_count) == 144 && offsetof(LunaModInfo, lang) == 216, "LunaModInfo is laid out as on the PS3");
const char* t_mod_info(SprxMod*, racit_ppu* c)
{
    const uint32_t out = ARG32(1);
    LunaModInfo i{};
    const int32_t rc = out ? luna_api().mod_info(ARG32(0), &i) : LUNA_E_ARGS;
    if (rc != LUNA_OK) RET(rc);
    memset(at(out), 0, sizeof i);   /* no UI blocks here: their counts stay 0 */
    const char* s[9] = { i.guid, i.name, i.author, i.description, i.version, i.folder, i.module, i.icon, i.reason };
    for (uint32_t k = 0; k < 9; k++) w64(out + 8 * k, guest_string(s[k]));
    w32(out + 72, (uint32_t)i.state << 24 | (uint32_t)i.unsafe << 16 | (uint32_t)i.has_ui << 8 | i.has_icon_movie);
    w64(out + 216, guest_string(i.lang));
    RET(rc);
}

/* In LunaApi's order; nullptr is a field that is data. */
const Thunk kThunks[] = {
    t_log, t_hook_function, t_hook_vtable, t_unhook, t_call_original, t_resolve, nullptr /* game */, t_mod_guid,
    t_resolve_global, t_file_read, t_file_write, t_file_list, t_json_parse, t_hook_address, t_write_memory,
    t_mod_count, t_mod_info, t_hook_table, t_mod_file_read,
};
constexpr uint32_t kThunkCount = sizeof kThunks / sizeof kThunks[0];
static_assert(sizeof(LunaApi) == 8 + 8 * kThunkCount && offsetof(LunaApi, game) == 8 + 8 * 6, "one thunk for each field of LunaApi");

constexpr uint32_t kOpds = 0x100, kApi = 0x400, kGame = 0x600;   /* in g_shared; the thunks' addresses come first */

bool make_shared()
{
    if (g_shared) return true;
    const uint32_t s = luna_engine().guest_alloc(0x10000);
    if (!s) return false;
    const LunaGameInfo& g = *luna_api().game;
    const char* str[5] = { g.game, g.title, g.title_id, g.app_ver, g.eboot_sha1 };
    for (uint32_t i = 0; i < 5; i++) w64(s + kGame + 8 * i, guest_string(str[i]));
    w32(s + kGame + 40, g.toc);
    w32(s + kApi, sizeof(LunaApi));
    w32(s + kApi + 4, luna_api().api_version);
    for (uint32_t i = 0; i < kThunkCount; i++) {
        w32(s + 4 * i, 0x7FE00008u);   /* trap: never run, only branched to */
        w64(s + kOpds + 24 * i, s + 4 * i);
        w64(s + kApi + 8 + 8 * i, kThunks[i] ? s + kOpds + 24 * i : s + kGame);
    }
    g_shared = s;
    return true;
}

const char* host_call(void* user, racit_ppu* c, uint32_t target)
{
    SprxMod* p = (SprxMod*)user;
    const uint32_t i = (target - g_shared) / 4;
    if (target >= g_shared && i < kThunkCount && kThunks[i]) return kThunks[i](p, c);
    racit_func fn = luna_engine().entry_of(target);
    if (!fn) {
        char t[80]; snprintf(t, sizeof t, "a call of 0x%08X, where no game function starts", target);
        t_why = t;
        return t_why.c_str();
    }
    if (luna_current() != c) {
        /* Luna::OnLoad runs before the game: there is no game thread to call on. */
        if (!p->warned_early) luna_log(p->m, "calls the game function 0x%08X while it loads, before the game runs: it gets 0", target);
        p->warned_early = true;
        c->gpr[3] = 0; c->fpr[1] = 0;
        return nullptr;
    }
    fn(c);
    luna_engine().drain(c);
    return nullptr;
}

const char* host_syscall(void* user, racit_ppu* c)
{
    SprxMod* p = (SprxMod*)user;
    const uint32_t num = (uint32_t)c->gpr[11];
    if (num == 403) {   /* sys_tty_write(channel, text, size, written*) */
        const char* s = text(ARG(1));
        luna_log(p->m, "%s", s ? std::string(s, ARG32(2)).c_str() : "");
        if (ARG32(3)) w32(ARG32(3), ARG32(2));
        RET(0);
    }
    if (luna_current() == c && luna_engine().syscall) { luna_engine().syscall(c); return nullptr; }
    char t[64]; snprintf(t, sizeof t, "system call %u while it loads", num);
    t_why = t;
    return t_why.c_str();
}

bool read_file(const char* path, std::vector<uint8_t>& out)
{
#ifdef _WIN32
    wchar_t w[1024];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024)) return false;
    FILE* f = _wfopen(w, L"rb");
#else
    FILE* f = fopen(path, "rb");
#endif
    if (!f) return false;
    uint8_t b[16384]; size_t n;
    while ((n = fread(b, 1, sizeof b, f)) && out.size() < (32u << 20)) out.insert(out.end(), b, b + n);
    fclose(f);
    return true;
}

} // namespace

int luna_sprx_start(LunaMod* m, const char* path)
{
    std::vector<uint8_t> file;
    if (!read_file(path, file)) { luna_log(m, "cannot read %s", path); return -1; }
    if (!make_shared()) { luna_log(m, "no memory left for mods"); return -1; }
    SprxMod* p = new SprxMod;   /* never freed: its hooks refer to it */
    p->m = m;
    std::string error;
    if (!luna_prx_load(file.data(), file.size(), luna_racit().guest_base, luna_engine().guest_alloc, &p->prx, &error)) {
        luna_log(m, "cannot load the module: %s", error.c_str());
        delete p;
        return -1;
    }
    p->host.base = luna_racit().guest_base;
    p->host.code_lo = p->prx.code_lo; p->host.code_hi = p->prx.code_hi;
    p->host.user = p;
    p->host.call = host_call; p->host.syscall = host_syscall;
    luna_log(m, "PS3 module %s at 0x%08X, %u KB", p->prx.name.c_str(), p->prx.base, (p->prx.size + 1023) / 1024);

    /* LunaStart {u32 magic, u32 size, u64 api, u64 mod}, module_start's
     * descriptor, and what stands for the mod's LunaMod*. */
    const uint32_t kStack = 0x40000, stack = luna_engine().guest_alloc(kStack);
    uint32_t start;
    { std::lock_guard<std::mutex> lk(g_mu); start = block(0x40); }
    if (!stack || !start) { luna_log(m, "no memory left for mods"); p->stopped = true; return -1; }
    w32(start, LUNA_START_MAGIC); w32(start + 4, 24);
    w64(start + 8, g_shared + kApi); w64(start + 16, start + 0x30);
    const uint32_t opd = start + 0x18;
    w64(opd, p->prx.start_code); w64(opd + 8, p->prx.start_toc);

    /* No game thread runs yet: registers of our own. */
    std::vector<unsigned char> mem(sizeof(racit_ppu) + 16);
    racit_ppu* c = (racit_ppu*)(((uintptr_t)mem.data() + 15) & ~(uintptr_t)15);
    c->vscr = 0x00010000u;   /* non-Java mode, as the PS3 starts a thread */
    c->gpr[1] = stack + kStack - 0x100;
    c->gpr[4] = start;
    if (!call_mod(p, c, opd)) return -1;
    const int rc = (int)(int32_t)c->gpr[3];
    if (rc != 0 && rc != 1) {
        luna_log(m, "it refused to start (made for a LunaSDK newer than API %u?)", luna_api().api_version);
        p->stopped = true;
    }
    return rc;
}
