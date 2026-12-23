/*
 * LunaSDK mods on the recompilation: LunaSDK's loader API (luna/loader_api.h,
 * github.com/VELD-Dev/LunaSDK) on top of RACiT's code mod hooks (mods.cpp).
 *
 * A LunaSDK mod is a PS3 module (.sprx), the same file as on RPCS3: mods.cpp
 * hands it to racit_luna_load_sprx, and luna_sprx.cpp runs it against the
 * table below. A mod built for Windows, a DLL exporting module_start, goes to
 * racit_luna_load, which calls it with that table directly.
 *
 * Names. LunaSDK names functions of the PSN release (NPUA80966 1.20); the
 * game is built from the disc (BCUS98124 1.00). game/luna_symbols.inc
 * (scripts/luna_symbols.py) translates them; an entry whose first
 * instruction is not in the running game is dropped at start, so a build of
 * another executable refuses the names instead of hooking the wrong code.
 *
 * Hooks. Each hooked function is one site: a RACiT hook (a trampoline that
 * knows its site number) runs LunaSDK's chain -- prefixes by priority then
 * installation order, the original unless skipped, then the postfixes --
 * with the walk of LunaSDK's loader/hook/hook.cpp, so call_original runs the
 * rest of the chain at once, as there. LUNA_ON_FRAME and LUNA_ON_LEVEL_LOAD
 * are such hooks (postfixes of GameStates_Update and Level_StartGameplay), so
 * they run on the game thread, where game functions may be called.
 *
 * Not here: table hooks (hook_vtable: LUNA_E_NO_VTABLE; hook the slot's
 * function by name instead).
 */
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "racit_mod.h"
#include "luna_host.h"
#include "luna/racit_luna.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

struct LunaSym { const char* name; uint32_t code, opd, first; };
struct LunaGlobal { const char* name; uint32_t address; };
#include "luna_symbols.inc"

constexpr const char* kTitle = "Ratchet & Clank Future: A Crack in Time";
constexpr const char* kEbootSha1 = "5953bee08ed282fe1ecd3a37bb2faad93c52c263";   /* input/EBOOT.ELF, BCUS98124 1.00 */
constexpr uint32_t kToc = 0x00D349C8u;
constexpr size_t kMaxSites = 512;

} // namespace

struct LunaMod {
    std::string id, guid, dir, config_dir;
    std::string folder, name, author, description, version, module, icon;   /* for mod_info */
    racit_mod* rm = nullptr;
    bool unsafe = false;
    std::atomic<uint8_t> state{ LUNA_MOD_PENDING };
};

struct LunaHook {
    uint16_t site;
    std::atomic<bool> used;
    LunaMod* mod;
    LunaHookFn prefix, postfix;
    void* user;
    int32_t priority;
    uint32_t seq;
};

namespace {

typedef std::vector<LunaHook*> Chain;

struct Site {
    uint32_t code = 0;
    racit_func original = nullptr;
    std::atomic<const Chain*> chain{ nullptr };
};

/* A dispatch's state. The mod sees lc; call_original finds the rest from it. */
struct Frame {
    LunaHookContext lc;
    const Chain* chain;
    Site* site;
    racit_ppu* c;
};
static_assert(offsetof(Frame, lc) == 0, "Frame starts with the context");

const racit_api* g_api = nullptr;
racit_mod* g_owner = nullptr;               /* holds every site's RACiT hook */
LunaEngine g_engine{};
std::mutex g_mu;
Site g_sites[kMaxSites];
size_t g_nsites = 0;
std::unordered_map<uint32_t, size_t> g_site_of;          /* code -> site */
std::unordered_map<std::string, const LunaSym*> g_names;
std::unordered_map<uint32_t, const LunaSym*> g_by_code, g_by_opd;
uint32_t g_seq = 0;
std::vector<LunaMod*> g_mods;
LunaGameInfo g_game;
LunaApi g_lapi;
LunaRacit g_ext;
thread_local racit_ppu* t_cur = nullptr;    /* the game thread's registers inside a dispatch */

uint32_t rd32(uint32_t a)
{
    const uint8_t* p = g_api->guest_base + a;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

void mod_log(LunaMod* m, const char* fmt, ...)
{
    char buf[512];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    g_api->log(m ? m->rm : g_owner, "%s", buf);
}

const char* err_name(int32_t e)
{
    switch (e) {
    case LUNA_E_ARGS: return "invalid argument";
    case LUNA_E_NO_SYMBOL: return "no function of that name in this game";
    case LUNA_E_NO_STUB: return "the function cannot be hooked in this build";
    case LUNA_E_NO_VTABLE: return "table hooks are not supported here (hook the slot's function by name)";
    case LUNA_E_FULL: return "too many hooked functions";
    case LUNA_E_UNSAFE: return "only for unsafe mods built against this executable";
    default: return "error";
    }
}

/* ---- the chain (LunaSDK loader/hook/hook.cpp, same walk) ----------------------- */

void run_original(Frame* f)
{
    racit_ppu* c = f->c;
    for (int i = 0; i < 8; i++) c->gpr[3 + i] = f->lc.gpr[i];
    for (int i = 0; i < 13; i++) c->fpr[1 + i] = f->lc.fpr[i];
    f->site->original(c);
    g_engine.drain(c);   /* a function may leave its last call pending: that is part of it */
    f->lc.ret = c->gpr[3];
    f->lc.fret = c->fpr[1];
}

void walk(Frame* f, uint32_t from)
{
    LunaHookContext* ctx = &f->lc;
    uint32_t pos = 0;
    if (f->chain) for (LunaHook* h : *f->chain) {
        if (pos >= from && h->prefix) {
            ctx->_pos = pos;
            h->prefix(ctx, h->user);
            if (ctx->_ran_from > pos) return;
        }
        ++pos;
    }
    if (!ctx->skip_original) run_original(f);
}

void dispatch(size_t index, racit_ppu* c)
{
    Site& s = g_sites[index];
    Frame f;
    memset(&f.lc, 0, sizeof f.lc);
    for (int i = 0; i < 8; i++) f.lc.gpr[i] = c->gpr[3 + i];
    for (int i = 0; i < 13; i++) f.lc.fpr[i] = c->fpr[1 + i];
    f.lc._site = (uint32_t)index;
    f.lc._orig_code = s.code;
    f.lc._orig_toc = (uint32_t)c->gpr[2];
    f.chain = s.chain.load(std::memory_order_acquire);
    f.site = &s;
    f.c = c;
    racit_ppu* const outer = t_cur;
    t_cur = c;
    walk(&f, 0);
    if (f.chain) for (LunaHook* h : *f.chain) if (h->postfix) h->postfix(&f.lc, h->user);
    t_cur = outer;
    c->gpr[3] = f.lc.ret;
    c->fpr[1] = f.lc.fret;
}

template <size_t I> void trampoline(racit_ppu* c) { dispatch(I, c); }
template <size_t... I>
constexpr std::array<racit_func, sizeof...(I)> make_trampolines(std::index_sequence<I...>) { return {{ &trampoline<I>... }}; }
const std::array<racit_func, kMaxSites> kTrampolines = make_trampolines(std::make_index_sequence<kMaxSites>{});

/* ---- the API ------------------------------------------------------------------ */

void api_log(LunaMod* m, const char* text) { mod_log(m, "%s", text ? text : ""); }

int32_t hook_code(LunaMod* m, uint32_t code, LunaHookFn prefix, LunaHookFn postfix, void* user,
                  int32_t priority, LunaHook** out)
{
    if (!code || (!prefix && !postfix)) return LUNA_E_ARGS;
    std::lock_guard<std::mutex> lk(g_mu);
    size_t idx;
    auto it = g_site_of.find(code);
    if (it != g_site_of.end()) {
        idx = it->second;
    } else {
        if (g_nsites == kMaxSites) return LUNA_E_FULL;
        idx = g_nsites;
        Site& s = g_sites[idx];
        s.code = code;
        s.chain.store(new Chain, std::memory_order_release);
        const int rc = g_api->hook(g_owner, code, kTrampolines[idx], &s.original);
        if (rc != 0) return rc == -2 ? LUNA_E_NO_STUB : LUNA_E_NO_SYMBOL;
        g_site_of[code] = idx;
        g_nsites++;
    }
    LunaHook* h = new LunaHook;
    h->site = (uint16_t)idx; h->used = true; h->mod = m; h->prefix = prefix; h->postfix = postfix;
    h->user = user; h->priority = priority; h->seq = g_seq++;
    /* Sorted by priority, then installation order. The old chain is never
     * freed: a dispatch on another thread may still be walking it. */
    Site& s = g_sites[idx];
    Chain* next = new Chain(*s.chain.load(std::memory_order_acquire));
    size_t at = 0;
    while (at < next->size() && (*next)[at]->priority <= priority) at++;
    next->insert(next->begin() + (ptrdiff_t)at, h);
    s.chain.store(next, std::memory_order_release);
    if (out) *out = h;
    return LUNA_OK;
}

int32_t api_hook_function(LunaMod* m, const char* name, LunaHookFn prefix, LunaHookFn postfix, void* user,
                          int32_t priority, LunaHook** out)
{
    if (!name || (!prefix && !postfix)) return LUNA_E_ARGS;
    auto it = g_names.find(name);
    const int32_t rc = it == g_names.end() ? LUNA_E_NO_SYMBOL
                     : hook_code(m, it->second->code, prefix, postfix, user, priority, out);
    if (rc == LUNA_OK) mod_log(m, "hooks %s (0x%08X)", name, it->second->code);
    else mod_log(m, "cannot hook %s: %s", name, err_name(rc));
    return rc;
}

int32_t api_hook_vtable(LunaMod* m, uint32_t class_id, uint32_t slot, LunaHookFn, LunaHookFn, void*, int32_t, LunaHook**)
{
    mod_log(m, "cannot hook vtable slot %u of class 0x%X: %s", slot, class_id, err_name(LUNA_E_NO_VTABLE));
    return LUNA_E_NO_VTABLE;
}

int32_t api_hook_table(LunaMod* m, const char* name, uint32_t slot, LunaHookFn, LunaHookFn, void*, int32_t, LunaHook**)
{
    mod_log(m, "cannot hook slot %u of %s: %s", slot, name ? name : "(null)", err_name(LUNA_E_NO_VTABLE));
    return LUNA_E_NO_VTABLE;
}

int32_t api_unhook(LunaHook* h)
{
    if (!h || !h->used) return LUNA_E_ARGS;
    std::lock_guard<std::mutex> lk(g_mu);
    Site& s = g_sites[h->site];
    Chain* next = new Chain(*s.chain.load(std::memory_order_acquire));
    for (size_t i = 0; i < next->size(); i++)
        if ((*next)[i] == h) { next->erase(next->begin() + (ptrdiff_t)i); break; }
    s.chain.store(next, std::memory_order_release);
    h->used = false;
    /* The site's RACiT hook stays: with an empty chain it only calls the original. */
    return LUNA_OK;
}

void api_call_original(LunaHookContext* ctx)
{
    Frame* f = reinterpret_cast<Frame*>(ctx);
    const uint32_t from = ctx->_pos + 1;
    if (ctx->_ran_from >= from) return;
    const uint32_t pos = ctx->_pos;
    ctx->_ran_from = from;
    walk(f, from);
    ctx->_pos = pos;
}

uint32_t api_resolve(LunaMod* m, const char* name)
{
    auto it = name ? g_names.find(name) : g_names.end();
    if (it == g_names.end() || !it->second->opd) { mod_log(m, "no function %s in this game", name ? name : "(null)"); return 0; }
    return it->second->opd;
}

const char* api_mod_guid(LunaMod* m) { return m ? m->guid.c_str() : ""; }

uint32_t api_resolve_global(LunaMod* m, const char* name)
{
    if (name) for (const LunaGlobal* g = kLunaGlobals; g->name; g++) if (!strcmp(g->name, name)) return g->address;
    mod_log(m, "no global %s in this game (scripts/luna_symbols.py --globals)", name ? name : "(null)");
    return 0;
}

bool unsafe_ok(LunaMod* m)
{
    if (m && m->unsafe) return true;
    mod_log(m, "%s", err_name(LUNA_E_UNSAFE));
    return false;
}

int32_t api_hook_address(LunaMod* m, uint32_t code, LunaHookFn prefix, LunaHookFn postfix, void* user,
                         int32_t priority, LunaHook** out)
{
    if (!unsafe_ok(m)) return LUNA_E_UNSAFE;
    const int32_t rc = hook_code(m, code, prefix, postfix, user, priority, out);
    if (rc != LUNA_OK) mod_log(m, "cannot hook 0x%08X: %s", code, err_name(rc));
    return rc;
}

int32_t api_write_memory(LunaMod* m, uint32_t address, const void* data, uint32_t size)
{
    if (!unsafe_ok(m)) return LUNA_E_UNSAFE;
    if (!data || !g_api->guest_valid(address, size)) return LUNA_E_ARGS;
    memcpy(g_api->guest_base + address, data, size);   /* bytes in memory order: no swap */
    return LUNA_OK;
}

/* ---- calling game functions (LunaRacit) ---------------------------------------- */

int32_t ext_call(LunaMod*, uint32_t address, LunaHookContext* ctx)
{
    racit_ppu* c = t_cur;
    if (!c || !ctx) return LUNA_E_ARGS;
    uint32_t code = address;
    auto d = g_by_opd.find(address);
    if (d != g_by_opd.end()) code = d->second->code;
    racit_func fn = g_engine.entry_of(code);
    if (!fn) return LUNA_E_NO_SYMBOL;
    auto k = g_by_code.find(code);
    const uint32_t toc = k != g_by_code.end() && k->second->opd ? rd32(k->second->opd + 4) : (uint32_t)c->gpr[2];

    /* The caller's registers come back unchanged; the call gets a frame of
     * its own below the current stack pointer, with the back chain. */
    unsigned char saved[offsetof(racit_ppu, cia)];
    memcpy(saved, c, sizeof saved);
    const uint64_t sp = c->gpr[1];
    const uint32_t nsp = (uint32_t)((sp - 0x200) & ~0xFull);
    uint8_t* p = g_api->guest_base + nsp;
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(sp >> (56 - 8 * i));
    c->gpr[1] = nsp;
    c->gpr[2] = toc;
    for (int i = 0; i < 8; i++) c->gpr[3 + i] = ctx->gpr[i];
    for (int i = 0; i < 13; i++) c->fpr[1 + i] = ctx->fpr[i];
    fn(c);
    g_engine.drain(c);
    ctx->ret = c->gpr[3];
    ctx->fret = c->fpr[1];
    memcpy(c, saved, sizeof saved);
    return LUNA_OK;
}

/* ---- JSON (same nodes and extensions as LunaSDK's loader) ----------------------- */

struct JsonParser {
    char* p; char* end; char* begin;
    LunaJsonNode* nodes; uint32_t cap, used = 0;
    LunaJsonError* err; const char* msg = nullptr; bool full = false;

    bool fail(const char* m) { if (!msg) msg = m; return false; }
    void skip()
    {
        for (;;) {
            while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
            if (p + 1 < end && p[0] == '/' && p[1] == '/') { while (p < end && *p != '\n') p++; continue; }
            if (p + 1 < end && p[0] == '/' && p[1] == '*') {
                char* q = p + 2;
                while (q + 1 < end && !(q[0] == '*' && q[1] == '/')) q++;
                if (q + 1 >= end) { p = end; fail("unterminated comment"); return; }
                p = q + 2; continue;
            }
            return;
        }
    }
    int32_t alloc()
    {
        if (used == cap) { full = true; return -1; }
        memset(&nodes[used], 0, sizeof nodes[used]);
        nodes[used].first = nodes[used].next = -1;
        return (int32_t)used++;
    }
    static int hex(char ch) { return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1; }
    bool u4(uint32_t& v)
    {
        if (end - p < 4) return fail("bad \\u escape");
        v = 0;
        for (int i = 0; i < 4; i++) { const int h = hex(p[i]); if (h < 0) return fail("bad \\u escape"); v = v << 4 | (uint32_t)h; }
        p += 4; return true;
    }
    /* Decodes the string at p (after its quote) in place. */
    bool string(const char*& text, uint64_t& size)
    {
        char* out = p; text = p;
        while (p < end && *p != '"') {
            if ((unsigned char)*p < 0x20) return fail("control character in string");
            if (*p != '\\') { *out++ = *p++; continue; }
            if (++p == end) break;
            const char e = *p++;
            switch (e) {
            case '"': *out++ = '"'; break; case '\\': *out++ = '\\'; break; case '/': *out++ = '/'; break;
            case 'b': *out++ = '\b'; break; case 'f': *out++ = '\f'; break; case 'n': *out++ = '\n'; break;
            case 'r': *out++ = '\r'; break; case 't': *out++ = '\t'; break;
            case 'u': {
                uint32_t cp;
                if (!u4(cp)) return false;
                if (cp >= 0xD800 && cp < 0xDC00) {
                    uint32_t lo;
                    if (end - p < 2 || p[0] != '\\' || p[1] != 'u') return fail("lone surrogate");
                    p += 2;
                    if (!u4(lo) || lo < 0xDC00 || lo >= 0xE000) return fail("lone surrogate");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else if (cp >= 0xDC00 && cp < 0xE000) return fail("lone surrogate");
                if (cp < 0x80) *out++ = (char)cp;
                else if (cp < 0x800) { *out++ = (char)(0xC0 | cp >> 6); *out++ = (char)(0x80 | (cp & 63)); }
                else if (cp < 0x10000) { *out++ = (char)(0xE0 | cp >> 12); *out++ = (char)(0x80 | (cp >> 6 & 63)); *out++ = (char)(0x80 | (cp & 63)); }
                else { *out++ = (char)(0xF0 | cp >> 18); *out++ = (char)(0x80 | (cp >> 12 & 63)); *out++ = (char)(0x80 | (cp >> 6 & 63)); *out++ = (char)(0x80 | (cp & 63)); }
                break;
            }
            default: return fail("bad escape");
            }
        }
        if (p == end) return fail("unterminated string");
        size = (uint64_t)(out - text);
        p++;   /* the closing quote (the decoded text may end before it) */
        return true;
    }
    bool literal(const char* word)
    {
        const size_t n = strlen(word);
        if ((size_t)(end - p) < n || memcmp(p, word, n)) return fail("unexpected character");
        p += n; return true;
    }
    bool value(int32_t i, int depth)
    {
        if (depth > 64) return fail("too deeply nested");
        skip();
        if (p == end) return fail("unexpected end");
        LunaJsonNode* n = &nodes[i];
        if (*p == '{' || *p == '[') {
            const bool obj = *p++ == '{';
            n->type = obj ? LUNA_JSON_OBJECT : LUNA_JSON_ARRAY;
            int32_t prev = -1;
            for (;;) {
                skip();
                if (p < end && *p == (obj ? '}' : ']')) { p++; return true; }
                const char* key = nullptr; uint64_t ksize = 0;
                if (obj) {
                    if (p == end || *p != '"') return fail("expected a key");
                    p++;
                    if (!string(key, ksize)) return false;
                    skip();
                    if (p == end || *p != ':') return fail("expected ':'");
                    p++;
                }
                const int32_t c = alloc();
                if (c < 0) return false;
                nodes[c].key = key; nodes[c].key_size = ksize;
                if (!value(c, depth + 1)) return false;
                n = &nodes[i];
                if (prev < 0) n->first = c; else nodes[prev].next = c;
                prev = c; n->count++;
                skip();
                if (p < end && *p == ',') { p++; continue; }   /* a trailing comma is allowed */
                if (p < end && *p == (obj ? '}' : ']')) { p++; return true; }
                return fail(obj ? "expected ',' or '}'" : "expected ',' or ']'");
            }
        }
        if (*p == '"') { p++; n->type = LUNA_JSON_STRING; return string(n->text, n->text_size); }
        if (*p == 't') { n->type = LUNA_JSON_BOOL; n->boolean = 1; return literal("true"); }
        if (*p == 'f') { n->type = LUNA_JSON_BOOL; return literal("false"); }
        if (*p == 'n') { n->type = LUNA_JSON_NULL; return literal("null"); }
        if (*p == '-' || (*p >= '0' && *p <= '9')) {
            char* s = p; bool flt = false;
            if (*p == '-') p++;
            if (p == end || *p < '0' || *p > '9') return fail("bad number");
            while (p < end && ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'e' || *p == 'E' || *p == '+' || *p == '-')) {
                if (*p == '.' || *p == 'e' || *p == 'E') flt = true;
                p++;
            }
            std::string num(s, p);
            char* stop = nullptr;
            if (flt) {
                n->type = LUNA_JSON_FLOAT; n->number = strtod(num.c_str(), &stop); n->integer = (int64_t)n->number;
            } else {
                n->type = LUNA_JSON_INT; n->integer = strtoll(num.c_str(), &stop, 10); n->number = (double)n->integer;
            }
            if (!stop || *stop) return fail("bad number");
            return true;
        }
        return fail("unexpected character");
    }
};

int32_t api_json_parse(char* text, uint32_t size, LunaJsonNode* nodes, uint32_t capacity, LunaJsonError* error)
{
    if (error) *error = LunaJsonError{};
    if (!text || !nodes || !capacity) return LUNA_E_ARGS;
    JsonParser j{ text, text + size, text, nodes, capacity, 0, error };
    const int32_t root = j.alloc();
    bool ok = root == 0 && j.value(0, 0);
    if (ok) { j.skip(); if (j.p != j.end && !j.msg) ok = j.fail("text after the value"); }
    if (j.full) return LUNA_E_TOO_LARGE;
    if (!ok || j.msg) {
        if (error) {
            uint32_t line = 1, col = 1;
            for (char* q = j.begin; q < j.p && q < j.end; q++) { if (*q == '\n') { line++; col = 1; } else col++; }
            error->line = line; error->column = col; error->message = j.msg ? j.msg : "invalid JSON";
        }
        return LUNA_E_JSON;
    }
    return (int32_t)j.used;
}

/* ---- files ---------------------------------------------------------------------- */

bool valid_path(const char* path, bool allow_empty)
{
    if (!path) return false;
    if (!*path) return allow_empty;
    const char* s = path;
    for (;;) {
        const char* e = s;
        while (*e && *e != '/') {
            const char ch = *e;
            if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '-')) return false;
            e++;
        }
        const size_t n = (size_t)(e - s);
        if (n == 0 || (n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.')) return false;
        if (!*e) return true;
        s = e + 1;
    }
}

bool root_dir(LunaMod* m, int32_t root, std::string& out)
{
    if (!m) return false;
    if (root == LUNA_ROOT_MOD) { out = m->dir; return true; }
    if (root == LUNA_ROOT_CONFIG) { out = m->config_dir; return true; }
    return false;
}

#ifdef _WIN32
std::wstring wide(const std::string& s)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, NULL, 0);
    std::wstring w(n > 0 ? (size_t)n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}
std::string narrow(const wchar_t* w)
{
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    std::string s(n > 0 ? (size_t)n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, NULL, NULL);
    return s;
}

int32_t api_file_read(LunaMod* m, int32_t root, const char* path, void* buffer, uint32_t capacity, uint32_t* size)
{
    std::string dir;
    if (!valid_path(path, false)) return LUNA_E_PATH;
    if (!root_dir(m, root, dir) || (!buffer && capacity)) return LUNA_E_ARGS;
    FILE* f = _wfopen(wide(dir + "/" + path).c_str(), L"rb");
    if (!f) return LUNA_E_IO;
    _fseeki64(f, 0, SEEK_END);
    const long long n = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
    if (size) *size = n < 0 ? 0 : n > 0xFFFFFFFFll ? 0xFFFFFFFFu : (uint32_t)n;
    if (n < 0) { fclose(f); return LUNA_E_IO; }
    if (n > (long long)capacity) { fclose(f); return LUNA_E_TOO_LARGE; }
    const size_t got = n ? fread(buffer, 1, (size_t)n, f) : 0;
    fclose(f);
    return got == (size_t)n ? LUNA_OK : LUNA_E_IO;
}

int32_t api_file_write(LunaMod* m, int32_t root, const char* path, const void* data, uint32_t size)
{
    std::string dir;
    if (!valid_path(path, false)) return LUNA_E_PATH;
    if (!root_dir(m, root, dir) || (!data && size)) return LUNA_E_ARGS;
    /* The folders on the way, the root included. */
    std::string full = dir + "/" + path;
    for (size_t i = 0; i < full.size(); i++)
        if ((full[i] == '/' || full[i] == '\\') && i > 2) CreateDirectoryW(wide(full.substr(0, i)).c_str(), NULL);
    FILE* f = _wfopen(wide(full).c_str(), L"wb");
    if (!f) return LUNA_E_IO;
    const size_t put = size ? fwrite(data, 1, size, f) : 0;
    const bool ok = fclose(f) == 0 && put == size;
    return ok ? LUNA_OK : LUNA_E_IO;
}

int32_t api_file_list(LunaMod* m, int32_t root, const char* path, LunaDirFn fn, void* user)
{
    std::string dir;
    if (!valid_path(path, true)) return LUNA_E_PATH;
    if (!root_dir(m, root, dir) || !fn) return LUNA_E_ARGS;
    if (*path) dir += std::string("/") + path;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wide(dir + "/*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return LUNA_E_IO;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        fn(narrow(fd.cFileName).c_str(), (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0, user);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return LUNA_OK;
}
#else
int32_t api_file_read(LunaMod*, int32_t, const char*, void*, uint32_t, uint32_t*) { return LUNA_E_IO; }
int32_t api_file_write(LunaMod*, int32_t, const char*, const void*, uint32_t) { return LUNA_E_IO; }
int32_t api_file_list(LunaMod*, int32_t, const char*, LunaDirFn, void*) { return LUNA_E_IO; }
#endif

/* ---- the mod list (API 3) --------------------------------------------------------- */

uint32_t api_mod_count()
{
    std::lock_guard<std::mutex> lk(g_mu);
    return (uint32_t)g_mods.size();
}

LunaMod* mod_at(uint32_t index)
{
    std::lock_guard<std::mutex> lk(g_mu);
    return index < g_mods.size() ? g_mods[index] : nullptr;
}

/* The LunaSDK mods of this run. Not the ones the launcher has off, and no UI
 * blocks: LunaSDK's UI patches do not exist here. */
int32_t api_mod_info(uint32_t index, LunaModInfo* out)
{
    LunaMod* m = mod_at(index);
    if (!m || !out) return LUNA_E_ARGS;
    *out = LunaModInfo{};
    out->guid = m->guid.c_str(); out->name = m->name.c_str(); out->author = m->author.c_str();
    out->description = m->description.c_str(); out->version = m->version.c_str(); out->folder = m->folder.c_str();
    out->module = m->module.c_str(); out->icon = m->icon.c_str();
    out->state = m->state;
    out->reason = m->state == LUNA_MOD_FAILED ? "it did not start: see log.txt" : "";
    out->unsafe = m->unsafe;
    out->lang = "";
    return LUNA_OK;
}

int32_t api_mod_file_read(uint32_t index, const char* path, void* buffer, uint32_t capacity, uint32_t* size)
{
    LunaMod* m = mod_at(index);
    return m ? api_file_read(m, LUNA_ROOT_MOD, path, buffer, capacity, size) : LUNA_E_ARGS;
}

/* The mod's manifest (LunaSDK docs/mod-manifest.md): guid, and "unsafe" with
 * the EBOOT it was built against. */
void read_manifest(LunaMod* m)
{
    std::vector<char> text(16 * 1024 + 1);
    uint32_t n = 0;
    if (api_file_read(m, LUNA_ROOT_MOD, "mod.json", text.data(), 16 * 1024, &n) != LUNA_OK) return;
    LunaJsonNode nodes[256];
    LunaJsonError e;
    if (api_json_parse(text.data(), n, nodes, 256, &e) <= 0 || nodes[0].type != LUNA_JSON_OBJECT) return;
    bool unsafe = false;
    std::string sha;
    for (int32_t i = nodes[0].first; i >= 0; i = nodes[i].next) {
        const std::string key(nodes[i].key, (size_t)nodes[i].key_size);
        if (nodes[i].type == LUNA_JSON_STRING) {
            const std::pair<const char*, std::string*> fields[] = {
                { "guid", &m->guid }, { "name", &m->name }, { "author", &m->author }, { "description", &m->description },
                { "version", &m->version }, { "module", &m->module }, { "icon", &m->icon } };
            for (auto& f : fields) if (key == f.first) f.second->assign(nodes[i].text, (size_t)nodes[i].text_size);
        }
        if (key == "unsafe" && nodes[i].type == LUNA_JSON_BOOL) unsafe = nodes[i].boolean != 0;
        if (key == "eboot_sha1" && nodes[i].type == LUNA_JSON_STRING) sha.assign(nodes[i].text, (size_t)nodes[i].text_size);
    }
    /* Unsafe mods hook raw addresses: only right on the executable they name. */
    m->unsafe = unsafe && sha == kEbootSha1;
    if (unsafe && !m->unsafe)
        mod_log(m, "unsafe mod built for EBOOT %s, this game is %s: hook_address and write_memory refused",
                sha.empty() ? "(none)" : sha.c_str(), kEbootSha1);
}

void init_once()
{
    if (!g_names.empty()) return;
    size_t dropped = 0;
    const size_t total = sizeof kLunaFunctions / sizeof kLunaFunctions[0];
    for (const LunaSym& s : kLunaFunctions) {
        /* The name is only right where the code it names is. */
        if (!g_api->find_function(s.code) || !g_api->guest_valid(s.code, 4) || rd32(s.code) != s.first) { dropped++; continue; }
        g_names.emplace(s.name, &s);
        g_by_code.emplace(s.code, &s);
        if (s.opd) g_by_opd.emplace(s.opd, &s);
    }
    mod_log(nullptr, "LunaSDK names: %u of %u match this game%s", (unsigned)(total - dropped), (unsigned)total,
            dropped ? " (the others are refused)" : "");

    g_game.game = "acit";
    g_game.title = kTitle;
    g_game.title_id = "BCUS98124";
    g_game.app_ver = "01.00";
    g_game.eboot_sha1 = kEbootSha1;
    g_game.toc = kToc;

    g_lapi.size = sizeof g_lapi;
    g_lapi.api_version = 3;   /* LUNA_API_VERSION this implements */
    g_lapi.log = api_log;
    g_lapi.hook_function = api_hook_function;
    g_lapi.hook_vtable = api_hook_vtable;
    g_lapi.unhook = api_unhook;
    g_lapi.call_original = api_call_original;
    g_lapi.resolve = api_resolve;
    g_lapi.game = &g_game;
    g_lapi.mod_guid = api_mod_guid;
    g_lapi.resolve_global = api_resolve_global;
    g_lapi.file_read = api_file_read;
    g_lapi.file_write = api_file_write;
    g_lapi.file_list = api_file_list;
    g_lapi.json_parse = api_json_parse;
    g_lapi.hook_address = api_hook_address;
    g_lapi.write_memory = api_write_memory;
    g_lapi.mod_count = api_mod_count;
    g_lapi.mod_info = api_mod_info;
    g_lapi.hook_table = api_hook_table;
    g_lapi.mod_file_read = api_mod_file_read;

    g_ext.size = sizeof g_ext;
    g_ext.racit = g_api;
    g_ext.guest_base = g_api->guest_base;
    g_ext.call = ext_call;
}

std::string parent(const std::string& p)
{
    const size_t s = p.find_last_of("/\\");
    return s == std::string::npos ? std::string(".") : p.substr(0, s);
}

} // namespace

/* mods.cpp, once: the API to build on, the owner of every LunaSDK site's
 * RACiT hook, and what the layer needs of the game (luna_host.h). */
extern "C" void racit_luna_init(const racit_api* api, racit_mod* owner, const LunaEngine* engine)
{
    g_api = api;
    g_owner = owner;
    g_engine = *engine;
}

const LunaEngine& luna_engine() { return g_engine; }
const LunaApi& luna_api() { return g_lapi; }
const racit_api& luna_racit() { return *g_api; }
racit_ppu* luna_current() { return t_cur; }
void luna_log(LunaMod* m, const char* fmt, ...)
{
    char buf[512];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    g_api->log(m ? m->rm : g_owner, "%s", buf);
}

typedef int (*LunaModuleStart)(uint64_t argc, void* argp);

/* The mod's own folder (LUNA_ROOT_MOD) is the one named id at or above the
 * module's, if any; its config folder is modconfigs/ beside the mods folder,
 * as on the PS3 (USRDIR/mods, USRDIR/modconfigs). */
static LunaMod* make_mod(racit_mod* rm, const char* id, const char* module_dir)
{
    init_once();
    LunaMod* m = new LunaMod;
    m->rm = rm;
    m->id = m->guid = id ? id : "";
    std::string dir = module_dir ? module_dir : ".";
    for (std::string d = dir; d.size() > 3; d = parent(d)) {
        const size_t s = d.find_last_of("/\\");
        if (s != std::string::npos && d.substr(s + 1) == m->id) { dir = d; break; }
    }
    m->dir = dir;
    const size_t s = dir.find_last_of("/\\");
    m->folder = s == std::string::npos ? dir : dir.substr(s + 1);
    m->config_dir = parent(parent(dir)) + "/modconfigs";
    read_manifest(m);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_mods.push_back(m);
    }
    mod_log(m, "LunaSDK mod %s", m->guid.c_str());
    return m;
}

/* After module_start: 0 if the mod stays, else its hooks come off. */
static int finish(LunaMod* m, int rc)
{
    if (rc == 0 || rc == 1) { m->state = LUNA_MOD_LOADED; return 0; }   /* resident, or done */
    m->state = LUNA_MOD_FAILED;
    mod_log(m, "module_start returned %d -- its hooks are removed", rc);
    std::vector<LunaHook*> mine;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (size_t i = 0; i < g_nsites; i++)
            for (LunaHook* h : *g_sites[i].chain.load()) if (h->mod == m) mine.push_back(h);
    }
    for (LunaHook* h : mine) api_unhook(h);
    return rc;
}

/* mods.cpp, for a DLL that exports module_start; dll_dir is its folder.
 * Returns 0 if the mod stays loaded. */
extern "C" int racit_luna_load(racit_mod* rm, const char* id, const char* dll_dir, void* module_start)
{
    if (!g_api || !module_start) return -1;
    LunaMod* m = make_mod(rm, id, dll_dir);
    LunaStartRacit st;
    st.start.magic = LUNA_START_MAGIC;
    st.start.size = sizeof st;
    st.start.api = &g_lapi;
    st.start.mod = m;
    st.racit = &g_ext;
    return finish(m, ((LunaModuleStart)module_start)(0, &st));
}

/* mods.cpp, for a PS3 module; dir is its folder. */
extern "C" int racit_luna_load_sprx(racit_mod* rm, const char* id, const char* dir, const char* path)
{
    if (!g_api || !path) return -1;
    LunaMod* m = make_mod(rm, id, dir);
    return finish(m, luna_sprx_start(m, path));
}

/* The crash report: the LunaSDK functions each mod hooks. */
extern "C" int racit_luna_crash_note(char* buf, int cap)
{
    if (cap <= 0 || g_mods.empty()) return 0;
    int n = 0;
    for (LunaMod* m : g_mods) {
        int k = 0;
        for (size_t i = 0; i < g_nsites && n < cap; i++)
            for (LunaHook* h : *g_sites[i].chain.load())
                if (h->mod == m && n < cap) {
                    auto s = g_by_code.find(g_sites[i].code);
                    n += snprintf(buf + n, (size_t)(cap - n), "%s%s", k++ ? "," : (std::string("\n[CRASH] LunaSDK mod ") + m->guid + ": ").c_str(),
                                  s != g_by_code.end() ? s->second->name : "?");
                }
    }
    return n < cap ? n : cap - 1;
}
