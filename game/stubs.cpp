/*
 * ps3recomp game project -- game-specific hooks and overrides.
 *
 * main.cpp is the runner and is game-agnostic. This file is where a port puts
 * everything that is not: the PRX loading hook it must answer, overrides for
 * firmware functions the HLE library gets wrong for this title, and patches
 * over recompiled code.
 *
 * It starts out as the empty version of all of that, which is what a game with
 * no lifted PRX and no overrides needs.
 */

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cstdint>

#include "ps3emu/ps3types.h"
#include "ps3emu/error_codes.h"
#include "rsx_host_ui.h"   /* "Clank levels" in the Settings menu (racacit_level_change) */

/* ---------------------------------------------------------------------------
 * PRX loading
 *
 * main.cpp calls this once, after the lifted function table is registered and
 * vm_base is live, before the game runs. A title that lifts a real system PRX
 * -- libsre, which is cellSpurs and cellSync -- loads its image into guest RAM
 * here and registers its exports. Most ports never need to: the HLE library
 * answers those modules instead.
 * -----------------------------------------------------------------------*/

/* A Crack in Time: real libsre (cellSpurs) via LLE, when scripts/lift_libsre.py
 * has produced game/prx/. The symbols are weak so the port still builds and
 * runs on HLE SPURS without the (firmware-derived, local-only) lift. */
#include "prx_loader.h"

typedef struct { uint64_t addr; void (*func)(void*); const char* name; } prx_fe;
extern "C" {
    extern const uint8_t    libsre_image[]          __attribute__((weak));
    extern const uint32_t   libsre_image_size       __attribute__((weak));
    extern const uint32_t   libsre_base             __attribute__((weak));
    extern const prx_export libsre_exports[]        __attribute__((weak));
    extern const uint32_t   libsre_export_count     __attribute__((weak));
    extern const prx_fe     libsre_function_table[] __attribute__((weak));
    extern const uint64_t   libsre_function_table_count __attribute__((weak));
    void ppu_register_function(uint64_t addr, void (*fn)(void*));
}

static void racacit_prx_register(uint32_t guest_addr, void (*host)(void*))
{
    ppu_register_function(guest_addr, host);
}

extern "C" void racacit_discord_start(void);   /* game/discord_rpc.cpp */
extern "C" void racacit_prompts_start(void);   /* game/button_prompts.cpp */

extern "C" void ps3_load_prx_modules(void)
{
    racacit_discord_start();   /* optional Rich Presence; off without a client id */
    racacit_prompts_start();   /* button prompts follow the controller layout */
    if (!&libsre_image_size || !&libsre_function_table_count) {
        printf("[prx] libsre not lifted -- using HLE cellSpurs\n");
        return;
    }
    if (getenv("RACACIT_HLE_SPURS")) {
        printf("[prx] RACACIT_HLE_SPURS set -- skipping real libsre\n");
        return;
    }
    prx_module m;
    memset(&m, 0, sizeof m);
    m.name         = "libsre";
    m.base         = libsre_base;
    m.image        = libsre_image;
    m.image_size   = libsre_image_size;
    m.funcs        = (const prx_func_entry*)libsre_function_table;
    m.func_count   = libsre_function_table_count;
    m.exports      = libsre_exports;
    m.export_count = libsre_export_count;
    prx_load_result r = prx_load_module(&m, racacit_prx_register);
    printf("[prx] libsre LLE: ok=%d funcs=%u base=0x%08X size=0x%X exports=%u\n",
           r.ok, r.funcs_registered, r.base, r.image_size, prx_export_registry_count());
}

/* ---------------------------------------------------------------------------
 * Example: Override a specific NID
 *
 * The module system resolves function imports by NID.  To replace a default
 * HLE stub with custom logic, register your function at init time.
 * -----------------------------------------------------------------------*/

/*
 * Example: override cellGcmSetFlipMode (NID 0xA53D12AE) to force vsync.
 *
 *   static void my_cellGcmSetFlipMode(u32 mode)
 *   {
 *       printf("[hook] cellGcmSetFlipMode: forcing VSYNC (was %u)\n", mode);
 *       // Force vsync regardless of what the game requested
 *       cellGcmSetFlipMode(CELL_GCM_DISPLAY_VSYNC);
 *   }
 *
 * Then in your init code:
 *
 *   ps3::modules::override_nid(0xA53D12AE,
 *       reinterpret_cast<void*>(my_cellGcmSetFlipMode));
 */

/* ---------------------------------------------------------------------------
 * Example: Hook into module loading
 *
 * You can intercept cellSysmoduleLoadModule to perform custom actions
 * when a particular module is loaded.
 * -----------------------------------------------------------------------*/

/*
 *   static s32 my_loadmodule_hook(u16 id)
 *   {
 *       printf("[hook] Module 0x%04X loaded\n", id);
 *
 *       if (id == CELL_SYSMODULE_AUDIO) {
 *           // Perform custom audio backend initialization
 *           init_my_audio_backend();
 *       }
 *
 *       // Call the original implementation
 *       return cellSysmoduleLoadModule(id);
 *   }
 */

/* ---------------------------------------------------------------------------
 * Game-specific patches
 *
 * Sometimes you need to patch recompiled code at specific addresses.
 * Use the patch system to modify behavior without editing generated code.
 * -----------------------------------------------------------------------*/

/*
 *   // Skip an integrity check at guest address 0x00812FA0
 *   ps3::patches::nop_range(0x00812FA0, 0x00812FB0);
 *
 *   // Replace a function call with a direct return
 *   ps3::patches::force_return(0x009A1000, 0);  // return 0
 */

/* ---------------------------------------------------------------------------
 * Guest setjmp/longjmp (Lua error handling) -- see patch-lift (rust/racit-lift).
 * A per-thread stack of host jmp_bufs keyed by the 16-byte-aligned guest
 * jmp_buf address (the guest routines align it the same way).
 * -----------------------------------------------------------------------*/
#include "ps3_setjmp.h"   /* non-unwinding on Windows (tools/ps3recomp/runtime/platform) */
typedef struct RacJbFrame { jmp_buf env; uint32_t guest_buf; struct RacJbFrame* prev; } RacJbFrame;
static thread_local RacJbFrame* t_jb_top = nullptr;

extern "C" void racacit_jb_push(RacJbFrame* f, uint32_t guest_buf)
{
    f->guest_buf = (guest_buf + 15u) & ~15u;
    f->prev = t_jb_top;
    t_jb_top = f;
}

extern "C" void racacit_jb_pop(RacJbFrame* f)
{
    /* Normal exit of the protected frame: drop it (and anything above it,
     * which can only be stale if an inner frame was skipped). */
    t_jb_top = f->prev;
}

extern "C" void racacit_longjmp(uint32_t guest_buf)
{
    uint32_t g = (guest_buf + 15u) & ~15u;
    for (RacJbFrame* f = t_jb_top; f; f = f->prev) {
        if (f->guest_buf == g) {
            t_jb_top = f;        /* frames above the target are unwound */
            longjmp(f->env, 1);
        }
    }
    fprintf(stderr, "[racacit] guest longjmp to 0x%08X with no live setjmp frame\n", guest_buf);
    abort();
}

/* ---------------------------------------------------------------------------
 * sceNpDrmIsAvailable / sceNpDrmIsAvailable2 (sceNp). Unregistered, the HLE
 * layer answered CELL_OK -- "licence present" -- for every path the title asked
 * about, so it went on to use content that is not there. Answer from the VFS:
 * no file, no licence. (There are no .rap licences in a disc dump, so an
 * .edat that does exist cannot be decrypted either; report it as unlicensed.)
 * -----------------------------------------------------------------------*/
#include "ppu_context.h"
extern "C" void ps3_hle_register_ctx(uint32_t nid, const char* name, void (*fn)(ppu_context*));
extern "C" uint8_t* vm_base;
static void racacit_npdrm_is_available(ppu_context* ctx)
{
    uint32_t p = (uint32_t)ctx->gpr[4];
    char path[512] = {0};
    if (p) { for (int i = 0; i < 511 && vm_base[p + i]; i++) path[i] = (char)vm_base[p + i]; }
    static int n = 0;
    if (n++ < 16) fprintf(stderr, "[sceNpDrm] IsAvailable('%s') -> LICENSE_NOT_FOUND\n", path);
    ctx->gpr[3] = (uint64_t)(int64_t)(int32_t)0x80029521;   /* SCE_NP_DRM_ERROR_LICENSE_NOT_FOUND */
}
__attribute__((constructor)) static void racacit_register_npdrm(void)
{
    ps3_hle_register_ctx(0xF042B14Fu, "sceNpDrmIsAvailable2", racacit_npdrm_is_available);
}

/* ---------------------------------------------------------------------------
 * Language (RACACIT_LANGUAGE: en, fr, es, de, it, nl -- the launcher's Settings > Game).
 * The title has no language menu of its own: it reads the PS3's system
 * language (cellSysutilGetSystemParamInt, CELL_SYSUTIL_SYSTEMPARAM_ID_LANG)
 * and loads that translation from the disc. The USA disc has the text and
 * speech of all six; its list of allowed languages stops at en, fr, es, and
 * patch-lift (rust/racit-lift) #15 opens it. The runtime's answer is always 1,
 * English (US). This handler gives the chosen one instead and answers
 * every other id exactly as the runtime's table does (v91: LANG and
 * ENTER_BUTTON_ASSIGN 1 = Cross, 0x141 and 0x152 1, the rest of its known
 * ids 0, unknown ids logged and 0). It is registered only for a language
 * other than English, so an English game runs the runtime's own handler.
 * -----------------------------------------------------------------------*/
extern "C" void vm_write32(uint64_t a, uint32_t v);
static uint32_t s_sys_lang = 1;   /* CELL_SYSUTIL_LANG_ENGLISH_US */
static void racacit_get_system_param_int(ppu_context* ctx)
{
    const uint32_t id = (uint32_t)ctx->gpr[3], ea = (uint32_t)ctx->gpr[4];
    if (!ea) { ctx->gpr[3] = (uint64_t)(int64_t)(int32_t)0x8002B002; return; }   /* CELL_SYSUTIL_ERROR_VALUE */
    uint32_t v = 0;
    switch (id) {
    case 0x0111: v = s_sys_lang; break;                         /* LANG */
    case 0x0112: case 0x0141: case 0x0152: v = 1; break;        /* ENTER_BUTTON_ASSIGN (Cross), 0x141, 0x152 */
    case 0x0114: case 0x0115: case 0x0116: case 0x0117:
    case 0x0121: case 0x0123: case 0x0151: case 0x0153: case 0x0156: v = 0; break;
    default: fprintf(stderr, "[cellSysutil] GetSystemParamInt: unknown id 0x%04X\n", id); break;
    }
    vm_write32(ea, v);
    ctx->gpr[3] = 0;
}
extern "C" void racacit_register_language(void)   /* main.cpp, after ppu_hle_init */
{
    const char* e = getenv("RACACIT_LANGUAGE");
    if (!e || !*e) return;
    char l[16] = {0};
    for (int i = 0; e[i] && i < 15; i++) l[i] = (char)((e[i] >= 'A' && e[i] <= 'Z') ? e[i] + 32 : e[i]);
    /* CELL_SYSUTIL_LANG_*, which the game's own language numbers match. */
    static const struct { const char* code; const char* name; uint32_t id; } langs[] = {
        { "fr", "french", 2 }, { "es", "spanish", 3 }, { "de", "german", 4 }, { "it", "italian", 5 }, { "nl", "dutch", 6 },
    };
    for (const auto& lang : langs) {
        if (strcmp(l, lang.code) && strcmp(l, lang.name) && (uint32_t)atoi(l) != lang.id) continue;
        s_sys_lang = lang.id;
        ps3_hle_register_ctx(0x40E895D3u, "cellSysutilGetSystemParamInt", racacit_get_system_param_int);
        fprintf(stderr, "[racacit] language: %s (system language %u)\n", lang.name, s_sys_lang);
        return;
    }
    /* English, or not one the disc has */
}

/* ---------------------------------------------------------------------------
 * Trophies. The set and the unlocks live in the runtime (libs/network/
 * sceNpTrophy.c: the disc's TROPHY.TRP, dev_hdd0/home/00000001/trophy/
 * NPWR00941_00/trophies.txt). One rule of this game's goes here.
 *
 * The bolt trophies -- 24 For a Rainy Day (10,000), 25 Greed is Good
 * (50,000), 31 Retirement Fund (250,000), 34 Thrifty (1,000,000) -- are asked
 * for by func_00169EDC from the game's stat 11 (bolts collected), for the
 * highest tier that stat is in ONLY: > 999,999 -> 34, else > 249,999 -> 31,
 * else > 49,999 -> 25, else > 9,999 -> 24. On a console the stat passes each
 * tier on its way up. A save already past a tier whose trophy was lost (RACiT
 * kept trophies inside builds\vNN until 0.9.7; the owner's 1M+ save asked for
 * 34 only) would never ask for the lower ones again. A higher tier means the
 * lower ones' counts were reached, so they come with it.
 * -----------------------------------------------------------------------*/
extern "C" int  sceNpTrophyHostUnlock(int trophyId, const char* why);
extern "C" void sceNpTrophySetUnlockHook(void (*hook)(int trophyId));
static void racacit_trophy_unlocked(int id)
{
    static const int tiers[] = { 24, 25, 31, 34 };
    for (int i = 1; i < 4; i++)
        if (id == tiers[i])
            for (int j = i - 1; j >= 0; j--)
                sceNpTrophyHostUnlock(tiers[j], "its bolt count is below the one just reached");
}
extern "C" void sceNpTrophySetUnlockGate(int (*gate)(void));
static void racacit_cheats_register(void);   /* the cheat menu (below, with the Lua runner) */
extern "C" void racacit_register_trophies(void)   /* main.cpp, after ppu_hle_init */
{
    sceNpTrophySetUnlockHook(racacit_trophy_unlocked);
    racacit_cheats_register();
}

extern "C" const char* racacit_lua_last_exec(void);
/* racacit: luaD_throw (0x50A83C) hook -- print the error object (Lua 5.1
 * layout: L->top at +8, 16-byte TValue with tt at +8, TString body at +16). */
extern "C" uint32_t vm_read32(uint64_t a);
extern "C" void racacit_lua_throw_hook(ppu_context* ctx)
{
    static int n = 0;
    if (n >= 40) return;
    uint32_t L = (uint32_t)ctx->gpr[3], code = (uint32_t)ctx->gpr[4];
    uint32_t top = vm_read32(L + 8);
    for (int sz = 16; sz >= 8; sz -= 8) {
        uint32_t o = top - sz, tt = vm_read32(o + (sz == 16 ? 8 : 4));
        if (tt == 4) {
            uint32_t ts = vm_read32(o), len = vm_read32(ts + 12);
            char buf[400]; uint32_t k = 0;
            for (; k < len && k < sizeof buf - 1; k++) buf[k] = (char)vm_base[ts + 16 + k];
            buf[k] = 0;
            fprintf(stderr, "[lua] error %u (tv%d): %s\n      last execute(\"%s\")\n", code, sz, buf, racacit_lua_last_exec()); n++;
            return;
        }
    }
    fprintf(stderr, "[lua] error %u (non-string error object, L=0x%08X top=0x%08X)\n", code, L, top); n++;
}

/* racacit: execute(<lua string>) entry (0x5069C) -- log what the scripts run. */
static thread_local char t_last_exec[600];
static void racacit_lua_alltrace_init(void);
extern "C" void racacit_lua_exec_hook(ppu_context* ctx)
{
    { static int once = 0; if (!once) { once = 1; racacit_lua_alltrace_init(); } }
    uint32_t p = (uint32_t)ctx->gpr[3];
    int k = 0;
    if (p) for (; k < 599 && vm_base[p + k]; k++) t_last_exec[k] = (char)vm_base[p + k];
    t_last_exec[k] = 0;
    static int trace = -1;   /* the environment once, not a getenv per script call */
    if (trace < 0) trace = getenv("RACACIT_LUA_EXEC_TRACE") ? 1 : 0;
    if (trace) fprintf(stderr, "[lua] execute(\"%s\")\n", t_last_exec);
}
extern "C" const char* racacit_lua_last_exec(void) { return t_last_exec; }

/* racacit: RACACIT_LUA_ALLTRACE=<map file> (diagnostic): every call from a
 * script into the engine -- the map lists each binding's code address and
 * name (out/lua_cfuncs.txt, from the EBOOT's registration tables) -- with its
 * arguments and what it returned. Thinned per name like RACACIT_LUA_CTRACE. */
extern "C" void (*g_ps3_icall_observer)(ppu_context*, uint32_t, int);
static uint32_t s_lmap_addr[4096]; static char s_lmap_name[4096][40]; static unsigned s_lmap_n;
static void racacit_lua_val(char* line, int& n, int cap, uint32_t o)
{
    const uint32_t v = vm_read32(o), tt = vm_read32(o + 4);
    if (tt == 4) { const uint32_t len = vm_read32(v + 12); n += snprintf(line + n, cap - n, "\"");
                   for (uint32_t j = 0; j < len && j < 48 && n < cap - 8; j++) line[n++] = (char)vm_base[v + 16 + j];
                   n += snprintf(line + n, cap - n, "\""); }
    else if (tt == 3) { float f; memcpy(&f, &v, 4); n += snprintf(line + n, cap - n, "%g", f); }
    else if (tt == 1) n += snprintf(line + n, cap - n, v ? "true" : "false");
    else if (tt == 0) n += snprintf(line + n, cap - n, "nil");
    else n += snprintf(line + n, cap - n, "<t%u %08X>", tt, v);
}
static void racacit_lua_observer(ppu_context* ctx, uint32_t tgt, int phase)
{
    unsigned lo = 0, hi = s_lmap_n;
    while (lo < hi) { const unsigned m = (lo + hi) / 2; if (s_lmap_addr[m] < tgt) lo = m + 1; else hi = m; }
    if (lo >= s_lmap_n || s_lmap_addr[lo] != tgt) return;
    static thread_local uint32_t t_L;
    static unsigned counts[4096];
    if (phase == 0) {
        const unsigned c = ++counts[lo];
        if (c > 8 && (c & (c - 1))) { t_L = 0; return; }
        const uint32_t L = (uint32_t)ctx->gpr[3], top = vm_read32(L + 8), base = vm_read32(L + 12);
        t_L = L;
        char line[480]; int n = snprintf(line, sizeof line, "[lcall] %s #%u (", s_lmap_name[lo], c);
        for (uint32_t o = base, i = 0; o < top && i < 5 && n < 380; o += 8, i++) {
            if (i) n += snprintf(line + n, sizeof line - n, ", ");
            racacit_lua_val(line, n, sizeof line, o);
        }
        n += snprintf(line + n, sizeof line - n, ")");
        fprintf(stderr, "%s%c", line, 10);
    } else if (t_L) {
        const int nres = (int)(int32_t)ctx->gpr[3];
        if (nres > 0 && nres < 8) {
            const uint32_t top = vm_read32(t_L + 8);
            char line[300]; int n = snprintf(line, sizeof line, "[lcall]   -> %s:", s_lmap_name[lo]);
            for (int i = nres; i >= 1 && n < 240; i--) { n += snprintf(line + n, sizeof line - n, " "); racacit_lua_val(line, n, sizeof line, top - 8u * (uint32_t)i); }
            fprintf(stderr, "%s%c", line, 10);
        }
        t_L = 0;
    }
}
static void racacit_lua_alltrace_init(void)   /* first script execute(): settings are in the environment by then */
{
    const char* f = getenv("RACACIT_LUA_ALLTRACE");
    if (!f) return;
    FILE* fp = fopen(f, "r");
    if (!fp) return;
    char nm[64]; unsigned a;
    while (s_lmap_n < 4096 && fscanf(fp, "%x %63s", &a, nm) == 2) { s_lmap_addr[s_lmap_n] = a; strncpy(s_lmap_name[s_lmap_n], nm, 39); s_lmap_n++; }
    fclose(fp);
    g_ps3_icall_observer = racacit_lua_observer;
    fprintf(stderr, "[lcall] tracing %u script bindings%c", s_lmap_n, 10);
}

/* racacit: RACACIT_LUA_CTRACE=1 (diagnostic) -- the entry of the script
 * functions patch-lift lists (scenes, speech, cameras, control), with up to
 * four arguments. Lua 5.1 with 8-byte TValues (value, then type; numbers are
 * floats): L->top at +8, L->base at +12. Repeats of one name are thinned. */
extern "C" void vm_write32(uint64_t a, uint32_t v);
static void racacit_lua_note_state(uint32_t L);
static void racacit_lua_file(ppu_context* ctx, uint32_t L);
static int racacit_lua_run(ppu_context* ctx, uint32_t L, const char* code, int quiet = 0);
static void racacit_level_fix(ppu_context* ctx, uint32_t L, int at_wait);
extern "C" void ds_player_stop_lines(int all);
extern "C" void ds_player_stream_pause(uint32_t stream, int on);
extern "C" unsigned long long ps3_qpc_us(void);
/* func_0099B4E0, SCREAM's stream pause callback (r3 the stream, r4 paused), patched in by
 * patch-lift. It fires for every stream at every start too, paused then resumed: only a
 * stream that stays paused means anything (ds_player.c). RACACIT_DS_DEBUG=1 logs them. */
extern "C" void racacit_stream_pause_hook(ppu_context* ctx)
{
    const int on = (uint32_t)ctx->gpr[4] != 0;
    { static int dbg = -1; if (dbg < 0) { const char* e = getenv("RACACIT_DS_DEBUG"); dbg = e && *e == '1'; }
      static int n; if (dbg && n < 2000) { n++; fprintf(stderr, "[ds-pause] %llu us stream %08X: %s%c", ps3_qpc_us(), (uint32_t)ctx->gpr[3], on ? "paused" : "resumed", 10); } }
    ds_player_stream_pause((uint32_t)ctx->gpr[3], on);
}
extern "C" void racacit_luac_trace(ppu_context* ctx, const char* name)
{
    /* The game ending speech: the controller's copy ends with it (the radio at DisableRadio
     * and on a station change; everything when a scene or a landing clears the VO). */
    if (name[0] == 's') {
        if (!strcmp(name, "stop_vo")) ds_player_stop_lines(0);
        else if (!strcmp(name, "stop_all_vo") || !strcmp(name, "space_land_ship")) ds_player_stop_lines(1);
    }
    racacit_lua_note_state((uint32_t)ctx->gpr[3]);   /* RACACIT_LUA_FILE (test hook) */
    racacit_lua_file(ctx, (uint32_t)ctx->gpr[3]);
    racacit_level_fix(ctx, (uint32_t)ctx->gpr[3], 0);
    /* RACACIT_SPACE_FREE_LANDING (default 1): every moon and planet in space
     * can be landed on. The space scripts gate them on story progress --
     * space_enable_moon / space_enable_planet(clue, enable, show), all false
     * until Vorselon's ships and Vorselon are beaten (space_sector_1
     * functions.lua) -- and this turns those arguments to true. 0 = the
     * original story lock. A planet the game takes off the map (show false:
     * Vorselon's ship once a visit is over, f_RemoveVorselon) stays off:
     * landing there starts a visit that has already ended, with no way back
     * to the Aphelion. */
    if (name[0] == 's' && (!strcmp(name, "space_enable_moon") || !strcmp(name, "space_enable_planet"))) {
        static int free_land = -1;
        if (free_land < 0) { const char* e = getenv("RACACIT_SPACE_FREE_LANDING"); free_land = !(e && *e == '0'); }
        const uint32_t L = (uint32_t)ctx->gpr[3], top = vm_read32(L + 8), base = vm_read32(L + 12);
        const int removed = name[13] == 'p' && top > base + 16 && vm_read32(base + 20) == 1 && !vm_read32(base + 16);
        if (free_land && !removed) {
            for (uint32_t o = base + 8; o < top && o < base + 24; o += 8) {   /* args 2 and 3: enable, show */
                vm_write32(o, 1); vm_write32(o + 4, 1);                      /* boolean true */
            }
            static int said = 0;
            if (said++ < 4) fprintf(stderr, "[space] %s: landing allowed (RACACIT_SPACE_FREE_LANDING)%c", name, 10);
        }
    }
    static int on = -1;
    if (on < 0) on = getenv("RACACIT_LUA_CTRACE") ? 1 : 0;
    if (!on) return;
    static const char* names[64]; static unsigned counts[64];
    unsigned k = 0;
    for (; k < 64 && names[k] && names[k] != name; k++) {}
    if (k == 64) return;
    names[k] = name;
    const unsigned c = ++counts[k];
    if (c > 8 && (c & (c - 1))) return;   /* the first 8, then powers of two */
    const uint32_t L = (uint32_t)ctx->gpr[3], top = vm_read32(L + 8), base = vm_read32(L + 12);
    char line[400]; int n = snprintf(line, sizeof line, "[luac] %s #%u (", name, c);
    for (uint32_t o = base, i = 0; o < top && i < 4 && n < 300; o += 8, i++) {
        const uint32_t v = vm_read32(o), tt = vm_read32(o + 4);
        if (i) n += snprintf(line + n, sizeof line - n, ", ");
        if (tt == 4) {
            const uint32_t len = vm_read32(v + 12);
            n += snprintf(line + n, sizeof line - n, "\"");
            for (uint32_t j = 0; j < len && j < 60 && n < 380; j++) line[n++] = (char)vm_base[v + 16 + j];
            n += snprintf(line + n, sizeof line - n, "\"");
        } else if (tt == 3) { float f; memcpy(&f, &v, 4); n += snprintf(line + n, sizeof line - n, "%g", f); }
        else if (tt == 1) n += snprintf(line + n, sizeof line - n, v ? "true" : "false");
        else if (tt == 0) n += snprintf(line + n, sizeof line - n, "nil");
        else if (tt == 7)   /* full userdata: the words after the 16-byte header */
            n += snprintf(line + n, sizeof line - n, "<ud 0x%08X: %08X %08X %08X %08X>", v,
                          vm_read32(v + 16), vm_read32(v + 20), vm_read32(v + 24), vm_read32(v + 28));
        else n += snprintf(line + n, sizeof line - n, "<t%u 0x%08X>", tt, v);
    }
    fprintf(stderr, "%s)\n", line);
}

/* ---------------------------------------------------------------------------
 * Per-object shadow maps: a caster's view-space box must be current
 *
 * func_005EDEE8 fits each shadow-casting moby's shadow map to the box at
 * moby+0xA0/+0xB0 -- the moby's bounds in CAMERA space (the bounds SPU job,
 * GUID 429de002, rotates them by the camera quaternion in the block at
 * 0x00F5D680). That job only revisits mobies that queued themselves for an
 * update this frame (the list func_00647F60 builds), so a static object keeps
 * the box of the camera it was first seen from. In Zolar Forest the crashed
 * ship's box was computed at load; once the camera moved its 1024x1024 shadow
 * map was fitted to empty space and its sun shadow never appeared.
 *
 * Its world-space bounding sphere (moby+0x70, x y z r -- kept current by the
 * same job) says where the box must be: when the stored box's centre is more
 * than a radius from the sphere's centre in today's camera space, the box is
 * rebuilt around that point, and from then on follows the sphere every frame
 * for as long as the game leaves it untouched. A box the game keeps current
 * is left exactly as computed. patch-lift calls this before the box is read.
 * RACACIT_KEEP_STALE_BOXES=1 turns it off.
 *
 * Not for a caster on the block's second light (public #223). func_005EDEE8
 * takes the light at +0x150 instead of +0x100 when bit 0x1000 of the root
 * moby's flags (+0x68) is set: a hero in the air, whose shadow then falls
 * straight below. The game writes those boxes every frame in THAT light's
 * space, far from the camera-space point worked out here, so each one looked
 * stale, was replaced, and the hero had no shadow for the whole jump.
 * RACACIT_JUMP_SHADOW=0 = the old way.
 * -----------------------------------------------------------------------*/
extern "C" void vm_write32(uint64_t a, uint32_t v);
static inline float racacit_rdf(uint32_t ea) { uint32_t u = vm_read32(ea); float f; memcpy(&f, &u, 4); return f; }
static inline void  racacit_wrf(uint32_t ea, float f) { uint32_t u; memcpy(&u, &f, 4); vm_write32(ea, u); }

/* The root of a moby's parent chain (word +0x58: slot in the low half, checked
 * against the slot's own +0x44), walked as func_005EDEE8 does; is its shadow lit
 * by the second light? */
static bool racacit_second_light(uint32_t moby)
{
    const uint32_t base = vm_read32(0x00F5CD00), count = vm_read32(0x00F5CD18);
    uint32_t root = moby;
    for (int i = 0; i < 16; i++) {
        const uint32_t link = vm_read32(root + 0x58), slot = link & 0xFFFFu;
        if (!base || (int32_t)slot >= (int32_t)count) break;
        const uint32_t up = base + slot * 0x180u;
        if (vm_read32(up + 0x44) != link || up == root) break;
        root = up;
    }
    return (vm_read32(root + 0x68) & 0x1000u) != 0;
}

extern "C" void racacit_caster_box(uint32_t moby)
{
    static int off = -1;
    if (off < 0) { const char* e = getenv("RACACIT_KEEP_STALE_BOXES"); off = (e && *e == '1') ? 1 : 0; }
    if (off || !moby) return;
    static int jump = -1;
    if (jump < 0) { const char* e = getenv("RACACIT_JUMP_SHADOW"); jump = (e && *e == '0') ? 0 : 1; }
    if (jump && racacit_second_light(moby)) {
        static int lg = -1; if (lg < 0) { const char* e = getenv("RACACIT_CASTER_LOG"); lg = (e && *e == '1') ? 1 : 0; }
        static unsigned n; if (lg && n < 400) { n++;
            fprintf(stderr, "[caster-box] moby 0x%08X: second light, box left at (%.1f %.1f %.1f)%c", moby,
                    0.5f * (racacit_rdf(moby + 0xA0) + racacit_rdf(moby + 0xB0)), 0.5f * (racacit_rdf(moby + 0xA4) + racacit_rdf(moby + 0xB4)),
                    0.5f * (racacit_rdf(moby + 0xA8) + racacit_rdf(moby + 0xB8)), 10); }
        return;
    }
    const float sx = racacit_rdf(moby + 0x70), sy = racacit_rdf(moby + 0x74),
                sz = racacit_rdf(moby + 0x78), r = racacit_rdf(moby + 0x7C);
    if (!(r > 0.0f) || r > 1.0e4f) return;
    /* The camera rotation the bounds job uses (x y z w at 0x00F5D690). */
    const float x = racacit_rdf(0x00F5D690), y = racacit_rdf(0x00F5D694),
                z = racacit_rdf(0x00F5D698), w = racacit_rdf(0x00F5D69C);
    const float n2 = x * x + y * y + z * z + w * w;
    if (!(n2 > 0.98f && n2 < 1.02f)) return;
    const float cx = (1 - 2 * (y * y + z * z)) * sx + 2 * (x * y - z * w) * sy + 2 * (x * z + y * w) * sz;
    const float cy = 2 * (x * y + z * w) * sx + (1 - 2 * (x * x + z * z)) * sy + 2 * (y * z - x * w) * sz;
    const float cz = 2 * (x * z - y * w) * sx + 2 * (y * z + x * w) * sy + (1 - 2 * (x * x + y * y)) * sz;
    const float bx = 0.5f * (racacit_rdf(moby + 0xA0) + racacit_rdf(moby + 0xB0));
    const float by = 0.5f * (racacit_rdf(moby + 0xA4) + racacit_rdf(moby + 0xB4));
    const float bz = 0.5f * (racacit_rdf(moby + 0xA8) + racacit_rdf(moby + 0xB8));
    const float dx = bx - cx, dy = by - cy, dz = bz - cz;
    /* A box this function wrote and the game has not rewritten since is
     * stale by definition: follow the sphere every frame. Waiting for a
     * radius of drift (the old rule) let a moving caster leave its box
     * behind -- the map is fitted to the box, so the part outside was cut
     * off in a straight line and the shadow jumped back each rebuild: the
     * owner's boxy shadows (worst on the moons' large static casters). */
    enum { OWN = 256 };
    static struct { uint32_t moby; float lo_x, hi_z; } own[OWN];
    const uint32_t k = (moby >> 4) & (OWN - 1);
    const int ours = own[k].moby == moby && own[k].lo_x == racacit_rdf(moby + 0xA0) && own[k].hi_z == racacit_rdf(moby + 0xB8);
    if (!ours && dx * dx + dy * dy + dz * dz <= r * r) return;   /* the game's current box */
    /* RACACIT_CASTER_LOG=1: each rebuild, with the box the game had (size) and the cube it gets. */
    { static int lg = -1; if (lg < 0) { const char* e = getenv("RACACIT_CASTER_LOG"); lg = (e && *e == '1') ? 1 : 0; }
      static unsigned n; if (lg && !ours && n < 400) { n++;
        fprintf(stderr, "[caster-box] moby 0x%08X r=%.1f old %.1fx%.1fx%.1f at (%.1f %.1f %.1f) -> cube %.1f at (%.1f %.1f %.1f)%c",
                moby, r, racacit_rdf(moby + 0xB0) - racacit_rdf(moby + 0xA0), racacit_rdf(moby + 0xB4) - racacit_rdf(moby + 0xA4),
                racacit_rdf(moby + 0xB8) - racacit_rdf(moby + 0xA8), bx, by, bz, 2 * r, cx, cy, cz, 10); } }
    racacit_wrf(moby + 0xA0, cx - r); racacit_wrf(moby + 0xA4, cy - r); racacit_wrf(moby + 0xA8, cz - r);
    racacit_wrf(moby + 0xB0, cx + r); racacit_wrf(moby + 0xB4, cy + r); racacit_wrf(moby + 0xB8, cz + r);
    own[k].moby = moby; own[k].lo_x = racacit_rdf(moby + 0xA0); own[k].hi_z = racacit_rdf(moby + 0xB8);
}

/* ---------------------------------------------------------------------------
 * Start skips any pre-rendered movie (RACACIT_START_SKIPS_MOVIES, default on)
 *
 * Insomniac's movie layer keeps a table of 32-byte slots: slot+0 is the BINK*,
 * slot+8 "stopped", slot+9 "loop". func_006511BC is the per-frame update for a
 * slot and returns 1 while the movie is still playing, 0 once it has ended --
 * its caller then stops and closes it. patch-lift (rust/racit-lift) routes that
 * return value and every BinkOpen (func_009A8798, called from func_0065282C)
 * through the two hooks below. A START press during a one-shot movie makes
 * the update report "ended", so the game's own end-of-movie path runs exactly
 * as when the last frame plays. Looping movies (the title screen's backdrop)
 * and the weapon-vendor previews (HOW_*_FMV) are left alone: those are part
 * of a menu, where START already means something.
 * -----------------------------------------------------------------------*/
extern "C" uint8_t  vm_read8(uint64_t a);
extern "C" int  ps3_pad_take_start_press(void);
extern "C" void ps3_pad_clear_start_press(void);

namespace {
struct MovieRec { uint32_t bink; int skippable; char name[48]; };
MovieRec g_movies[8];
int      g_movie_next;

int start_skips_enabled()
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_START_SKIPS_MOVIES"); on = (e && *e == '0') ? 0 : 1; }
    return on;
}

MovieRec* movie_find(uint32_t bink)
{
    for (auto& m : g_movies) if (m.bink && m.bink == bink) return &m;
    return nullptr;
}
}  // namespace

extern "C" void racacit_bink_opened(uint32_t bink, uint32_t path_ea)
{
    if (!bink) return;
    char path[160] = {0};
    for (unsigned i = 0; path_ea && i + 1 < sizeof path; i++) {
        char c = (char)vm_read8(path_ea + i);
        if (!c) break;
        path[i] = c;
    }
    const char* base = strrchr(path, '/');
    base = base ? base + 1 : path;
    char low[48] = {0};
    for (unsigned i = 0; base[i] && i + 1 < sizeof low; i++)
        low[i] = (char)((base[i] >= 'A' && base[i] <= 'Z') ? base[i] + 32 : base[i]);
    MovieRec& m = g_movies[g_movie_next++ & 7];
    m.bink = bink;
    m.skippable = strncmp(low, "how_", 4) != 0 && !strstr(low, "title");
    snprintf(m.name, sizeof m.name, "%s", low);
    ps3_pad_clear_start_press();   /* a press from before the movie must not skip it */
    fprintf(stderr, "[movie] open %s (bink 0x%08X)%s\n", m.name, bink,
            m.skippable && start_skips_enabled() ? " -- START skips" : "");
}

/* Frames a one-shot movie has played -- game/discord_rpc.cpp shows "Watching a
 * cutscene" while it moves. */
extern "C" volatile unsigned g_racacit_movie_frames = 0;

extern "C" uint32_t racacit_movie_update_hook(uint32_t slot, uint32_t playing)
{
    if (playing && vm_read32(slot) && !vm_read8(slot + 9)) g_racacit_movie_frames = g_racacit_movie_frames + 1;
    if (!playing) {                       /* played to the end: say so (test drivers) */
        MovieRec* m = movie_find(vm_read32(slot));
        if (m) { if (m->skippable) fprintf(stderr, "[movie] ended %s\n", m->name); m->bink = 0; }
        return playing;
    }
    if (!start_skips_enabled()) return playing;
    uint32_t bink = vm_read32(slot);
    if (!bink || vm_read8(slot + 9)) return playing;          /* no movie / looping */
    MovieRec* m = movie_find(bink);
    if (!m || !m->skippable) return playing;
    /* RACACIT_AUTOSKIP_MOVIES=1 (test drivers): every skippable movie ends on
     * its first frame, no START needed -- the test scripts do not sit through
     * cutscenes. Off by default; players skip with START. */
    static int s_auto = -1;
    if (s_auto < 0) { const char* e = getenv("RACACIT_AUTOSKIP_MOVIES"); s_auto = (e && *e == '1') ? 1 : 0; }
    if (!s_auto && !ps3_pad_take_start_press()) return playing;
    fprintf(stderr, "[movie] START: skipping %s\n", m->name);
    m->bink = 0;
    return 0;
}

/* ---------------------------------------------------------------------------
 * Boot without the logos (RACACIT_SKIP_INTRO=1) and without PRESS START
 * (RACACIT_SKIP_PRESS_START=1); both off by default, both in the Settings menu
 *
 * The title's cards (the Insomniac Games and Sony logos, the autosave notice
 * and the seizure warning) are the Scaleform main menu's own ActionScript
 * (mainmenu.swf in global_cached.psarc): CardController shows the entries of
 * <startMode>Cards one by one -- regularCards = insomLogo, sonyPresents,
 * autosaveCard, seizureCard; afterInstallCards = the two logos -- and calls
 * CreateMenu (the PRESS START screen) once cardIndex reaches the list's length
 * or the list is empty. func_004C8898 (update 1.20: func_004C9018) tells the
 * movie its startMode through the movie's SetVariable (vtable +0x30: r3 movie,
 * r4 name, r5 a GFxValue -- type at +0, value at +8 -- r6 1), then invokes the
 * movie's Init (func_0094EF08: r3 movie, r4 method, r5 argument format).
 *
 * racacit_front_end_cards runs right after the startMode SetVariable: for
 * "regular" and "afterInstall" the same SetVariable sets that mode's card list
 * to "" (an AS2 string: length 0), so the menu's first CardController goes
 * straight to CreateMenu. The install mode's cards (the HDD install and
 * subtitle choice) are left alone.
 *
 * racacit_front_end_menu runs right after Init and, with RACACIT_SKIP_PRESS_START=1
 * as well, skips PRESS START. It does what the movie itself does: it
 * calls CreateMenu (as CardController would), with introPause 0 so the
 * CardController never runs, then what the movie's onKeyDown does for START
 * on that screen -- RemoveTitle, RemoveStartPrompt, tempTimer 10 and tempFunc
 * "CreateOptions", which MenuController runs ten frames later. No input is
 * injected, so nothing else sees a START press; the save, profile and options
 * values the game sets before Init are read by the menu as usual. With the
 * logos shown, PRESS START stays: the menu would have to be opened after the
 * CardController's last card, which no hook here sees.
 * -----------------------------------------------------------------------*/
#ifdef __APPLE__
extern "C" int racacit_load_stats_on(void);      /* game/main.cpp, RACACIT_LOAD_STATS */
extern "C" double racacit_since_start_ms(void);
#endif
void func_004C64C8(ppu_context* ctx);
void func_0094EF08(ppu_context* ctx);
extern "C" void ps3_indirect_call(ppu_context* ctx);
extern "C" void vm_write8(uint64_t a, uint8_t v);
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);

/* Continue at start (RACACIT_AUTO_CONTINUE=1, off by default): boot past the
 * logos, PRESS START and the main menu into the latest save. It skips the
 * first two as the settings above do, then once the main menu is up presses
 * Cross on LOAD (the menu's first focus when there are saves) through the pad
 * (runtime cellPad.c racit_pad_host_press), and the load list that follows
 * takes the newest save without showing (cellSaveData.c
 * racit_save_autopick_once). With no save of this game it stays on the main
 * menu, where Cross would start a new game. A player who touches any control
 * first stops it there. */
#include <chrono>
#include <thread>
extern "C" void racit_pad_host_press(unsigned mask, int reports);
extern "C" void racit_pad_host_cancel(void);
extern "C" void racit_pad_host_clear(void);
extern "C" int racit_pad_player_active(void);
extern "C" void racit_save_autopick_once(void);
extern "C" void racit_save_autopick_cancel(void);
extern "C" int racit_save_autopick_pending(void);
extern "C" int racit_save_autopick_taken(void);
extern "C" int racit_save_any(const char* prefix);
static int front_end_auto_continue(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("RACACIT_AUTO_CONTINUE");
        const char* b = getenv("RACACIT_BENCHMARK");   /* the benchmark presses LOAD itself */
        on = (e && *e == '1' && !(b && *b == '1')) ? 1 : 0;
    }
    return on;
}
static void front_end_continue_run(void)
{
    using namespace std::chrono;
    const auto t0 = steady_clock::now();
    const auto ms = [&] { return (long long)duration_cast<milliseconds>(steady_clock::now() - t0).count(); };
    /* CreateOptions runs ten frames after Init; give the menu time to take input. */
    std::this_thread::sleep_for(milliseconds(1500));
    /* Armed once: a retry only presses Cross again while that same request is
     * still waiting, never after the Load list has taken it. */
    const int taken = racit_save_autopick_taken();
    racit_save_autopick_once();
    for (int tries = 0; tries < 8; tries++) {
        if (racit_pad_player_active()) {
            racit_save_autopick_cancel();
            fprintf(stderr, "[front-end] continue at start: a control was used, staying on the menu%c", 10);
            return;
        }
        if (racit_save_autopick_taken() != taken || !racit_save_autopick_pending()) {
            racit_pad_host_clear();
            fprintf(stderr, "[front-end] continue at start: the Load list took the press (%lld ms after the menu)%c", ms(), 10);
            return;
        }
        racit_pad_host_press(0x4000u, 6);   /* Cross */
        if (racit_pad_player_active()) {   /* Settings or a control in between: undo it */
            racit_pad_host_cancel();
            racit_save_autopick_cancel();
            fprintf(stderr, "[front-end] continue at start: a control was used, staying on the menu%c", 10);
            return;
        }
        fprintf(stderr, "[front-end] continue at start: Cross on LOAD at %lld ms%c", ms(), 10);
        for (int i = 0; i < 20; i++) {
            std::this_thread::sleep_for(milliseconds(100));
            if (!racit_save_autopick_pending()) {
                racit_pad_host_clear();
                fprintf(stderr, "[front-end] continue at start: the Load list took the press (%lld ms after the menu)%c", ms(), 10);
                return;
            }
        }
    }
    racit_pad_host_clear();   /* the press and the pick expire together */
    racit_save_autopick_cancel();
    fprintf(stderr, "[front-end] continue at start: the load list never came, staying on the menu%c", 10);
}

static int front_end_skip_intro(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_SKIP_INTRO"); on = (e && *e == '1') ? 1 : 0; }   /* off unless chosen: the seizure warning shows */
    return on || front_end_auto_continue();
}
static uint32_t s_front_end_menu;   /* movie handle whose PRESS START is skipped after Init */

/* The guest context around a call into the movie, and scratch memory for
 * strings and GFxValues below the guest stack pointer. */
struct FrontEndCall {
    uint64_t gpr[32], lr, ctr; double fpr[32]; u128 vr[32]; uint32_t cr, xer, fpscr, vscr;
    uint32_t buf, used;
};
static void front_end_enter(ppu_context* ctx, FrontEndCall& c)
{
    memcpy(c.gpr, ctx->gpr, sizeof c.gpr); memcpy(c.fpr, ctx->fpr, sizeof c.fpr); memcpy(c.vr, ctx->vr, sizeof c.vr);
    c.cr = ctx->cr; c.lr = ctx->lr; c.ctr = ctx->ctr; c.xer = ctx->xer; c.fpscr = ctx->fpscr; c.vscr = ctx->vscr;
    const uint32_t sp = (uint32_t)ctx->gpr[1];
    c.buf = (sp - 0x200u) & ~15u; c.used = 0;
    const uint32_t nsp = (sp - 0x400u) & ~15u;                /* a new frame below the scratch */
    vm_write32(nsp, 0); vm_write32(nsp + 4, sp);              /* back chain */
    ctx->gpr[1] = nsp;
}
static void front_end_leave(ppu_context* ctx, const FrontEndCall& c)
{
    memcpy(ctx->gpr, c.gpr, sizeof c.gpr); memcpy(ctx->fpr, c.fpr, sizeof c.fpr); memcpy(ctx->vr, c.vr, sizeof c.vr);
    ctx->cr = c.cr; ctx->lr = c.lr; ctx->ctr = c.ctr; ctx->xer = c.xer; ctx->fpscr = c.fpscr; ctx->vscr = c.vscr;
}
static uint32_t front_end_str(FrontEndCall& c, const char* s)
{
    const uint32_t n = (uint32_t)strlen(s) + 1u, at = c.buf + c.used;
    memcpy(vm_base + at, s, n);
    c.used = (c.used + n + 15u) & ~15u;
    return at;
}
static void front_end_drain(ppu_context* ctx)
{
    while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf(ctx); }
}
static uint32_t front_end_movie(ppu_context* ctx, uint32_t handle)
{
    ctx->gpr[3] = handle;                                     /* as func_004C8898: the movie from its handle */
    func_004C64C8(ctx);
    front_end_drain(ctx);
    return (uint32_t)ctx->gpr[3];
}
/* The movie's SetVariable with a GFxValue built from `like` (0x18 bytes, or zero). */
static int front_end_set(ppu_context* ctx, FrontEndCall& c, uint32_t movie, const char* name,
                         uint32_t type, uint64_t value, uint32_t like)
{
    const uint32_t nm = front_end_str(c, name), val = c.buf + c.used;
    c.used += 0x20u;
    for (uint32_t k = 0; k < 0x18u; k += 4) vm_write32(val + k, like ? vm_read32(like + k) : 0u);
    vm_write32(val, type);
    if (type == 3u) { vm_write32(val + 8u, (uint32_t)(value >> 32)); vm_write32(val + 12u, (uint32_t)value); }   /* big-endian double */
    else vm_write32(val + 8u, (uint32_t)value);
    const uint32_t opd = vm_read32(vm_read32(movie) + 0x30u);  /* SetVariable */
    ctx->gpr[3] = movie; ctx->gpr[4] = nm; ctx->gpr[5] = val; ctx->gpr[6] = 1;
    ctx->gpr[2] = vm_read32(opd + 4u);
    ctx->ctr = vm_read32(opd); ctx->lr = (uint32_t)c.lr;
    ps3_indirect_call(ctx);
    front_end_drain(ctx);
    ctx->gpr[2] = c.gpr[2];
    return (int)(uint8_t)ctx->gpr[3];
}
static int front_end_set_number(ppu_context* ctx, FrontEndCall& c, uint32_t movie, const char* name, double v)
{
    uint64_t bits; memcpy(&bits, &v, 8);
    return front_end_set(ctx, c, movie, name, 3u, bits, 0);   /* GFxValue number */
}
/* The movie's Invoke(method, "") through the game's own helper, as Init is called. */
static void front_end_invoke(ppu_context* ctx, FrontEndCall& c, uint32_t movie, const char* method)
{
    const uint32_t m = front_end_str(c, method), fmt = front_end_str(c, "");
    ctx->gpr[3] = movie; ctx->gpr[4] = m; ctx->gpr[5] = fmt; ctx->lr = (uint32_t)c.lr;
    func_0094EF08(ctx);
    front_end_drain(ctx);
    ctx->gpr[2] = c.gpr[2];
}

extern "C" void racacit_front_end_cards(ppu_context* ctx)
{
    if (!front_end_skip_intro()) return;
    const uint32_t val = (uint32_t)ctx->gpr[1] + 0x90u;
    if (vm_read32(val) != 4u) return;                         /* not a string: leave it */
    const uint32_t mode_ea = vm_read32(val + 8u);
    char mode[16] = {0};
    for (unsigned i = 0; mode_ea && i + 1 < sizeof mode; i++) { mode[i] = (char)vm_read8(mode_ea + i); if (!mode[i]) break; }
    if (strcmp(mode, "regular") && strcmp(mode, "afterInstall")) return;

    static FrontEndCall c;
    front_end_enter(ctx, c);
    char nm[32]; snprintf(nm, sizeof nm, "%sCards", mode);
    const uint32_t empty = front_end_str(c, "");
    const uint32_t movie = front_end_movie(ctx, (uint32_t)c.gpr[27]);
    const int ok = front_end_set(ctx, c, movie, nm, 4u, empty, val);   /* the game's own string GFxValue */
    front_end_leave(ctx, c);
    fprintf(stderr, "[front-end] startMode %s: %s = \"\" (intro cards skipped, RACACIT_SKIP_INTRO)%s\n",
            mode, nm, ok ? "" : " -- SetVariable said no");
    static int skip_start = -1;
    if (skip_start < 0) { const char* e = getenv("RACACIT_SKIP_PRESS_START"); skip_start = (e && *e == '1') ? 1 : 0; }
    s_front_end_menu = (ok && (skip_start || front_end_auto_continue())) ? (uint32_t)c.gpr[27] : 0u;
}

extern "C" void racit_benchmark_menu_open(void);   /* benchmark.cpp */
extern "C" void racacit_front_end_menu(ppu_context* ctx)
{
    const uint32_t handle = s_front_end_menu;
    if (!handle) return;
    s_front_end_menu = 0;
    static FrontEndCall c;
    front_end_enter(ctx, c);
    const uint32_t movie = front_end_movie(ctx, handle);
    int ok = front_end_set_number(ctx, c, movie, "introPause", 0.0);   /* no CardController */
    front_end_invoke(ctx, c, movie, "CreateMenu");
    /* the movie's onKeyDown for START on the PRESS START screen */
    front_end_invoke(ctx, c, movie, "RemoveTitle");
    front_end_invoke(ctx, c, movie, "RemoveStartPrompt");
    ok &= front_end_set_number(ctx, c, movie, "tempTimer", 10.0);
    ok &= front_end_set(ctx, c, movie, "tempFunc", 4u, front_end_str(c, "CreateOptions"), 0);
    front_end_leave(ctx, c);
    fprintf(stderr, "[front-end] PRESS START skipped: main menu opens (RACACIT_SKIP_PRESS_START)%s\n",
            ok ? "" : " -- SetVariable said no");
    racit_benchmark_menu_open();
    if (ok && front_end_auto_continue()) {
#ifdef RACACIT_BCES00511
        static const char kTitle[] = "BCES00511";
#else
        static const char kTitle[] = "BCUS98124";
#endif
        if (racit_save_any(kTitle)) std::thread(front_end_continue_run).detach();
        else fprintf(stderr, "[front-end] continue at start: no save yet, staying on the menu%c", 10);
    }
#ifdef __APPLE__
    { if (racacit_load_stats_on()) fprintf(stderr, "[load-stats] %8.0f ms: main menu (CreateOptions in 10 frames)%c", racacit_since_start_ms(), 10); }
#endif
}

/* ---------------------------------------------------------------------------
 * Every cutscene skippable (RACACIT_ALL_CUTSCENES_SKIPPABLE, default on)
 *
 * The level scripts queue movies, in-engine cinematics and scripted scenes
 * through queue_movie / queue_cinematic / queue_scene with an options table;
 * `abort = true` there is what lets the player skip it (great_clock_a's
 * main.lua: queue_movie("GC1_INTRO_FMV", { abort = true })). The parsed
 * options reach the three queue functions (func_0004E7B8 movie, 0004E598
 * cinematic, 0004E6F0 scene) as r5, with the abort flag at +0x61 -- the
 * option defaults to false, which is why some cutscenes could never be
 * skipped. patch-lift calls this at each queue function's entry.
 * -----------------------------------------------------------------------*/
extern "C" void vm_write8(uint64_t a, uint8_t v);
extern "C" void racacit_force_abort(uint32_t opts, int kind)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_ALL_CUTSCENES_SKIPPABLE"); on = (e && *e == '0') ? 0 : 1; }
    if (!on || !opts) return;
    if (!vm_read8(opts + 0x61)) {
        static int n;
        if (n++ < 32)
            fprintf(stderr, "[cutscene] %s queued without abort -- made skippable\n",
                    kind == 0 ? "movie" : kind == 1 ? "cinematic" : "scene");
        vm_write8(opts + 0x61, 1);
    }
}

/* ---------------------------------------------------------------------------
 * End-of-frame blit: the RSX must take the return JUMP before the scratch
 * packet is reused
 *
 * func_005F3E50 ends every level frame like this (addresses from a trace):
 *   - a cellGcmSetTransferImage packet is built in scratch memory
 *     (0x2003C780, 0x68 bytes) with a return JUMP after it (0x2003C7E8);
 *   - the word at the RSX's parked position in one main command buffer is
 *     patched to JUMP into the packet, put = the packet's end;
 *   - it waits for the RSX to go idle (func_0066117C);
 *   - put = the other main buffer + 0x24, which is where the return JUMP
 *     leads, so the RSX takes it and is idle again;
 *   - it returns WITHOUT waiting, and the scratch is handed to the next user
 *     (func_0054CBC4 builds SPU job descriptors at the same address).
 * A real RSX takes that JUMP microseconds after the put write. Our walker ran
 * milliseconds later, read the next tenant's data where the JUMP had been (a
 * pointer 0x20044980 -- which decodes as JUMP 0x44980, a pointer table) and
 * walked off into vertex data: "FIFO JUMP to unmapped IO ... 0x3F800000", the
 * resync, the game's "GPU sit and spin" watchdog, and a level that never
 * appeared while its audio played.
 *
 * patch-lift calls this after each of the two put writes: wait = 0 wakes
 * the walker (the title waits for idle itself), wait = 1 blocks until the
 * walker has caught up, which is what the hardware guarantees here.
 * -----------------------------------------------------------------------*/
extern "C" void cellGcm_fifo_wake(void);
extern "C" int  cellGcm_fifo_sync(uint32_t timeout_us);
extern "C" void ps3_tl(char ev, uint32_t a, uint32_t b);
extern "C" void racacit_gcm_put_moved(int wait)
{
    ps3_tl('K', (uint32_t)wait, 0);
    if (wait) cellGcm_fifo_sync(50000);
    else      cellGcm_fifo_wake();
}

/* -------------------------------------------------------------------------
 * Test hook: RACACIT_START_LEVEL=<id> (dev testing only, unset by default).
 * func_0029A4F4(level, ...) is the title's level change: it stores the id in
 * the current-level global (0xEF7C90, via func_0032A1B0) and starts the load.
 * The first change to a real level (id 1..0x15) after boot is redirected to
 * the given id, so LOAD on any save goes straight to that level -- e.g. 2 =
 * zolar_forest, the first Ratchet level. Ids come from the name table at
 * 0xDE1820 (1 great_clock_a, 2 zolar_forest, 3 space_sector_1, ...).
 * patch-lift calls this at the function's entry.
 * -----------------------------------------------------------------------*/
/* "Clank levels: Skip" in the Settings menu (RACACIT_SKIP_CLANK=1): a load into
 * one of Clank's Great Clock levels goes to the level that Great Clock level
 * itself exits to (its set_level in the level's main.lua): A -> zolar_forest,
 * B -> space_sector_2, C -> space_sector_3, D -> space_sector_4.
 * Checked in the level scripts (2026-10-18, all 21 levels' Lua): no level
 * outside the Great Clock reads a GC?_LEVEL_COMPLETE flag or a Great Clock
 * mission, so a skipped A-D cannot stall the story; it only leaves that
 * level's own flags unset and skips its space recap text (set_story_tag).
 * great_clock_e (20) is NEVER skipped: it is the final boss, the ending
 * movie, the credits and the beat-the-game trophy (end.lua). Skipping it used
 * to send the player to the Insomniac Museum with no ending. */
/* ---------------------------------------------------------------------------
 * Field of view and camera distance (Settings > General > Camera; settings.txt
 * RACACIT_FOV, RACACIT_CAM_DIST, percent of the game's own, 100 = as shipped).
 *
 * Both act on the follow camera, the one behind Ratchet in play, so cutscenes
 * and the game's other cameras keep their own. Its field of view (+0x90, in
 * degrees: 75.9 on Zolar) eases toward a
 * target (+0x1D4) every frame (func_0003E874): racacit_follow_fov scales the
 * target there (patch-lift #18), so a change glides in like the game's own
 * zooms, and the camera manager carries the angle on into the struct at
 * 0x00F511A0 (+0x90) that the picture is drawn from. The scripts'
 * get_follow_cam_fov (func_0022CDC0) gets the angle back unscaled.
 * (Not the view setups that copy 0x00F511A0's +0x90 into a view's +0x110:
 * func_00201A34, func_003309B0, func_004AB328, func_004E5498 run once or
 * never in play; scaling them changed nothing on screen, v109 tests.)
 *
 * The follow camera eases its distance (+0x1CC)
 * toward a target (+0x1D0) every frame (func_00042558, also func_0003E9F0):
 * racacit_follow_dist scales the target there, so a change glides in, and
 * the camera's own collision still pulls it in at walls. The level scripts'
 * get_follow_cam_dist (func_0022D058) reads +0x1CC: it gets the distance back
 * unscaled, since the scripts blend from it to their own distances, which
 * are then scaled.
 * -----------------------------------------------------------------------*/
static void racacit_camera_opts(int* fov, int* dist)
{
    rsx_host_options o; rsx_host_ui_options(&o);
    *fov  = o.fov >= 75 && o.fov <= 150 ? o.fov : 100;
    *dist = o.cam_dist >= 50 && o.cam_dist <= 200 ? o.cam_dist : 100;
}
extern "C" double racacit_follow_fov(double a)
{
    int f, k; racacit_camera_opts(&f, &k);
    static int s_pct = 100; static double s_a = -1.0; static int s_n;
    if ((f != s_pct || (f != 100 && (a < s_a - 0.01 || a > s_a + 0.01))) && s_n < 64) {
        s_n++; s_pct = f; s_a = a;
        fprintf(stderr, "[camera] follow camera field of view %.2f degrees x %d%%%c", a, f, 10);
    }
    if (f == 100 || !(a > 0.0) || a >= 160.0) return a;
    const double v = a * (f / 100.0);
    return v > 160.0 ? 160.0 : v;
}
extern "C" double racacit_follow_fov_unscale(double a)
{
    int f, k; racacit_camera_opts(&f, &k);
    return f == 100 || !(a > 0.0) ? a : a * (100.0 / f);
}
extern "C" double racacit_follow_dist(double d)
{
    int f, k; racacit_camera_opts(&f, &k);
    static int s_pct = 100; static double s_d = -1.0; static int s_n;
    if ((k != s_pct || (k != 100 && (d < s_d - 0.5 || d > s_d + 0.5))) && s_n < 64) {
        s_n++; s_pct = k; s_d = d;
        fprintf(stderr, "[camera] follow camera distance %.2f x %d%%%c", d, k, 10);
    }
    return k == 100 ? d : d * (k / 100.0);
}
extern "C" double racacit_follow_dist_unscale(double d)
{
    int f, k; racacit_camera_opts(&f, &k);
    return k == 100 ? d : d * (100.0 / k);
}

/* The game's owner bonuses (patch-lift #19; RACACIT_BONUSES=0 leaves the
 * game's own answers). On a PS3 the "NP DRM" thread (func_0029AFCC) looks for
 * the pre-order licences (/dev_hdd0/game/<ACiT id>/USRDIR/preorder_*.edat) and
 * for the other two games installed (/dev_hdd0/game/<id>/PARAM.SFO) and keeps
 * the answers as bytes at 0x00E20D98; func_0029B1D8 then grants each once per
 * save (player record 0x00E248E0, "granted" bytes +0xE0BC..+0xE0C1):
 *   +0 Discovery pack: the Insomniac Museum on the map -- NOT set: the museum
 *      stays behind the 40 Zoni and the Vorselon fight (owner, 2026-11-05).
 *   +1 Power pack: more health (player +0x584 += [[pool-0x7FBC]+4]), the
 *      CryoMine Glove, and the starting outfit's variant (+0xE0C9; part mask
 *      func_001709B4, base armor only). Its own toggle, RACACIT_POWER_PACK
 *      (launcher Settings > Game, default on). Off: not granted; a save that
 *      already has it loses the health and the outfit as it loads, and gets
 *      them back when it is turned on again (the outfit byte is set only
 *      with the grant, so it says whether the health is in). The glove stays:
 *      nothing here takes a weapon away, and the vendor sells it anyway.
 *   +2 Bolt pack: 5,000 bolts, the Bolt Magnetizer and the Box Basher.
 *   +3 Space pack: the Aphelion's hot rod skin and 5,000 bolts.
 *   +4 Tools of Destruction (BCUS98127 ...): a discount on five weapons at the
 *      vendor (func_0029E584: weapons 2, 3, 4, 6, 12; the menu's weaponDiscount).
 *      Its own toggle, RACACIT_TOD_DISCOUNT (launcher Settings > Game, default
 *      on). The discount reads the save's "granted" byte (+0xE0C0), not +4,
 *      so racacit_bonus_grant sets or clears that byte in each save as it
 *      loads: turning it off takes the discount back from a save too.
 *   +5 Quest for Booty (NPUA80145, BCUS98187, NPEA00088, ...): the Captain
 *      Ratchet skin (skin 7; unlock word +0x5D0 + 4*7 = 2, and the Skins menu
 *      says "Congratulations Mutineer! ... a fine captain's hat!" once).
 * No drive here holds those, so RACiT answers yes for +1..+5. The models, art
 * and text are all on the disc. */
static int racacit_bonuses_on(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_BONUSES"); on = !(e && *e == '0'); }
    return on;
}
static int racacit_tod_discount_on(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_TOD_DISCOUNT"); on = !(e && *e == '0'); }
    return on;
}
static int racacit_power_pack_on(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_POWER_PACK"); on = !(e && *e == '0'); }
    return on;
}
extern "C" void racacit_bonus_owned(uint32_t flags)
{
    if (!flags || flags >= 0x40000000u) return;
    const int bonuses = racacit_bonuses_on(), tod = racacit_tod_discount_on(), power = racacit_power_pack_on();
    if (bonuses) for (int k = 2; k <= 5; k++) if (k != 4) vm_base[flags + k] = 1;
    vm_base[flags + 1] = (uint8_t)(power ? 1 : 0);
    vm_base[flags + 4] = (uint8_t)(tod ? 1 : 0);
    static int said;
    if (!said) { said = 1; fprintf(stderr, "[racacit] owner bonuses %s (Bolt and Space packs, Quest for Booty, Bancho Ratchet; not the Discovery pack's museum; RACACIT_BONUSES); Power pack %s (RACACIT_POWER_PACK); Tools of Destruction discount %s (RACACIT_TOD_DISCOUNT)%c",
                                   bonuses ? "on" : "off", power ? "on" : "off", tod ? "on" : "off", 10); }
}
/* At the end of that grant, in the save just loaded: the Tools of Destruction
 * discount's byte and the Power pack's health and outfit follow their toggles,
 * and skin 4, Bancho Ratchet (the Koro Koro contest skin, hidden until
 * unlocked; the game sets its unlock word to 1 in func_0048E1BC, a code entry),
 * is unlocked. */
extern "C" void racacit_bonus_grant(uint32_t player, uint32_t pool)
{
    if (!player || player >= 0x40000000u) return;
    vm_base[player + 0x10000 - 0x1F40] = (uint8_t)(racacit_tod_discount_on() ? 1 : 0);
    {   /* Power pack: granted (+0xE0BD) and its outfit (+0xE0C9) in = health in */
        const uint32_t g = player + 0x10000 - 0x1F43, outfit = player + 0x10000 - 0x1F37;
        const uint32_t tab = pool && pool < 0x40000000u ? vm_read32(pool - 0x7FBC) : 0;
        const uint32_t bonus = tab && tab < 0x40000000u ? vm_read32(tab + 4) : 0;
        const int on = racacit_power_pack_on();
        if (vm_base[g] && bonus && bonus < 1000u) {
            if (!on && vm_base[outfit]) {
                vm_write32(player + 0x584, vm_read32(player + 0x584) - bonus); vm_base[outfit] = 0;
                fprintf(stderr, "[racacit] Power pack off: health bonus (%u) and outfit taken back from this save%c", bonus, 10);
            } else if (on && !vm_base[outfit]) {
                vm_write32(player + 0x584, vm_read32(player + 0x584) + bonus); vm_base[outfit] = 1;
                fprintf(stderr, "[racacit] Power pack on again: health bonus (%u) and outfit back in this save%c", bonus, 10);
            }
        }
    }
    { static int n; if (n < 20) { n++;
        fprintf(stderr, "[racacit] save bonuses: ToD discount %s, Power pack %s, packs granted %d%d%d%d, QFB %d, health %u, bolts %u%c",
                racacit_tod_discount_on() ? "on" : "off", racacit_power_pack_on() ? "on" : "off",
                vm_base[player + 0x10000 - 0x1F44], vm_base[player + 0x10000 - 0x1F43], vm_base[player + 0x10000 - 0x1F42],
                vm_base[player + 0x10000 - 0x1F41], vm_base[player + 0x10000 - 0x1F3F], vm_read32(player + 0x584),
                vm_read32(player + 0x588), 10); } }
    if (racacit_bonuses_on() && !vm_read32(player + 0x5D0 + 4 * 4)) {
        vm_write32(player + 0x5D0 + 4 * 4, 1);
        static int said;
        if (!said) { said = 1; fprintf(stderr, "[racacit] Bancho Ratchet skin unlocked%c", 10); }
    }
}

/* Armor looks, picked in the game's own Extras > Skins menu (settings.txt
 * RACACIT_ARMOR_LOOK; patch-lift (rust/racit-lift) #16 and #17): Ratchet wears the
 * chosen armor's look -- 1 Holoflux, 2 Ectoflux, 3 Thermaflux, 4 Hyperflux --
 * whichever armor he has. Only his part mask (func_001709B4) asks: the damage he
 * takes is the worn armor's, set with it (hero +0x17F8), and the save, the
 * vendor and the menus keep the real level. 0 = the armor worn. A skin still
 * replaces both, as in the game. */
static int racacit_armor_look_now(void)
{
    rsx_host_options o; rsx_host_ui_options(&o);
    return o.armor_look >= 1 && o.armor_look <= 4 ? o.armor_look : 0;
}
extern "C" uint32_t racacit_armor_look(uint32_t armor)
{
    const int look = racacit_armor_look_now();
    return look ? (uint32_t)look : armor;
}

/* The Skins menu's list (func_004A3DB4) is the game's skin table: per skin a
 * name, a (unused) description, a gold bolt price, unlocked, a menu image and
 * the value its EquipSkin command sends, as six Flash arrays (skinNames ..
 * skinValues), plus skinSelected, the entry marked "equipped". After the
 * game's own entries come four more: the armors' names from the game's armor
 * table in the game's language (the inventory's text: table 0xDF07E0 + 0x320 +
 * armor * 0x14, name tag at +4), the armor pictures of the inventory's item
 * view (its itemArmorImage, func_004ADEE8: menu images 71 -- the "None" skin's
 * picture, Ratchet in Holoflux -- 79, 81 and 80; the inventory's small armor
 * icons, images 0x12F..0x132, are not pictures this list can show), free and
 * unlocked, values 101..104. EquipSkin with one of those
 * sets the look and equips "None" (racacit_equip_skin): the game's own skin
 * slot (player record +0x5F0, in the save) never holds a value the game does
 * not know, and a save played without RACiT is the game's as ever. Equipping
 * a real skin or None clears the look. The look is RACiT's setting, the same
 * for every save. */
extern "C" void vm_write64(uint64_t a, uint64_t v);
static uint32_t s_skin_rows;   /* the game's own entries in the list being built */
void func_00937A90(ppu_context* ctx);   /* text tag -> entry (+8: the text), 0 if none */
void func_0095D30C(ppu_context* ctx);   /* movie, name, first index, values, count, 1: a Flash array's entries */
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
static void racacit_guest_drain(ppu_context* ctx)
{
    while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf(ctx); }
}

/* At loc_004A4DB4, after the list's loop: r23 = the game's entries, r30 = the
 * menu's pool, sp+0x80 = skinSelected (undefined or a number), set just after. */
extern "C" void racacit_skin_armor_selected(ppu_context* ctx)
{
    s_skin_rows = (uint32_t)ctx->gpr[23];
    const int look = racacit_armor_look_now();
    if (!look) return;
    const uint32_t G = vm_read32((uint32_t)ctx->gpr[30] - 0x7FD8u);   /* the player record */
    if (!G || vm_read32(G + 0x5F0u) != 0) return;   /* a skin is worn: it shows, and the list marks it */
    const double sel = (double)(s_skin_rows + (uint32_t)look - 1u);
    uint64_t bits; memcpy(&bits, &sel, 8);
    const uint32_t sp = (uint32_t)ctx->gpr[1];
    vm_write32(sp + 0x80u, 3u);   /* a number */
    vm_write64(sp + 0x88u, bits);
}

/* After the list's last array: r27 = the movie, r30 = the menu's pool. The
 * entries sit below the guest stack pointer during the calls, and every
 * register is put back after them. */
extern "C" void racacit_skin_armor_rows(ppu_context* ctx)
{
    const uint32_t pool = (uint32_t)ctx->gpr[30], movie = (uint32_t)ctx->gpr[27], first = s_skin_rows;
    if (!movie || first > 64u) return;
    uint64_t gpr[32], lr = ctx->lr, ctr = ctx->ctr; double fpr[32]; u128 vr[32];
    const uint32_t cr = ctx->cr, xer = ctx->xer, fpscr = ctx->fpscr, vscr = ctx->vscr;
    memcpy(gpr, ctx->gpr, sizeof gpr); memcpy(fpr, ctx->fpr, sizeof fpr); memcpy(vr, ctx->vr, sizeof vr);
    const uint32_t sp = (uint32_t)ctx->gpr[1], nsp = (sp - 0x400u) & ~15u, data = nsp + 0x100u;
    vm_write32(nsp, 0); vm_write32(nsp + 4u, sp);   /* back chain */

    const uint32_t table = vm_read32(pool - 0x7F18u);   /* 0xDF07E0 */
    uint32_t name[4];
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t tag = table ? vm_read32(table + 0x320u + (i + 1u) * 0x14u + 4u) : 0u;
        if (!tag) tag = 0xBAu + i;   /* "Holoflux Armor" .. "Hyperflux Armor" */
        ctx->gpr[1] = nsp; ctx->gpr[3] = tag; ctx->gpr[4] = 0; ctx->lr = 0x004A4EE8u;
        func_00937A90(ctx); racacit_guest_drain(ctx);
        const uint32_t t = (uint32_t)ctx->gpr[3];
        name[i] = t ? vm_read32(t + 8u) : vm_read32(pool - 0x7F14u);
    }
    /* skinNames, skinDescs, skinGB, skinUnlocked, skinImages, skinValues */
    static const uint32_t var[6] = { 0x7E60u, 0x7E5Cu, 0x7E58u, 0x7E54u, 0x7E50u, 0x7E4Cu };
    for (uint32_t a = 0; a < 6; a++) {
        const uint32_t arr = data + a * 0x40u;
        for (uint32_t i = 0; i < 4; i++) {
            const uint32_t v = arr + i * 16u;   /* GFx value: +0 type, +8 the value */
            for (uint32_t k = 0; k < 16u; k += 4u) vm_write32(v + k, 0);
            if (a <= 1) { vm_write32(v, 4u); vm_write32(v + 8u, name[i]); continue; }   /* a string */
            if (a == 3) { vm_write32(v, 2u); vm_write8(v + 8u, 1); continue; }         /* true */
            static const uint32_t picture[4] = { 71u, 79u, 81u, 80u };   /* Holoflux .. Hyperflux */
            const double num = a == 4 ? (double)picture[i] : a == 5 ? (double)(101u + i) : 0.0;
            uint64_t bits; memcpy(&bits, &num, 8);
            vm_write32(v, 3u); vm_write64(v + 8u, bits);   /* a number */
        }
        ctx->gpr[1] = nsp; ctx->gpr[3] = movie; ctx->gpr[4] = vm_read32(pool - var[a]); ctx->gpr[5] = first;
        ctx->gpr[6] = arr; ctx->gpr[7] = 4; ctx->gpr[8] = 1; ctx->lr = 0x004A4EE8u;
        func_0095D30C(ctx); racacit_guest_drain(ctx);
    }

    memcpy(ctx->gpr, gpr, sizeof gpr); memcpy(ctx->fpr, fpr, sizeof fpr); memcpy(ctx->vr, vr, sizeof vr);
    ctx->cr = cr; ctx->lr = lr; ctx->ctr = ctr; ctx->xer = xer; ctx->fpscr = fpscr; ctx->vscr = vscr;
}

/* EquipSkin's value (func_004A27F8): the game then equips it if it is unlocked. */
extern "C" uint32_t racacit_equip_skin(uint32_t skin)
{
    if (skin >= 101u && skin <= 104u) {
        rsx_host_ui_set_armor_look((int)(skin - 100u));
        fprintf(stderr, "[racacit] Skins menu: armor look %u%c", skin - 100u, 10);
        return 0;   /* "None", always unlocked: with no skin the look shows */
    }
    if (skin < 8u && racacit_armor_look_now()) {
        rsx_host_ui_set_armor_look(0);
        fprintf(stderr, "[racacit] Skins menu: skin %u, armor look off%c", skin, 10);
    }
    return skin;
}

/* The level change itself (func_0029A4F4, right after this hook) turns a trip to
 * space sector 2, 3 or 4 (6, 10, 15) into Great Clock B, C or D (5, 9, 14) while
 * that Clank level's record lacks bit 0x2, the bit finishing it sets (USA code at
 * 332984 marks the level being left; 21FF48 marks all five at once). A skip never
 * plays the level, so the bit stayed clear and the game sent the player straight
 * back in: only Great Clock A could be skipped. Player log 2026-11-13: "Clank level
 * 5 skipped -> 6", then great_clock_b loaded anyway ("can't get past the Vela
 * Sector"). So the skip marks the level done before the level change reads it.
 * The level records are in the player record at 0x00E248E0 (kChPlayer below; the
 * level change reaches it through r30-0x7FD8): one per level id, 0x6C8 bytes
 * apart, flags at +0xCB8. The European disc has the same layout and retarget.py
 * moves the address. The mark goes into the save, as finishing the level would. */
static void clank_level_mark_done(uint32_t clank_level, uint32_t next)
{
    const uint32_t ea = 0x00E248E0u + 0xCB8u + clank_level * 0x6C8u;
    const uint32_t f = vm_read32(ea);
    if (f & 2u) return;
    vm_write32(ea, f | 2u);
    fprintf(stderr, "[racacit] Clank level %u marked done, so level %u loads (Settings: Clank levels = Skip)\n", clank_level, next);
}

static uint32_t skip_clank_level(uint32_t level)
{
    rsx_host_options o; rsx_host_ui_options(&o);
    if (!o.skip_clank) return level;
    /* great_clock_a..d and the level each one exits to. */
    static const uint32_t from[] = { 1, 5, 9, 14 }, to[] = { 2, 6, 10, 15 };
    for (int i = 0; i < 4; i++) {
        if (level == from[i]) {
            fprintf(stderr, "[racacit] Clank level %u skipped -> %u (Settings: Clank levels = Skip)\n", level, to[i]);
            if (i) clank_level_mark_done(from[i], to[i]);      /* A has no such turn-back */
            return to[i];
        }
        if (i && level == to[i]) clank_level_mark_done(from[i], to[i]);   /* the trip there */
    }
    return level;
}

/* Counts level loads (game/button_prompts.cpp rescans after each). */
extern "C" { volatile unsigned g_racacit_level_changes = 0; }
extern "C" uint32_t racacit_level_change(uint32_t level)
{
    g_racacit_level_changes = g_racacit_level_changes + 1;
#ifdef __APPLE__
    { if (racacit_load_stats_on()) fprintf(stderr, "[load-stats] %8.0f ms: level change to %u%c", racacit_since_start_ms(), level, 10); }
#endif
    ds_player_stop_lines(1);   /* the game's voices end with the level: a line on the controller did not */
    static int done = 0;
    static long want = -1;
    if (want < 0) {
        const char* e = getenv("RACACIT_START_LEVEL");
        want = e ? strtol(e, nullptr, 0) : 0;
    }
    if (!done && want > 0 && level >= 1 && level <= 0x15) {
        done = 1;
        fprintf(stderr, "[racacit] level change %u -> %ld (RACACIT_START_LEVEL)\n", level, want);
        return (uint32_t)want;
    }
    return skip_clank_level(level);
}

/* ---------------------------------------------------------------------------
 * Collision command record: a late "done" write-back must not land on the
 * next command (the Great Clock D freeze, v91 and v93;
 * "RE-DIAGNOSIS").
 *
 * The PPU writes a 160-byte collision command record (0x00F3CE00 in the
 * owner's logs) and the broad-phase job (B9B580) posts work items for it. The
 * narrow-phase job CollNarrow (B8A980) runs on several SPU lanes at once: each
 * claims an item, fetches the record, and ends the item by writing the
 * record's +0x10 quad back from that fetched copy with bit 15 ("done") set in
 * the type halfword at +0x18 (its F5E8; the broad phase does the same at
 * 0x1790 when it posted nothing). On a PS3 that write lands long before the
 * PPU writes the next command. Here a lane thread the OS deschedules for a few
 * ms can write it AFTER: the new command then reads "old type 4, done"
 * (0x8004), the lane that claims its item indexes the finish-callback table at
 * LS 0x14F2C with 0x8004, branches into data and dies, and the main thread
 * waits on the record forever.
 *
 * The record's line is marked in the coherence bitmap, so every PPU store into
 * it takes the lock-line lock and reaches spu_coh_notify_write; a store into
 * the +0x10 quad bumps the record's generation. A lane's fetch of the record
 * (copied under the same lock) remembers the generation, and its write-back is
 * dropped if the PPU has written the quad since -- the state a PS3 ends in
 * (its write lands first and the PPU's overwrites it). Logged as "[collrec]
 * stale done-mark dropped"; RACACIT_COLLREC_KEEP=1 logs it but lets the write
 * through (the old behaviour). A narrow-phase fetch of a record already marked
 * done is logged as well, with which phase marked it and in which command.
 *
 * Backstop for the records that are not protected (2026-12-07, a player's
 * two freezes on an i9-13900F, Space Sectors 1 and 3): the narrow phase
 * fetched ring record 0x206D4F60 / 0x206D7760 with type 0x8000 (done bit
 * set; nobody watched it, so the guard above could not drop the late write),
 * and the lane never came back -- it was found looping in CollNarrow 0xED28
 * while every other lane idled and the main thread waited. CollNarrow at
 * 0xFA98 reads the type from its copy (LS 0x14F78) and calls the pre-handler
 * at LS[0x10BD0 + 4*type] without masking bit 15: 0x8000 reads LS 0x30BD0,
 * which is data. When that word is 0 nothing is called, and the later table
 * lookups wrap back to the plain type, so the bit does no harm (Krell Canyon,
 * 2026-12-07: 16 injected fetches, word 0 every time, no stall); when the data
 * there is non-zero the lane calls into it. So the lane's COPY goes in with
 * bit 15 cleared -- the same path as a zero word, without the call -- and the
 * record is protected from then on. Logged as "... cleared in the lane's
 * copy", with the word it would have called. RACACIT_COLLREC_CLEAR=0 turns
 * this off (the old behaviour); RACACIT_COLLREC_INJECT=<n> sets the bit in
 * the copy of every n-th narrow-phase fetch (a test of this path).
 * ------------------------------------------------------------------------- */
extern "C" void spu_lockline_lock(void);
extern "C" void spu_lockline_unlock(void);
extern "C" void spu_coh_reserve(void* ctx, uint32_t ea);
extern "C" void (*g_coh_write_hook)(uint32_t ea);
extern "C" int  (*g_spu_get_copy_hook)(void*, const uint8_t*, uint32_t, uint32_t, uint32_t, uint8_t*, const uint8_t*);
extern "C" int  (*g_spu_put_skip_hook)(void*, const uint8_t*, uint32_t, uint32_t, uint32_t);
static const uint32_t kCollGuid[2] = { 0x43593402u, 0x4248D602u };   /* job GUID at LS 0x100: narrow, broad */
static const uint32_t kCollCopy[2] = { 0x14F60u, 0xCA00u };          /* where each keeps its copy of the record */
static const char* const kCollWho[2] = { "narrow-phase", "broad-phase" };
extern "C" int  spu_coh_is_reserved(uint32_t addr);
extern "C" void spu_coh_unreserve_line(uint32_t ea);
struct CollRec  { uint32_t ea, gen, done_gen, inc; int done_by, owned, marked; unsigned long long last_prod; };
struct CollSnap { const void* spu; uint32_t ea, gen, inc; };
struct CollLog  { int kind, k, done_by; uint32_t ea, type, gen_was, gen_now, done_gen, injected, slot, word; };
/* Besides a few fixed records (0x00F3CE00, the one in both owner freezes, is
 * rewritten every frame) the game cycles through rings of them (0x205DF780,
 * +0xA0, ...): ~4100 distinct ones in Great Clock D, each reused about every
 * 2 s -- far longer than any lane is held up, so they cannot race. Only a
 * record the broad phase fetches again within 500 ms (a new command) gets its
 * line marked and its write-backs checked. v94 marked every one: ~3,000 lines,
 * and 160-180k PPU stores a second into records took the locked path ([mem],
 * 2026-10-30). The rest stay in the table for that timing only. Kept at most
 * half full; when new pools fill it, it starts over and the lines it marked
 * go back to the lock-free path. `inc` tells a lane's copy from before a
 * restart from the record's new entry: that one write goes unchecked. */
enum { kCollSlots = 16384, kCollMax = kCollSlots / 2 };
static CollRec s_crec[kCollSlots];      /* this block's state: written under the lock-line lock; ea 0 = free */
static int s_crec_n;
static uint32_t s_crec_inc;
static long s_crec_resets, s_crec_drops, s_crec_fetched_done;
/* The fetch a context's write-back is checked against: kept per SPU context, not per thread
 * (v113-android.34). A collision job run as a fiber (spu_drain.c, Android) can fetch the record on
 * its lane and write "done" back from the main thread, or the other way round; that thread's
 * snapshot of the same context from an earlier command then read the write-back as stale and
 * dropped the done mark, and the main thread waited on the record for good (the .29-.31 freezes in
 * Space Sector 1: record +0x18 without bit 15, the narrow phase polling an empty queue). Read and
 * written under the lock-line lock only: both hooks hold it there. */
struct CollCtxSnap { const void* spu; CollSnap s[2]; };
enum { kCollCtxSlots = 64 };
static CollCtxSnap s_csnap[kCollCtxSlots];
static CollSnap* collrec_snap(const void* spu, int k, bool add)
{
    int fre = -1;
    for (int i = 0; i < kCollCtxSlots; i++) {
        if (s_csnap[i].spu == spu) return &s_csnap[i].s[k];
        if (!s_csnap[i].spu && fre < 0) fre = i;
    }
    if (!add) return nullptr;
    if (fre < 0) fre = (int)(((uintptr_t)spu >> 6) & (kCollCtxSlots - 1));   /* full (never seen: a few dozen contexts): reuse one */
    s_csnap[fre] = CollCtxSnap{ spu, { CollSnap{ nullptr, 0u, 0u, 0u }, CollSnap{ nullptr, 0u, 0u, 0u } } };
    return &s_csnap[fre].s[k];
}
static thread_local CollLog t_clog;     /* filled under the lock, printed after it */
static int collrec_keep(void) { static int v = -1; if (v < 0) { const char* e = getenv("RACACIT_COLLREC_KEEP"); v = (e && *e == '1') ? 1 : 0; } return v; }
static int collrec_clear(void) { static int v = -1; if (v < 0) { const char* e = getenv("RACACIT_COLLREC_CLEAR"); v = (e && *e == '0') ? 0 : 1; } return v; }
static long collrec_inject_at(void) { static long v = -2; if (v == -2) { const char* e = getenv("RACACIT_COLLREC_INJECT"); v = (e && *e) ? atol(e) : -1; } return v; }
static long s_crec_narrow_gets;         /* narrow-phase fetches, for RACACIT_COLLREC_INJECT */
static inline uint32_t collrec_be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static int collrec_find(uint32_t ea, bool add)
{
    if (!ea) return -1;
    for (uint32_t h = ((ea >> 4) * 0x9E3779B1u) >> 18, p = 0; p < kCollSlots; p++) {
        const int i = (int)((h + p) & (kCollSlots - 1));
        if (s_crec[i].ea == ea) return i;
        if (s_crec[i].ea) continue;
        if (!add) return -1;
        s_crec[i] = CollRec{ ea, 0u, 0u, ++s_crec_inc, -1, 0, 0, 0ull };
        s_crec_n++;
        return i;
    }
    return -1;
}
/* From here on the PPU's stores into the record come through the lock. */
static void collrec_mark(CollRec& r)
{
    r.owned = !spu_coh_is_reserved(r.ea + 0x10u);
    spu_coh_reserve(nullptr, r.ea + 0x10u);
    r.marked = 1;
}
static void collrec_reset(void)
{
    for (int i = 0; i < kCollSlots; i++)
        if (s_crec[i].ea && s_crec[i].marked && s_crec[i].owned) spu_coh_unreserve_line(s_crec[i].ea + 0x10u);
    memset(s_crec, 0, sizeof s_crec);
    s_crec_n = 0;
    s_crec_resets++;
}

static void racacit_collrec_print(void)
{
    const CollLog l = t_clog;
    t_clog.kind = 0;
    if (l.kind == 1) {
        if (s_crec_drops <= 16 || (s_crec_drops & 63) == 0)
            fprintf(stderr, "[collrec] stale done-mark %s (#%ld): a %s lane wrote back record 0x%08X (type 0x%04X) "
                            "after the PPU had written the next command (gen %u -> %u)\n",
                    collrec_keep() ? "KEPT (RACACIT_COLLREC_KEEP)" : "dropped", s_crec_drops, kCollWho[l.k],
                    l.ea, l.type, l.gen_was, l.gen_now);
    } else if (l.kind == 3) {
        fprintf(stderr, "[collrec] protecting collision record 0x%08X (a new command %u us after the last)\n",
                l.ea, l.gen_now);
    } else if (l.kind == 4) {
        fprintf(stderr, "[collrec] record table full (%d records): restarted (#%ld) at record 0x%08X\n",
                (int)kCollMax, s_crec_resets, l.ea);
    } else if (l.kind == 2) {
        if (s_crec_fetched_done <= 16 || (s_crec_fetched_done & 255) == 0)
            fprintf(stderr, "[collrec] narrow-phase lane fetched record 0x%08X already marked done (type 0x%04X, #%ld); "
                            "last done-mark: %s, %s; pre-handler LS[0x%05X] = 0x%08X%s%s\n", l.ea, l.type, s_crec_fetched_done,
                    l.done_by >= 0 ? kCollWho[l.done_by] : "none seen",
                    l.done_by < 0 ? "-" : l.done_gen == l.gen_now ? "this command" : "an EARLIER command",
                    l.slot, l.word, l.injected ? " (INJECTED test)" : "",
                    collrec_clear() ? "; cleared in the lane's copy" : "; NOT cleared (RACACIT_COLLREC_CLEAR=0)");
    }
}

/* Every DMA GET. A protected record's fetch is copied here, under the lock. */
extern "C" unsigned long long ps3_qpc_us(void);
static int racacit_collrec_get(void* spu, const uint8_t* ls, uint32_t lsa, uint32_t ea, uint32_t size,
                               uint8_t* dst, const uint8_t* src)
{
    if (size != 0xA0u) return 0;
    if (t_clog.kind) racacit_collrec_print();
    const int k = lsa == kCollCopy[0] ? 0 : lsa == kCollCopy[1] ? 1 : -1;
    if (k < 0 || collrec_be32(ls + 0x100) != kCollGuid[k]) return 0;
    spu_lockline_lock();
    int i = collrec_find(ea, false);
    if (i < 0) {
        if (s_crec_n >= kCollMax) { collrec_reset(); t_clog = CollLog{ 4, k, -1, ea, 0u, 0u, 0u, 0u, 0u, 0u, 0u }; }
        i = collrec_find(ea, true);
        if (i < 0) { spu_lockline_unlock(); return 0; }
    }
    CollRec& r = s_crec[i];
    if (k == 1) {                                   /* the broad phase: once per command */
        const unsigned long long now = ps3_qpc_us();
        if (!r.marked && r.last_prod && now - r.last_prod < 500000ull) {
            collrec_mark(r);
            static int s_told;
            if (s_told++ < 8) t_clog = CollLog{ 3, k, -1, ea, 0u, 0u, (uint32_t)(now - r.last_prod), 0u, 0u, 0u, 0u };
        }
        r.last_prod = now;
    }
    const bool inject = k == 0 && collrec_inject_at() > 0 && ++s_crec_narrow_gets % collrec_inject_at() == 0;
    const bool done = k == 0 && ((src[0x18] & 0x80u) || inject);
    if (done && collrec_clear() && !r.marked) collrec_mark(r);   /* it raced once: check its write-backs from now on */
    if (!r.marked && !done) {                       /* reused too rarely to race: the plain copy */
        if (CollSnap* cs = collrec_snap(spu, k, false)) cs->spu = nullptr;
        spu_lockline_unlock();
        return 0;
    }
    memcpy(dst, src, size);
    if (r.marked) *collrec_snap(spu, k, true) = CollSnap{ spu, ea, r.gen, r.inc };
    else if (CollSnap* cs = collrec_snap(spu, k, false)) cs->spu = nullptr;
    if (done) {                                     /* the lane would call LS[0x10BD0 + 4*type]: see above */
        if (inject) dst[0x18] |= 0x80u;
        s_crec_fetched_done++;
        const uint32_t type = (uint32_t)dst[0x18] << 8 | dst[0x19];
        const uint32_t slot = (0x10BD0u + 4u * type) & 0x3FFFCu;   /* the pre-handler word it would call (0 = none) */
        t_clog = CollLog{ 2, k, r.done_by, ea, type, 0u, r.gen, r.done_gen, inject ? 1u : 0u, slot, collrec_be32(ls + slot) };
        if (collrec_clear()) dst[0x18] &= 0x7Fu;
    }
    spu_lockline_unlock();
    if (t_clog.kind) racacit_collrec_print();
    return 1;
}

/* A DMA PUT into a reserved line, lock-line lock held: 1 drops the copy. */
static int racacit_collrec_put(void* spu, const uint8_t* ls, uint32_t lsa, uint32_t ea, uint32_t size)
{
    if (size != 16u) return 0;
    const int k = lsa == kCollCopy[0] + 0x10u ? 0 : lsa == kCollCopy[1] + 0x10u ? 1 : -1;
    if (k < 0) return 0;
    const CollSnap* sp = collrec_snap(spu, k, false);
    if (!sp) return 0;
    const CollSnap s = *sp;
    if (s.spu != spu || ea != s.ea + 0x10u || collrec_be32(ls + 0x100) != kCollGuid[k]) return 0;
    const int i = collrec_find(s.ea, false);
    if (i < 0 || s_crec[i].inc != s.inc) return 0;     /* table restarted since this copy: unchecked, as before */
    CollRec& r = s_crec[i];
    const uint8_t* q = ls + lsa;
    if (r.gen == s.gen || collrec_keep()) {
        if (q[8] & 0x80u) { r.done_gen = s.gen; r.done_by = k; }
        if (r.gen == s.gen) return 0;
    }
    s_crec_drops++;
    t_clog = CollLog{ 1, k, -1, s.ea, (uint32_t)q[8] << 8 | q[9], s.gen, r.gen, 0u, 0u, 0u, 0u };
    return collrec_keep() ? 0 : 1;
}

/* A PPU (or SPU atomic) write into a reserved line, lock-line lock held. The
 * +0x10 quad is 16-aligned, so a store into it names its record by address
 * (the PPU writes it in halfwords and words, none straddling the quad). */
static void racacit_collrec_write(uint32_t ea)
{
    if (!s_crec_n) return;
    const int i = collrec_find((ea & ~15u) - 0x10u, false);
    if (i >= 0) s_crec[i].gen++;
}

/* main.cpp's stall report: the counts, since a thread's own log line waits for its next fetch. */
extern "C" void racacit_collrec_stats(void)
{
    fprintf(stderr, "[collrec] %d records tracked, %ld done-marks dropped as stale, %ld fetches of a record already done, %ld restarts\n",
            s_crec_n, s_crec_drops, s_crec_fetched_done, s_crec_resets);
}

__attribute__((constructor)) static void racacit_collrec_install(void)
{
    g_coh_write_hook    = racacit_collrec_write;
    g_spu_get_copy_hook = racacit_collrec_get;
    g_spu_put_skip_hook = racacit_collrec_put;
}

/* ---------------------------------------------------------------------------
 * Frame-wait hooks (patch-lift (rust/racit-lift) step 10): the entry and the exit
 * of the game's SPU waits -- job_wait func_00696614 and batch_wait
 * func_00660924. render_build_views (func_004DFDF0) makes ~9 submit/wait
 * round trips per view per frame. With SPU_KICK_ON_WAIT=1 the entry also
 * wakes the parked SPU lanes (racacit_spu_kick; measured: no effect, so off by
 * default). RACACIT_WAIT_STATS=1 times every wait by its
 * caller (ctx->lr: tie_wait, particle_wait, ...; names in out/names.json)
 * and prints the top ones every 5 s as ms per second of play.
 * ------------------------------------------------------------------------- */
#include <chrono>
#include <time.h>
#include <mutex>
extern "C" void racacit_spu_kick(void);
/* RACACIT_WAIT_STATS: "[frame-waits]" every 5 s, the main thread's SPU job waits by caller. Off
 * unless asked for (RACACIT_WAIT_STATS=1, or RACACIT_PROFILE=1 on Android: racacit_diag.h): two
 * clock reads and a locked table update at the end of every wait, on the main thread's critical
 * path, thousands of times a second. */
#include "../tools/ps3recomp/runtime/platform/racacit_diag.h"
static int rac_wait_stats(void)
{
    static int v = -1;
    if (v < 0) {
#if defined(__ANDROID__)
        v = racacit_diag_switch("RACACIT_WAIT_STATS");
#else
        const char* e = getenv("RACACIT_WAIT_STATS");
        v = e ? 1 : 0;
#endif
    }
    return v;
}
static unsigned long long rac_us(void)
{
    return (unsigned long long)std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
static thread_local unsigned long long t_wait_t0;
static thread_local uint32_t t_wait_lr;
static thread_local int t_wait_depth;
extern "C" volatile uint32_t g_racacit_watch_ea;
extern "C" volatile int g_racacit_watch_img;
#if defined(__ANDROID__)
/* 0.2.0.18, RACACIT_WAITJOBS=1 (diagnostic, needs the wait statistics: RACACIT_PROFILE=1): every main-thread
 * wait of the func_00555EAC kind (an object whose halfword +0x18 gets bit 15) watches that word; the SPU
 * write that sets it names the job (spu_channels.c racacit_watch_hit). Per wait site, every 10 s,
 * "[waitjobs]": waits a second, ms a second, the job that answered most, and the wait split into before
 * that job started (it was queued), the job running, and its write to the main thread's noticing; plus
 * the waits no SPU write answered (another kind of wait, or a PPU write). */
extern "C" volatile uint32_t g_racacit_watch_guid;
extern "C" volatile int g_racacit_watch_lane;
extern "C" volatile unsigned long long g_racacit_watch_clk, g_racacit_watch_jobclk;
static int s_wj_on = -1;
static unsigned long long t_wj_t0;   /* lane clock at the wait's start (main thread only) */
struct wj_site { uint32_t lr; unsigned long long n, us, nojob, late_n, late_tk, run_tk, note_tk; uint32_t guid[4]; unsigned long long gn[4]; };
static wj_site s_wj[48];
static unsigned long long s_wj_win;
static inline unsigned long long wj_clock(void) { unsigned long long v; __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(v)); return v; }
static void wj_end(uint32_t lr, unsigned long long us)
{
    const unsigned long long t1 = wj_clock();
    int k = 0;
    for (; k < 48; k++) if (s_wj[k].lr == lr || !s_wj[k].lr) break;
    if (k < 48) {
        wj_site& s = s_wj[k];
        s.lr = lr; s.n++; s.us += us;
        const unsigned long long w = g_racacit_watch_clk, j = g_racacit_watch_jobclk;
        if (g_racacit_watch_img < 0 || w < t_wj_t0 || w > t1) s.nojob++;
        else {
            if (j > t_wj_t0 && j < w) { s.late_n++; s.late_tk += j - t_wj_t0; s.run_tk += w - j; }
            else s.run_tk += w - t_wj_t0;
            s.note_tk += t1 - w;
            const uint32_t g = g_racacit_watch_guid;
            int i = 0;
            for (; i < 4; i++) if (s.guid[i] == g || !s.guid[i]) break;
            if (i < 4) { s.guid[i] = g; s.gn[i]++; }
        }
    }
    if (!s_wj_win) s_wj_win = t1;
    else if (t1 - s_wj_win >= 10ull * 19200000ull) {
        const double secs = (double)(t1 - s_wj_win) / 19200000.0;
        char m[3000]; int o = snprintf(m, sizeof m, "[waitjobs] %.0f s, per main-thread wait site (by time):", secs);
        int ord[48], no = 0;
        for (int i = 0; i < 48 && s_wj[i].lr; i++) ord[no++] = i;
        for (int i = 1; i < no; i++) for (int j = i; j > 0 && s_wj[ord[j]].us > s_wj[ord[j - 1]].us; j--) { const int t = ord[j]; ord[j] = ord[j - 1]; ord[j - 1] = t; }
        for (int q = 0; q < no && q < 10 && o < (int)sizeof m - 260; q++) {
            const wj_site& s = s_wj[ord[q]];
            const unsigned long long hit = s.n - s.nojob;
            int b = 0; for (int g = 1; g < 4; g++) if (s.gn[g] > s.gn[b]) b = g;
            o += snprintf(m + o, sizeof m - o, " %06X %.0f/s %.1f ms/s job %08X (%llu of %llu) queued %.0f%% %.0f us, running %.0f us, noticed %.1f us, no write %llu;",
                          s.lr, s.n / secs, s.us / 1000.0 / secs, s.guid[b], s.gn[b], hit,
                          hit ? 100.0 * s.late_n / hit : 0.0, s.late_n ? s.late_tk / 19.2 / s.late_n : 0.0,
                          hit ? s.run_tk / 19.2 / hit : 0.0, hit ? s.note_tk / 19.2 / hit : 0.0, s.nojob);
        }
        fprintf(stderr, "%s%c", m, 10);
        memset(s_wj, 0, sizeof s_wj); s_wj_win = t1;
    }
}
#endif
extern "C" volatile unsigned long long g_racacit_watch_t;
static thread_local uint32_t t_watch_obj;
/* The wait the main thread is in (its key), 0 = none: PS3_SAMPLE_INWAIT. */
#ifndef _WIN32
/* Defined by the Windows sampler (ppu_loader.cpp); here only this file uses it. */
extern "C" { volatile uint32_t g_racacit_main_wait_lr = 0; }
#else
extern "C" volatile uint32_t g_racacit_main_wait_lr;
#endif
extern "C" { ppu_context* volatile g_racacit_main_ctx = nullptr; }
extern "C" unsigned long long ps3_qpc_us(void);
extern "C" void ps3_tl_at(unsigned long long t, char ev, uint32_t a, uint32_t b);
static struct { long lr; long long us; long n; } s_ws[32];
static long long s_ws_win;
static std::mutex s_ws_lock;

/* RACACIT_LUA_FILE=<path> (test hook): when the file exists, its text runs
 * as a Lua chunk on the level scripts' own Lua state, then the file is
 * deleted -- e.g. "on_elapsed(1, function() go(9) end)" in a level whose
 * scripts have a debug go() (Axiom: 9 = the boss battle;
 * scripts/gameplay/gameplay_0_global.lua in level_cached.psarc), or
 * "warp(get_hero(), teleporter_ship)". It goes through the game's
 * load-and-pcall func_005004BC (its execute() uses a config state that is
 * gone after loading): at a script's call into the engine (racacit_luac_trace,
 * r3 = the calling Lua thread), or -- since a level can go a long time
 * without one -- at the main thread's per-frame wait, outside any Lua code,
 * on the level's main Lua thread (found from the last traced call: Lua 5.1
 * L->l_G at +16, G->mainthread at +100, checked by M->l_G == G). The chunk
 * sits below the guest stack pointer during the call and every register is
 * put back after it. */
void func_005004BC(ppu_context* ctx);
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
static volatile uint32_t s_lua_main;
static unsigned s_lua_level;   /* g_racacit_level_changes when s_lua_main was last confirmed */
#if defined(__ANDROID__)
extern "C" int racacit_companion_take_equip(void);   /* android_companion.cpp: a tap on the second screen */
#endif
static const char* racacit_lua_file_path(void)
{
    static const char* path = (const char*)1;
    if (path == (const char*)1) path = getenv("RACACIT_LUA_FILE");
    return path;
}
static int racacit_cheats_on(void);
extern "C" int rsx_photo_enabled(void);   /* photo mode (game/photo_mode.cpp) runs the level's Lua too */
static void racacit_lua_note_state(uint32_t L)
{
#if !defined(__ANDROID__)   /* on Android the companion's equip needs it too */
    /* only the test hook, the cheat menu and photo mode need it: no guest reads per script call otherwise */
    if (!racacit_lua_file_path() && !racacit_cheats_on() && !rsx_photo_enabled()) return;
#endif
    if (!L || L >= 0x40000000u) return;
    const uint32_t G = vm_read32(L + 16u);
    if (!G || G >= 0x40000000u) return;
    const uint32_t M = vm_read32(G + 100u);
    if (!M || M >= 0x40000000u || vm_read32(M + 16u) != G) return;
    if (M != s_lua_main) { s_lua_main = M; fprintf(stderr, "[lua-file] level Lua main thread 0x%08X (global 0x%08X)%c", M, G, 10); }
    s_lua_level = g_racacit_level_changes;
}
static void racacit_lua_file(ppu_context* ctx, uint32_t L)
{
    if (!L) return;
    char code[1024];
    size_t n = 0;
#if defined(__ANDROID__)
    /* A weapon tapped on the second screen, by the call the level scripts use.
     * Not on a Lua state from before a level change: it may be gone. */
    if (s_lua_level == g_racacit_level_changes) {
        const int weapon = racacit_companion_take_equip();
        if (weapon >= 0) n = (size_t)snprintf(code, sizeof code, "hero_equip(get_hero(), %d)", weapon);
    }
#endif
    if (!n) {
        const char* path = racacit_lua_file_path();
        if (!path) return;
        static unsigned long long next;
        const unsigned long long now = ps3_qpc_us();
        if (now < next) return;
        next = now + 500000ull;
        FILE* f = fopen(path, "rb");
        if (!f) return;
        n = fread(code, 1, sizeof code - 1, f);
        fclose(f); remove(path);
        code[n] = 0;
        if (!n) return;
    }
    racacit_lua_run(ctx, L, code);
}
/* `code` run on Lua state L through func_005004BC, everything put back after.
 * Returns the call's status (0 = ran). The chunk is copied below the guest sp. */
static int racacit_lua_run(ppu_context* ctx, uint32_t L, const char* code, int quiet)
{
    const size_t n = strlen(code);
    if (!L || !n || n > 3000) return -1;
    static uint64_t gpr[32], lr, ctr; static double fpr[32]; static u128 vr[32]; static uint32_t cr, xer, fpscr, vscr;
    memcpy(gpr, ctx->gpr, sizeof gpr); memcpy(fpr, ctx->fpr, sizeof fpr); memcpy(vr, ctx->vr, sizeof vr);
    cr = ctx->cr; lr = ctx->lr; ctr = ctx->ctr; xer = ctx->xer; fpscr = ctx->fpscr; vscr = ctx->vscr;
    const uint32_t sp = (uint32_t)ctx->gpr[1], str = (sp - 0x1000u) & ~15u, nsp = (sp - 0x1400u) & ~15u;
    memcpy(vm_base + str, code, n + 1);
    vm_write32(nsp, 0); vm_write32(nsp + 4, sp);          /* back chain */
    ctx->gpr[1] = nsp; ctx->gpr[3] = L; ctx->gpr[4] = str;
    func_005004BC(ctx);
    while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf(ctx); }
    const int status = (int)(int32_t)ctx->gpr[3];
    memcpy(ctx->gpr, gpr, sizeof gpr); memcpy(ctx->fpr, fpr, sizeof fpr); memcpy(ctx->vr, vr, sizeof vr);
    ctx->cr = cr; ctx->lr = lr; ctx->ctr = ctr; ctx->xer = xer; ctx->fpscr = fpscr; ctx->vscr = vscr;
    if (!quiet || status) fprintf(stderr, "[lua-file] ran \"%s\" on 0x%08X: status %d%c", code, L, status, 10);
    return status;
}

/* ===========================================================================
 * The cheat menu (launcher Settings > Game "Cheat menu", RACACIT_CHEATS=1;
 * the in-game Settings menu's Cheats page, rsx_host_ui.c, where the Trophies
 * page is). The menu only queues; the work is done here, on the main game
 * thread at its per-frame wait (racacit_wait_begin), with the game's own
 * script calls and functions:
 *   bolts      hero_add_bolts(get_hero(), n)
 *   weapons    the player record's inventory (0x00E248F0, 0x17 entries of
 *              0x18: +0x0 id, +0x4 experience (float), +0x8 ammo, +0x15
 *              owned, +0x16 level from 0). func_00467A58(entry) = its top
 *              level, func_004672EC(id) = its config (the experience to leave
 *              level L at +0x140 + 4*L), func_00467C30(entry, f1 = xp) sets
 *              the experience and the level it reaches (the game's own level
 *              up), func_00467D98(entry) = the game's max-out (level 5 for a
 *              weapon with more than 4 levels), func_0046724C(entry) = its name
 *              in the game's language (the Omega name at the top).
 *   god mode   health_set_invulnerability(get_hero(), true), again every 2 s
 *              (a respawn or a new level brings a new hero), hero_heal once
 *   teleport   set_level(LEVEL_...); a boss: then the new level's debug
 *              go(n) (it sets the story flags up to that checkpoint, saves
 *              there and kills the hero with damage 1000 so he respawns in
 *              it). The wait is the level's own Lua (__rc_try, once a second,
 *              at least 11 s into the level): the hero shown, alive and
 *              standing still for 2 s -- a kill a few seconds in, while the
 *              ship is still landing, left Axiom with no hero (2026-11-05).
 *              God mode is dropped for the kill (__rc_hold, 15 s) and only
 *              re-applied to a live hero; after 2 min the jump is dropped.
 * Skill points and trophies: none while the menu is on, and none ever again
 * in a save a cheat was used in -- the mark is byte +0xE0C3 of the player
 * record, which is GAME.SAV itself (padding before the save counter at
 * +0xE0C4; no game code reads or writes it). A copy of the save from before
 * keeps no mark. Skill points: func_0021EF30 (patch-lift #20); trophies:
 * the runtime's unlock gate (sceNpTrophySetUnlockGate). The Insomniac Museum
 * is not a destination (owner: it stays behind the 40 Zoni and Vorselon).
 * ======================================================================== */
void func_00467A58(ppu_context* ctx);
void func_004672EC(ppu_context* ctx);
void func_00467C30(ppu_context* ctx);
void func_00467D98(ppu_context* ctx);
void func_0046724C(ppu_context* ctx);
void func_00466D7C(ppu_context* ctx);
static const uint32_t kChPlayer = 0x00E248E0u;            /* [pool 0xC97940 - 0x7FC4] */
static const uint32_t kChInv = kChPlayer + 0x10u;
static const uint32_t kChMark = kChPlayer + 0xE0C3u;
static int racacit_cheats_on(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_CHEATS"); on = e && *e == '1'; }
    return on;
}
static int racacit_rewards_blocked(void) { return racacit_cheats_on() || vm_base[kChMark] != 0; }
static int racacit_trophy_gate(void) { return racacit_rewards_blocked(); }
extern "C" int racacit_skillpoint_blocked(uint32_t id)
{
    if (!racacit_rewards_blocked()) return 0;
    static int said;
    if (said++ < 16) fprintf(stderr, "[cheats] skill point %u not awarded: cheats %s%c", id,
                             racacit_cheats_on() ? "are on" : "were used in this save", 10);
    return 1;
}
/* A guest function called from here (the main thread, at its wait): r3 and f1
 * in, r3 and f1 out, every register put back. */
static uint32_t racacit_guest_call(ppu_context* ctx, void (*fn)(ppu_context*), uint32_t r3, double f1, double* f1_out)
{
    static uint64_t gpr[32], lr, ctr; static double fpr[32]; static u128 vr[32]; static uint32_t cr, xer, fpscr, vscr;
    memcpy(gpr, ctx->gpr, sizeof gpr); memcpy(fpr, ctx->fpr, sizeof fpr); memcpy(vr, ctx->vr, sizeof vr);
    cr = ctx->cr; lr = ctx->lr; ctr = ctx->ctr; xer = ctx->xer; fpscr = ctx->fpscr; vscr = ctx->vscr;
    const uint32_t sp = (uint32_t)ctx->gpr[1], nsp = (sp - 0x1400u) & ~15u;
    vm_write32(nsp, 0); vm_write32(nsp + 4, sp);
    ctx->gpr[1] = nsp; ctx->gpr[3] = r3; ctx->fpr[1] = f1;
    fn(ctx);
    while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf(ctx); }
    const uint32_t r = (uint32_t)ctx->gpr[3];
    if (f1_out) *f1_out = ctx->fpr[1];
    memcpy(ctx->gpr, gpr, sizeof gpr); memcpy(ctx->fpr, fpr, sizeof fpr); memcpy(ctx->vr, vr, sizeof vr);
    ctx->cr = cr; ctx->lr = lr; ctx->ctr = ctr; ctx->xer = xer; ctx->fpscr = fpscr; ctx->vscr = vscr;
    return r;
}
static const struct { const char* name; const char* level; int go; } k_ch_dest[] = {
    { "Great Clock: Sector A (Clank)", "LEVEL_GREAT_CLOCK_A", 0 },
    { "Zolar Forest",                  "LEVEL_ZOLAR_FOREST", 0 },
    { "Space: sector 1",               "LEVEL_SPACE_SECTOR_1", 0 },
    { "Vorselon's ship",               "LEVEL_GALACTON_SHIP", 0 },
    { "Great Clock: Sector B (Clank)", "LEVEL_GREAT_CLOCK_B", 0 },
    { "Space: sector 2",               "LEVEL_SPACE_SECTOR_2", 0 },
    { "Molonoth Fields",               "LEVEL_MOLONOTH", 0 },
    { "Axiom City",                    "LEVEL_AXIOM_CITY", 0 },
    { "Great Clock: Sector C (Clank)", "LEVEL_GREAT_CLOCK_C", 0 },
    { "Space: sector 3",               "LEVEL_SPACE_SECTOR_3", 0 },
    { "Krell Canyon",                  "LEVEL_KRELL_CANYON", 0 },
    { "Agorian Battleplex",            "LEVEL_AGORIAN_ARENA", 0 },
    { "Tombli Outpost",                "LEVEL_TOMBLI", 0 },
    { "Great Clock: Sector D (Clank)", "LEVEL_GREAT_CLOCK_D", 0 },
    { "Space: sector 4",               "LEVEL_SPACE_SECTOR_4", 0 },
    { "Valkyrie Fleet",                "LEVEL_VALKYRIE_FLEET", 0 },
    { "Nefarious Station",             "LEVEL_NEFARIOUS_STATION", 0 },
    { "Space: sector 5",               "LEVEL_SPACE_SECTOR_5", 0 },
    { "Gimlick Valley",                "LEVEL_GIMLICK", 0 },
    { "Great Clock: Sector E",         "LEVEL_GREAT_CLOCK_E", 0 },
    { "Boss: Great Clock B (Clank)",   "LEVEL_GREAT_CLOCK_B", 16 },
    { "Boss: Axiom City",              "LEVEL_AXIOM_CITY", 9 },
    { "Boss: Valkyrie Fleet",          "LEVEL_VALKYRIE_FLEET", 16 },
    { "Boss: Nefarious Station",       "LEVEL_NEFARIOUS_STATION", 17 },
    { "Boss: the final battle",        "LEVEL_GREAT_CLOCK_E", 5 },
};
struct RacChWeapon { int level, top; char name[64]; };
static std::mutex s_ch_mu;
static RacChWeapon s_ch_w[0x17];
static int s_ch_ids[0x17], s_ch_n;
static struct { int cmd, arg; } s_ch_q[16];
static int s_ch_qn;
static volatile int s_ch_god;
static int racacit_ch_weapons(int* ids, int max)
{
    std::lock_guard<std::mutex> g(s_ch_mu);
    const int n = s_ch_n < max ? s_ch_n : max;
    for (int i = 0; i < n; i++) ids[i] = s_ch_ids[i];
    return n;
}
static int racacit_ch_weapon(int id, char* name, int n, int* level, int* top)
{
    std::lock_guard<std::mutex> g(s_ch_mu);
    if (id < 0 || id >= 0x17 || !s_ch_w[id].top) return 0;
    snprintf(name, (size_t)n, "%s", s_ch_w[id].name);
    *level = s_ch_w[id].level; *top = s_ch_w[id].top;
    return 1;
}
static int racacit_ch_n_dests(void) { return (int)(sizeof k_ch_dest / sizeof k_ch_dest[0]); }
static const char* racacit_ch_dest(int i) { return i >= 0 && i < racacit_ch_n_dests() ? k_ch_dest[i].name : ""; }
static void racacit_ch_command(int cmd, int arg)
{
    std::lock_guard<std::mutex> g(s_ch_mu);
    if (cmd == RSX_CHEAT_GOD) s_ch_god = arg ? 1 : 0;   /* the row shows it at once */
    if (s_ch_qn < 16) { s_ch_q[s_ch_qn].cmd = cmd; s_ch_q[s_ch_qn].arg = arg; s_ch_qn++; }
}
static int racacit_ch_god(void) { return s_ch_god; }
static const rsx_cheat_api k_ch_api = { racacit_ch_weapons, racacit_ch_weapon, racacit_ch_n_dests,
                                        racacit_ch_dest, racacit_ch_command, racacit_ch_god };
static void racacit_cheats_register(void)
{
    sceNpTrophySetUnlockGate(racacit_trophy_gate);
    if (!racacit_cheats_on()) return;
    rsx_host_ui_set_cheats(&k_ch_api);
    fprintf(stderr, "[cheats] the cheat menu is on (Settings > Cheats): no skill points or trophies while it is%c", 10);
}
/* The inventory as the menu shows it: owned weapons that have levels. */
static void racacit_ch_snapshot(ppu_context* ctx)
{
    RacChWeapon w[0x17]; int ids[0x17], n = 0;
    memset(w, 0, sizeof w);
    for (int id = 0; id < 0x17; id++) {
        const uint32_t e = kChInv + (uint32_t)id * 0x18u;
        if (!vm_base[e + 0x15] || vm_read32(e) != (uint32_t)id) continue;
        const uint32_t top = racacit_guest_call(ctx, func_00467A58, e, 0.0, nullptr);
        if (!top || top > 16) continue;
        w[id].level = vm_base[e + 0x16]; w[id].top = (int)top;
        const uint32_t nm = racacit_guest_call(ctx, func_0046724C, e, 0.0, nullptr);
        if (nm && nm < 0x40000000u) {
            int k = 0;
            for (; k < 63 && vm_base[nm + k]; k++) w[id].name[k] = (char)vm_base[nm + k];
            w[id].name[k] = 0;
        }
        if (!w[id].name[0]) snprintf(w[id].name, sizeof w[id].name, "Weapon %d", id);
        ids[n++] = id;
    }
    std::lock_guard<std::mutex> g(s_ch_mu);
    memcpy(s_ch_w, w, sizeof w); memcpy(s_ch_ids, ids, sizeof ids); s_ch_n = n;
}
static void racacit_ch_mark(void)
{
    if (!vm_base[kChMark]) fprintf(stderr, "[cheats] this save is marked: no skill points or trophies in it from now on%c", 10);
    vm_base[kChMark] = 1;
}
static void racacit_ch_weapon_xp(ppu_context* ctx, uint32_t e, float xp)
{
    double before = 0.0, after = 0.0;
    racacit_guest_call(ctx, func_00466D7C, e, 0.0, &before);   /* ammo capacity at the old level */
    racacit_guest_call(ctx, func_00467C30, e, xp, nullptr);
    racacit_guest_call(ctx, func_00466D7C, e, 0.0, &after);
    uint32_t a = vm_read32(e + 8); float ammo; memcpy(&ammo, &a, 4);
    if (after > 0.0 && ammo > (float)after) { ammo = (float)after; memcpy(&a, &ammo, 4); vm_write32(e + 8, a); }
    (void)before;
}
static void racacit_cheats_tick(ppu_context* ctx)
{
    if (!racacit_cheats_on()) return;
    const uint32_t L = s_lua_main;
    if (!L) return;
    const unsigned long long now = ps3_qpc_us();
    struct { int cmd, arg; } q[16]; int nq;
    { std::lock_guard<std::mutex> g(s_ch_mu); nq = s_ch_qn; memcpy(q, s_ch_q, sizeof q); s_ch_qn = 0; }
    static int go_n; static uint32_t go_from; static unsigned long long go_t, god_t, snap_t;
    char code[640];
    for (int i = 0; i < nq; i++) {
        const int cmd = q[i].cmd, arg = q[i].arg;
        racacit_ch_mark();
        if (cmd == RSX_CHEAT_BOLTS) {
            snprintf(code, sizeof code, "hero_add_bolts(get_hero(), %d)", arg);
            racacit_lua_run(ctx, L, code);
        } else if (cmd == RSX_CHEAT_WEAPON_UP && arg >= 0 && arg < 0x17) {
            const uint32_t e = kChInv + (uint32_t)arg * 0x18u;
            const uint32_t top = racacit_guest_call(ctx, func_00467A58, e, 0.0, nullptr);
            const uint32_t lv = vm_base[e + 0x16];
            if (!vm_base[e + 0x15] || !top || lv >= top) continue;
            const uint32_t cfg = racacit_guest_call(ctx, func_004672EC, (uint32_t)arg, 0.0, nullptr);
            if (!cfg || cfg >= 0x40000000u) continue;
            const uint32_t t = vm_read32(cfg + 0x140u + 4u * lv); float xp; memcpy(&xp, &t, 4);
            racacit_ch_weapon_xp(ctx, e, xp);
            fprintf(stderr, "[cheats] weapon %d: level %u -> %u%c", arg, lv + 1, vm_base[e + 0x16] + 1u, 10);
        } else if (cmd == RSX_CHEAT_WEAPONS_MAX || cmd == RSX_CHEAT_WEAPONS_RESET) {
            int k = 0;
            for (int id = 0; id < 0x17; id++) {
                const uint32_t e = kChInv + (uint32_t)id * 0x18u;
                if (!vm_base[e + 0x15] || vm_read32(e) != (uint32_t)id) continue;
                if (!racacit_guest_call(ctx, func_00467A58, e, 0.0, nullptr)) continue;
                if (cmd == RSX_CHEAT_WEAPONS_MAX) racacit_guest_call(ctx, func_00467D98, e, 0.0, nullptr);
                else racacit_ch_weapon_xp(ctx, e, 0.0f);
                k++;
            }
            fprintf(stderr, "[cheats] %d weapons %s%c", k, cmd == RSX_CHEAT_WEAPONS_MAX ? "maxed out" : "back to level 1", 10);
        } else if (cmd == RSX_CHEAT_GOD) {
            snprintf(code, sizeof code, arg ? "health_set_invulnerability(get_hero(), true); hero_heal(get_hero())"
                                            : "health_set_invulnerability(get_hero(), false)");
            racacit_lua_run(ctx, L, code);
            god_t = now;
        } else if (cmd == RSX_CHEAT_GO && arg >= 0 && arg < racacit_ch_n_dests()) {
            snprintf(code, sizeof code, "set_level(%s)", k_ch_dest[arg].level);
            racacit_lua_run(ctx, L, code);
            go_n = k_ch_dest[arg].go; go_from = L; go_t = 0;
            fprintf(stderr, "[cheats] teleport: %s%c", k_ch_dest[arg].name, 10);
        }
        snap_t = 0;   /* the menu sees the change at once */
    }
    if (go_n && L != go_from) {   /* the new level's scripts are running */
        if (!go_t) go_t = now;
        else if (now - go_t > 3000000ull) {
            snprintf(code, sizeof code,
                     "__rc_n = 0 __rc_p = nil __rc_t = 0 "
                     "function __rc_try() "
                     "__rc_t = __rc_t + 1 "
                     "if __rc_t > 120 then return end "
                     "local h = get_hero() "
                     "if __rc_t < 8 or is_hidden(h) or not is_alive(h) then __rc_n = 0 __rc_p = nil on_elapsed(1, __rc_try) return end "
                     "local p = get_pos(h) "
                     "if __rc_p and get_dist(p, __rc_p) < 0.05 then __rc_n = __rc_n + 1 else __rc_n = 0 end "
                     "__rc_p = p "
                     "if __rc_n < 2 then on_elapsed(1, __rc_try) return end "
                     "__rc_hold = true health_set_invulnerability(h, false) go(%d) "
                     "on_elapsed(15, function() __rc_hold = nil end) "
                     "end "
                     "on_elapsed(1, __rc_try)", go_n);
            racacit_lua_run(ctx, L, code, 1);
            fprintf(stderr, "[cheats] boss jump: go(%d) once the hero has stood free for 2 s%c", go_n, 10);
            go_n = 0;
        }
    }
    if (s_ch_god && now - god_t > 2000000ull) {   /* not while a boss jump respawns him */
        god_t = now;
        racacit_lua_run(ctx, L, "if not __rc_hold and is_alive(get_hero()) then health_set_invulnerability(get_hero(), true) end", 1);
    }
    if (now - snap_t > 1000000ull) { snap_t = now; racacit_ch_snapshot(ctx); }
}

/* The main thread's two waits on SPU jobs, 10-15 ms of a heavy frame: the game spins, as it
 * could on a PS3 with its own PPU. On a phone that holds the fastest core while the lanes that
 * it waits for queue up on the others. After a short spin (most hand-offs are quick) it sleeps
 * in small steps instead. RACACIT_WAIT_SPIN_US, RACACIT_WAIT_SLEEP_US (0: spin as the game does). */
extern "C" uint64_t ppu_timebase_now(void);
#if defined(__ANDROID__)
#include <sys/auxv.h>
#include <sched.h>
/* Set by main.cpp: the main thread has a core of its own (android_cpu_policy). */
extern "C" { int g_racacit_main_core_own; }
/* Where the main thread has a core nobody else may use, waiting on it holds nothing up, so it need
 * not go through the scheduler: 16,000 sleeps a second at 30-60 us a wake, dozens of waits a frame.
 * WFE stops the core until the line of the word it waits for is written, and wakes at once; the
 * kernel's event stream ends it within ~100 us regardless (without one, the sleep below). The word
 * can change just before the WFE: then that is the 100 us. RACACIT_WAIT_WFE=0: always sleep. */
static int racacit_wfe_ok(void)
{
    static int ok = -1;
    if (ok < 0) {
        const char* e = getenv("RACACIT_WAIT_WFE");
        ok = !(e && *e == '0') && g_racacit_main_core_own && (getauxval(AT_HWCAP) & (1ul << 2));   /* HWCAP_EVTSTRM */
    }
    return ok;
}
#endif
#if defined(__ANDROID__)
/* Time the main thread has spent in these waits, in timebase ticks: the companion's Status
 * page shows it beside the thread's CPU share, which counts the WFE below as running. */
extern "C" { unsigned long long g_racacit_main_wait_ticks; }
/* main.cpp: the core swap, polled once a wait is long, undone when it ends. */
extern "C" void racacit_swap_poll(unsigned long long waited_tb);
extern "C" void racacit_swap_end(void);
#endif
/* The PPU spin hint ("or 31,31,31", 32 in a row) in the collision module's 25 wait loops, lifted as
 * this call (game/src/recomp/ppu_recomp_016/019.cpp, v113-android.24). As an instruction it does
 * nothing. With the collision jobs as fibers (RACACIT_COLL_FIBER=1, spu_drain.c) the main thread
 * runs them from here; otherwise it is one load. (It also slept here for the co-located collision
 * lanes of .23-.26, RACACIT_COLOC: removed, measured worse.) */
#if defined(__ANDROID__)
#include <unistd.h>
#include <sys/syscall.h>
extern "C" { extern long g_racacit_main_tid; }
#endif
#if defined(__ANDROID__)
/* spu_drain.c: the collision jobs as fibers (v113-android.27). Published ones the main thread runs
 * from its waits: the answer it spins for is what they compute. */
extern "C" { extern volatile int g_racacit_fibers_live; int racacit_fibers_service(void);
             int racacit_fibers_service_owned(void); void racacit_fibers_main_away(void);    /* 0.2.0.49 */
             int racacit_fibers_halt(const volatile uint32_t* word, uint32_t seen); }        /* 0.6.1 */
/* 0.6.1: the hint has just run the ready fibers, this many: for the poll that follows it in the same loop
 * (racacit_wait_poll reads and clears it). The main thread's alone. */
static int s_main_hinted, s_main_hint_ran;
/* 2026-12-29, RACACIT_JOB_SWAP=1 (off: not measured yet). The wait on a job of the lanes (func_00696614) has the hint in its
 * loop too: 16 of them in the game's delay, func_00665A68, called with this return address. So since 0.6.1 it counts as a
 * wait on the main thread's own fibers: no core swap, and the lanes never hear that the main thread is away (the top core
 * halted 120-190 ms a second in the owner's fights while the jobs ran on the mid cores at a third of its speed). With the
 * switch the hint leaves that wait alone, so racacit_wait_poll treats it as what it is; and the swap is made after 60 us
 * instead of 150, but only in waits that have been long so far (their average by caller, kSwapFromUs). */
static const uint32_t kJobDelayLr = 0x00696758u; static const unsigned kSwapFromUs = 500;
static int racacit_job_swap(void)
{
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) { const char* e = getenv("RACACIT_JOB_SWAP"); on = e && *e == '1'; }
    return on;
}
static struct { uint32_t lr, us; } s_job_avg[64];   /* racacit_wait_begin/_end, the main thread's */
static uint32_t s_job_lr; static unsigned long long s_job_t0; static int s_job_depth;
static inline int racacit_job_long(void) { const auto& a = s_job_avg[(s_job_lr >> 2) & 63u]; return a.lr == s_job_lr && a.us >= kSwapFromUs; }
static void racacit_job_took(uint32_t lr, unsigned long long us)
{
    auto& a = s_job_avg[(lr >> 2) & 63u];
    const uint32_t d = us > 20000u ? 20000u : (uint32_t)us;
    a.us = a.lr == lr ? (a.us * 7u + d) / 8u : d; a.lr = lr;
}
#endif
extern "C" void racacit_ppu_spin_hint(ppu_context* ctx)
{
    (void)ctx;
#if defined(__ANDROID__)
    if (__builtin_expect(!__atomic_load_n(&g_racacit_fibers_live, __ATOMIC_RELAXED), 1)) return;
    static thread_local int t_main = -1;
    if (t_main < 0) t_main = g_racacit_main_tid && (long)syscall(SYS_gettid) == g_racacit_main_tid;
    if (t_main) {
        if ((uint32_t)ctx->lr == kJobDelayLr && racacit_job_swap()) return;
        s_main_hint_ran = racacit_fibers_service(); s_main_hinted = 1;
    }
#endif
}
#if defined(__ANDROID__)
/* 0.2.0.13, "[collwait]" (main.cpp): the main thread's waits split, in lane-clock ticks (19.2 MHz):
 * g_racacit_cw[w][c], w 0 = the 2A7F1C wait (CollBroad's frame record), 1 = every other wait; c 0-2
 * ran the narrow phase / the broad phase / another job in the fibers service (spu_drain.c
 * g_racacit_cw_run), 3 spun with the broad phase running on another thread (its lane), 4 with the
 * narrow phase or another job on another thread, 5 with a fiber parked and not ready, 6 with no fiber
 * slot in use; 7 (also counted in 0-2) ran while the core swap had the main thread on the small cores;
 * 8 (0.2.0.49, RACACIT_FIBER_IDLE=1) idled -- WFE or slept -- while the lanes ran the parked fibers.
 * Spin = the time from one poll's end to the next poll, put down to what the next poll finds. Main
 * thread only.
 * g_racacit_halt_n (0.6.1): idle steps of these waits: 0 taken in a wait on the thread's own fibers, 1 in another one,
 * 2 not taken, the waited-for word had changed since the game looked, 3 not taken, a fiber had become ready. */
extern "C" { unsigned long g_racacit_halt_n[4]; volatile unsigned long long g_racacit_cw[2][9];
             extern volatile unsigned long long g_racacit_cw_run[3]; int racacit_fibers_spin_cause(void);
             extern volatile int g_racacit_main_off_top; }   /* main.cpp: the core swap moved it to the small cores */
static inline unsigned long long racacit_cw_clock(void)
{
    unsigned long long v; __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(v)); return v;
}
/* 0.2.0.49, RACACIT_FIBER_IDLE (on unless 0 since 0.6.1): the main thread idles in its waits while collision fibers are
 * parked, instead of polling at full speed (~160 ms a second then; about half a watt on the Thor, 2026-12-08).
 *   - A wait on a job of the lanes (no spin hint in its loop: func_00660924; func_00696614 only with RACACIT_JOB_SWAP=1,
 *     see racacit_job_swap): once it has spun RACACIT_WAIT_SPIN_US with
 *     nothing to run, it tells the lanes it is away (spu_drain.c racacit_fibers_main_away: each lane takes its fiber as
 *     soon as it is ready) and idles; later polls run only the fibers parked in its own interrupt handler, which no
 *     lane may run.
 *   - A wait on the fibers themselves (its loop has the spin hint, which runs the ready ones on every turn; the
 *     collision records: func_00555EAC): it stays theirs, and halts until a write makes one ready (0.6.1,
 *     racacit_fibers_halt; RACACIT_HINT_HALT=0: as the other kind, which did not work there -- the hint took "away"
 *     back on the next turn, and a fiber's answer waited for the halt's own end -- except the 2A7F1C wait, the
 *     collision pipeline's, which then keeps polling). */
static int racacit_wait_switch(const char* name)   /* on unless 0 */
{
    const char* e = getenv(name); return !(e && *e == '0');
}
static inline void racacit_halt_note(int k) { __atomic_fetch_add(&g_racacit_halt_n[k], 1ul, __ATOMIC_RELAXED); }
/* The idle step of a wait: WFE on the waited-for word where the main thread has a core of its own (the
 * kernel's event stream ends it within ~100 us), else a short sleep. `seen`: the word at this poll; if it holds
 * something else by now, no idling. fibers: the halt that a fiber's event ends as well. */
static inline void racacit_wait_idle(uint32_t ea, uint32_t seen, long sleep_ns, int fibers)
{
    /* (0.2.1: g_racacit_main_core_own also live -- 0 while the thermal limit leaves the top core idle and the main
     * thread shares the mid cores with the SPU lanes: main.cpp racacit_top_core_off) */
    if (ea >= 0x10000u && racacit_wfe_ok() && __atomic_load_n(&g_racacit_main_core_own, __ATOMIC_RELAXED)) {
        const volatile uint32_t* const p = (const volatile uint32_t*)(vm_base + (ea & ~3u));
        if (fibers) {
            static const int kind[3] = { 0, 2, 3 };
            racacit_halt_note(kind[racacit_fibers_halt(p, seen)]);
            return;
        }
        uint32_t v;
        __asm__ volatile("ldaxr %w0, [%1]" : "=&r"(v) : "r"(p) : "memory");
        if (v != seen) { __asm__ volatile("clrex" ::: "memory"); racacit_halt_note(2); return; }
        __asm__ volatile("wfe" ::: "memory");
        racacit_halt_note(1);
        return;
    }
    const struct timespec ts = { 0, sleep_ns };
    nanosleep(&ts, NULL);
}
/* 0.2.0.56, RACACIT_WALKER_WFE (default on; 0 = off): the walker stopped on a word (cellGcm_fifo_blocked). It used
 * to drain again at once, over and over, at ~8 clock reads and a lock a round, until the word changed: 0.2 ms a
 * frame of clock reads alone in Axiom City. It halts on the word's line instead: any write to it ends the wait
 * (as does the kernel's event stream, within ~100 us), and a word that has changed already is not waited for. */
extern "C" unsigned long g_rsx_walker_halts;   /* rsx_commands.c: in the [rsx-stats] line */
extern "C" int racacit_walker_halt(uint32_t ea, uint32_t seen)
{
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) { const char* e = getenv("RACACIT_WALKER_WFE"); on = !(e && *e == '0') && (getauxval(AT_HWCAP) & (1ul << 2)); }   /* HWCAP_EVTSTRM (racacit_wfe_ok also asks for a core of the main thread's own, and remembers) */
    if (!on || ea < 0x10000u) return 0;
    uint32_t v;
    const volatile uint32_t* const p = (const volatile uint32_t*)(vm_base + (ea & ~3u));
    __asm__ volatile("ldaxr %w0, [%1]" : "=&r"(v) : "r"(p) : "memory");
    if (__builtin_bswap32(v) != seen) { __asm__ volatile("clrex" ::: "memory"); return 0; }
    __asm__ volatile("wfe" ::: "memory");
    g_rsx_walker_halts++;
    return 1;
}
#endif
extern "C" void racacit_wait_poll(uint64_t* since, uint32_t ea)
{
#if defined(__ANDROID__)
    static long s_spin = -1, s_sleep_ns;
    static int s_idle_on, s_hint_halt, s_hint_swap, s_look;
    if (s_spin < 0) {
        s_idle_on = racacit_wait_switch("RACACIT_FIBER_IDLE");
        s_hint_halt = racacit_wait_switch("RACACIT_HINT_HALT");
        s_look = racacit_wait_switch("RACACIT_WAIT_LOOK");
        const char* e = getenv("RACACIT_HINT_SWAP"); s_hint_swap = e && *e == '1';
        e = getenv("RACACIT_WAIT_SLEEP_US");
        s_sleep_ns = (e ? atol(e) : 20) * 1000;
        e = getenv("RACACIT_WAIT_SPIN_US");
        s_spin = (e ? atol(e) : 20) * 80;   /* 79.8 ticks of the timebase a microsecond */
    }
    if (!s_sleep_ns) return;
    const uint64_t now = ppu_timebase_now();
    /* Each poll adds the time since the one before it in the same wait (a gap over 1 ms is
     * not a poll loop). The two waits are the main thread's; only it writes the sum. */
    static __thread uint64_t t_last;
    if (*since && now - t_last < 79800u)
        __atomic_store_n(&g_racacit_main_wait_ticks, g_racacit_main_wait_ticks + (now - t_last), __ATOMIC_RELAXED);
    t_last = now;
    /* 0.6.1 (RACACIT_WAIT_LOOK=0: off): the game's loop looks at the word, then this thread runs the fibers that are
     * ready -- which may write the answer -- and then idled without another look, up to 100 us with the answer there.
     * A word that differs from the last poll's has changed since the loop looked, or just before: one more turn. */
    static thread_local uint32_t t_word_ea, t_word;
    const uint32_t word = ea >= 0x10000u ? __atomic_load_n((const uint32_t*)(vm_base + (ea & ~3u)), __ATOMIC_ACQUIRE) : 0;
    const int moved = s_look && (!*since || t_word_ea != ea || t_word != word);
    t_word_ea = ea; t_word = word;
    /* [collwait]: the spin since this wait's last poll, by what this poll finds (main thread only). */
    static thread_local int t_cw_main = -1;
    static thread_local unsigned long long t_cw_end, t_cw_runsnap[3];
    static thread_local int t_cw_idled;   /* 0.2.0.49: the last poll idled, so the gap since is idle time (cause 8) */
    if (__builtin_expect(t_cw_main < 0, 0) && g_racacit_main_tid)
        t_cw_main = (long)syscall(SYS_gettid) == g_racacit_main_tid;
    const int cw_w = t_wait_lr == 0x002A7F1Cu ? 0 : 1;
    unsigned long long cw_run0[3] = { 0, 0, 0 };
    if (t_cw_main > 0) {
        const unsigned long long c = racacit_cw_clock();
        if (*since && c - t_cw_end < 19200u) {   /* the same wait, under 1 ms since its last poll */
            /* 0.2.0.17: fibers the spin hint ran since that poll are runs, not spin (0.2.0.13-16 counted them as
             * "parked": half the 2A7F1C wait's fiber time). */
            unsigned long long between = 0;
            for (int k = 0; k < 3; k++) {
                const unsigned long long r = g_racacit_cw_run[k] - t_cw_runsnap[k];
                if (r) { __atomic_store_n(&g_racacit_cw[cw_w][k], g_racacit_cw[cw_w][k] + r, __ATOMIC_RELAXED); between += r; }
            }
            const unsigned long long gap = c - t_cw_end;
            const int cause = t_cw_idled ? 8 : __atomic_load_n(&g_racacit_fibers_live, __ATOMIC_RELAXED) ? racacit_fibers_spin_cause() : 6;
            if (gap > between)
                __atomic_store_n(&g_racacit_cw[cw_w][cause], g_racacit_cw[cw_w][cause] + (gap - between), __ATOMIC_RELAXED);
        }
        t_cw_idled = 0;
        for (int k = 0; k < 3; k++) cw_run0[k] = g_racacit_cw_run[k];
    }
    /* Collision jobs as fibers (spu_drain.c): run the ones that have their answer, here. */
    if (__atomic_load_n(&g_racacit_fibers_live, __ATOMIC_RELAXED)) {
        const int hinted = t_cw_main > 0 && s_main_hinted;   /* the loop's spin hint ran them a moment ago */
        if (hinted) s_main_hinted = 0;
        if (!*since) *since = now;
        static thread_local uint64_t t_idle_wait;   /* *since of the wait that has told the lanes it is away */
        const int away = t_cw_main > 0 && t_idle_wait == *since;
        const int ran = hinted ? s_main_hint_ran : away ? racacit_fibers_service_owned() : racacit_fibers_service();
        if (t_cw_main > 0) {
            const int off = __atomic_load_n(&g_racacit_main_off_top, __ATOMIC_RELAXED);
            for (int k = 0; k < 3; k++)
                if (g_racacit_cw_run[k] != cw_run0[k]) {
                    const unsigned long long d = g_racacit_cw_run[k] - cw_run0[k];
                    __atomic_store_n(&g_racacit_cw[cw_w][k], g_racacit_cw[cw_w][k] + d, __ATOMIC_RELAXED);
                    if (off) __atomic_store_n(&g_racacit_cw[cw_w][7], g_racacit_cw[cw_w][7] + d, __ATOMIC_RELAXED);
                }
            t_cw_end = racacit_cw_clock();
            for (int k = 0; k < 3; k++) t_cw_runsnap[k] = g_racacit_cw_run[k];
        }
        if (ran || now - *since < (uint64_t)s_spin) return;
        /* The core swap (main.cpp racacit_swap_poll, RACACIT_SWAP_FIBERS) gives the top core to the lane running the
         * job, once a wait is long. Not in a wait on the fibers (0.6.1; RACACIT_HINT_SWAP=1: there too): this thread
         * runs them, and had to come back for the next one -- 144-204 of 199-258 swaps a second in the owner's
         * 2026-12-25 fights, five affinity calls of ~19 us and about half a millisecond in line for a core each. */
        if (!hinted && t_cw_main > 0 && racacit_job_swap()) { if (racacit_job_long()) racacit_swap_poll((now - *since) * 5u / 2u); }
        else if (!hinted || s_hint_swap) racacit_swap_poll(now - *since);
        const int halt = hinted && s_hint_halt;
        if (t_cw_main > 0 && (halt || cw_w == 1) && s_idle_on) {
            if (moved) { racacit_halt_note(2); return; }
            if (!halt && !away) { t_idle_wait = *since; racacit_fibers_main_away(); }
            t_cw_idled = 1;
            racacit_wait_idle(ea, word, s_sleep_ns, halt);
        }
        return;
    }
    if (t_cw_main > 0) { t_cw_end = racacit_cw_clock(); for (int k = 0; k < 3; k++) t_cw_runsnap[k] = g_racacit_cw_run[k]; }
    if (!*since) { *since = now; return; }
    if (now - *since < (uint64_t)s_spin) return;
    if (t_cw_main > 0 && racacit_job_swap()) { if (racacit_job_long()) racacit_swap_poll((now - *since) * 5u / 2u); }
    else racacit_swap_poll(now - *since);   /* main.cpp: the top core to the lane running the job, once long */
    if (moved) { if (t_cw_main > 0) racacit_halt_note(2); return; }
    racacit_wait_idle(ea, word, s_sleep_ns, 0);
#else
    (void)since; (void)ea;
#endif
}

/* Inside one of these waits (this thread): ppu_loader.cpp's "[main]" leaves out the syscalls and
 * library calls made within them, which [frame-waits] already counts. */
thread_local int t_racacit_in_wait;

/* ---------------------------------------------------------------------------
 * Level fixes (RACACIT_LEVEL_FIXES, default on; =0 plays every level as the
 * game wrote it): Lua run on the level's own scripts.
 *
 * Vorselon's ship (level 4), third visit, after the 40 Zoni
 * (galacton_ship gameplay_third_visit.lua). The visit starts -- dropships,
 * the hangar music, every wave and door after them -- only when its main loop
 * sees Ratchet in the area hangar_is_view_thru_catalyst (the staircase at the
 * back of the hangar) AND is_view_thru_volume(hangar_is_view_thru_target)
 * (the camera turned back toward the open hangar door) in the same frame.
 * Nothing on screen asks for that: the owner landed, walked the hangar and
 * nothing happened (2026-11-07; reproduced with his save -- the trigger itself
 * works). Here both checks also answer yes while Ratchet is in
 * visit_2_enemy_spawn_vol_1 (the landing pad by the Aphelion) or in
 * hangar_is_view_thru_target (the hangar mouth: every way in crosses it), so the
 * fight starts as he arrives
 * at the hangar. The stairs-and-camera way still works; everything after the trigger
 * is the game's own.
 *
 * Each level script runs with its own globals, so the chunk goes where the
 * proven test (RACACIT_LUA_FILE) put it: on the Lua thread of a script call
 * (the scripts' own environment) and at the main thread's per-frame wait (the
 * level's main thread, seen at a script call in this level, never a freed
 * one). Tried once a second per path, on level 4 only; a death or reload
 * re-runs the scripts and the next try puts it back (__racit_v3fix). */
uint32_t racit_current_level();   /* discord_rpc.cpp */
static const char kFixVorselon3[] =
    "if __racit_v3fix == nil and current_visit == 3 and hangar_is_view_thru_catalyst ~= nil and "
    "hangar_is_view_thru_target ~= nil and visit_2_enemy_spawn_vol_1 ~= nil then "
    "__racit_v3fix = true "
    "local inside0, view0 = is_inside, is_view_thru_volume "
    "local function arriving() return inside0(get_hero(), visit_2_enemy_spawn_vol_1) or "
    "inside0(get_hero(), hangar_is_view_thru_target) end "
    "is_inside = function(a, b, ...) "
    "if b == hangar_is_view_thru_catalyst and arriving() then return true end "
    "return inside0(a, b, ...) end "
    "is_view_thru_volume = function(v, ...) "
    "if v == hangar_is_view_thru_target and arriving() then return true end "
    "return view0(v, ...) end "
    "assert(false, \"RACiT level fix: Vorselon's ship visit 3 starts at the landing pad or the hangar mouth\") "
    "end";
static void racacit_level_fix(ppu_context* ctx, uint32_t L, int at_wait)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_LEVEL_FIXES"); on = !(e && *e == '0'); }
    if (!on || racit_current_level() != 4u) return;
    static uint32_t s_main; static unsigned s_main_gen = ~0u;
    if (!at_wait) {
        if (!L || L >= 0x40000000u) return;
        const uint32_t G = vm_read32(L + 16u);
        if (G && G < 0x40000000u) {
            const uint32_t M = vm_read32(G + 100u);
            if (M && M < 0x40000000u && vm_read32(M + 16u) == G) { s_main = M; s_main_gen = g_racacit_level_changes; }
        }
    } else {
        if (s_main_gen != g_racacit_level_changes || !s_main) return;   /* not seen in this level */
        L = s_main;
    }
    static unsigned long long next[2];
    const unsigned long long now = ps3_qpc_us();
    if (now < next[at_wait]) return;
    next[at_wait] = now + 1000000ull;
    if (racacit_lua_run(ctx, L, kFixVorselon3, 1) == 2) {
        static int n;
        if (n++ < 8) fprintf(stderr, "[level-fix] Vorselon's ship, third visit: the hangar fight starts at the landing pad or the hangar mouth (%s; RACACIT_LEVEL_FIXES=0 for the original trigger)%c",
                             at_wait ? "main thread" : "script thread", 10);
    }
}

/* Photo mode (game/photo_mode.cpp): its tick, and the level's Lua for it. */
void racacit_photo_tick(ppu_context* ctx, uint32_t L);
int racacit_photo_lua(ppu_context* ctx, const char* code) { return racacit_lua_run(ctx, s_lua_main, code, 1); }

extern "C" void racacit_wait_begin(ppu_context* ctx)
{
    t_racacit_in_wait++;
#if defined(__ANDROID__)
    racacit_swap_end();   /* (nothing to undo unless a wait ended unseen) */
    if (racacit_job_swap() && ctx->thread_id == 1u && s_job_depth++ == 0) { s_job_lr = (uint32_t)ctx->lr; s_job_t0 = rac_us(); }
#endif
    racacit_spu_kick();
    /* The main game thread's context, for the stall watch (main.cpp): it is
     * the one that waits on MobyPreRender every frame. */
    if ((uint32_t)ctx->lr == 0x006459D0u) { g_racacit_main_ctx = ctx; racacit_lua_file(ctx, s_lua_main); racacit_cheats_tick(ctx); racacit_level_fix(ctx, 0, 1);
                                            racacit_photo_tick(ctx, s_lua_main); }
    if (!rac_wait_stats()) return;
    if (t_wait_depth++ == 0) {
        t_wait_t0 = rac_us(); t_wait_lr = (uint32_t)ctx->lr;
        /* func_00929FFC (resolve a handle and wait until its object is
         * ready) has dozens of callers: key on its caller, whose return
         * address it saved at its frame + 0x90. */
        if (t_wait_lr == 0x0092A018u) t_wait_lr = vm_read32((uint32_t)ctx->gpr[1] + 0x94u);
        /* ...and func_004E7D60 is a one-line wrapper of it: its caller. */
        if (t_wait_lr == 0x004E7D70u) t_wait_lr = vm_read32((uint32_t)ctx->gpr[1] + 0x80u + 0x94u);
        g_racacit_main_wait_lr = t_wait_lr;   /* PS3_SAMPLE_INWAIT */
#if defined(__ANDROID__)
        if (s_wj_on < 0) { const char* e = getenv("RACACIT_WAITJOBS"); s_wj_on = e && *e == '1'; }
        if (s_wj_on && g_racacit_main_tid && (long)syscall(SYS_gettid) == g_racacit_main_tid) {
            g_racacit_watch_img = -1; g_racacit_watch_clk = 0;
            t_wj_t0 = wj_clock();
            g_racacit_watch_ea = (uint32_t)ctx->gpr[3] + 0x18u;
        }
#endif
        /* RACACIT_SPIN_WATCH=1: for the 6 ms-a-frame wait in func_002A7E88,
         * who sets the object's ready bit (halfword +0x18). */
        static int sw = -1; if (sw < 0) sw = getenv("RACACIT_SPIN_WATCH") ? 1 : 0;
        if (sw && t_wait_lr == 0x002A7F1Cu) {
            g_racacit_watch_img = -1;
            t_watch_obj = (uint32_t)ctx->gpr[3];
            g_racacit_watch_ea = t_watch_obj + 0x18u;
        }
    }
}

extern "C" void racacit_wait_end(void)
{
    if (t_racacit_in_wait > 0) t_racacit_in_wait--;
#if defined(__ANDROID__)
    racacit_swap_end();   /* the main thread back on the top core, the lane off it */
    if (racacit_job_swap() && s_job_depth > 0 && g_racacit_main_tid) {
        static thread_local int t_main = -1;
        if (t_main < 0) t_main = (long)syscall(SYS_gettid) == g_racacit_main_tid;
        if (t_main && --s_job_depth == 0) racacit_job_took(s_job_lr, rac_us() - s_job_t0);
    }
#endif
    if (!rac_wait_stats() || t_wait_depth <= 0 || --t_wait_depth != 0) return;
    const unsigned long long now = rac_us(), d = now - t_wait_t0;
#if defined(__ANDROID__)
    if (s_wj_on > 0 && t_wj_t0 && g_racacit_main_tid && (long)syscall(SYS_gettid) == g_racacit_main_tid) {
        g_racacit_watch_ea = 0;
        wj_end(t_wait_lr, d);
        t_wj_t0 = 0;
    }
#endif
    g_racacit_main_wait_lr = 0;
    /* PS3_TIMELINE: the wait as a 'Q' span (lr, us) -- tlan2.py pairs it
     * with the jobs and lane waits around it. */
    { const unsigned long long q = ps3_qpc_us();
      if (d > 50) ps3_tl_at(q - d, 'Q', t_wait_lr, (uint32_t)d); }
    if (t_watch_obj) {
        static int logs;
        const int img = g_racacit_watch_img;
        const unsigned long long hit = g_racacit_watch_t, q = ps3_qpc_us();
        g_racacit_watch_ea = 0;
        if (logs++ < 60)
            fprintf(stderr, "[spin-watch] obj 0x%08X waited %llu us; ready bit written by %s img %d %lld us before the end; +0x18=%04X +0x30=%08X\n",
                    t_watch_obj, d, img >= 0 ? "SPU" : "no SPU write seen,", img,
                    img >= 0 ? (long long)(q - hit) : -1ll, vm_read32(t_watch_obj + 0x18u) >> 16, vm_read32(t_watch_obj + 0x30u));
        t_watch_obj = 0;
    }
    std::lock_guard<std::mutex> g_(s_ws_lock);
    int k = 0;
    for (; k < 32; k++) if (s_ws[k].lr == (long)t_wait_lr || !s_ws[k].lr) break;
    if (k < 32) { s_ws[k].lr = (long)t_wait_lr; s_ws[k].us += (long long)d; s_ws[k].n++; }
    if (!s_ws_win) s_ws_win = (long long)now;
    else if ((long long)now - s_ws_win >= 5000000) {
        const double secs = (double)((long long)now - s_ws_win) / 1e6;
        long long tot = 0; for (int i = 0; i < 32 && s_ws[i].lr; i++) tot += s_ws[i].us;
        fprintf(stderr, "[frame-waits] %.0f ms/s waiting on SPU jobs:", (double)tot / 1000.0 / secs);
        for (int r = 0; r < 8; r++) {
            int b = -1;
            for (int i = 0; i < 32 && s_ws[i].lr; i++)
                if (s_ws[i].n > 0 && (b < 0 || s_ws[i].us > s_ws[b].us)) b = i;
            if (b < 0) break;
            fprintf(stderr, " lr=%08lX %.1fms/s (%ldx, %.0fus)", (unsigned long)s_ws[b].lr,
                    (double)s_ws[b].us / 1000.0 / secs, s_ws[b].n, (double)s_ws[b].us / (double)s_ws[b].n);
            s_ws[b].n = -s_ws[b].n;   /* mark printed */
        }
        fprintf(stderr, "\n");
        for (int i = 0; i < 32; i++) { s_ws[i].us = 0; s_ws[i].n = 0; }
        s_ws_win = (long long)now;
    }
}

/* racacit: sound starts (patch-lift (rust/racit-lift) #12): tag 0 = func_00577ED8
 * (play a sound spec), 1 = func_0057AEC0 (the backend virtual it ends in,
 * also called directly by the sound-instance layer). RACACIT_SND_TRACE=1
 * logs each new (tag, r4, caller chain) the first time it plays, with the
 * flip count, and the busiest every 5 s -- which code plays what, to pick
 * the sounds the DualSense speaker should carry. */
extern "C" unsigned cellGcm_flip_request_count(void);
extern "C" unsigned long long ps3_qpc_us(void);
static void racacit_guest_chain(ppu_context* ctx, uint32_t* out, int n)
{
    /* PPC64 ELF ABI: back chain at 0(r1), the caller's saved LR at 16(frame). */
    uint32_t fp = (uint32_t)ctx->gpr[1];
    for (int k = 0; k < n; k++) {
        out[k] = 0;
        if (!fp || fp >= 0xF0000000u) break;
        const uint32_t next = vm_read32(fp + 4);          /* low word of the 64-bit slot */
        if (!next || next <= fp || next - fp > 0x100000u) break;
        out[k] = vm_read32(next + 16 + 4);
        fp = next;
    }
}
/* DualSense speaker routing: which sounds the controller carries, by name.
 * A Crack in Time names every sound in the level's sound table (64-byte
 * entries, [[instance+0xC]]): wep_* weapons, cha_* characters, ratchet_*,
 * gad_* gadgets, amb_*, ui_*, the Zoni pickups (cha_zoni_capture_heb,
 * item_collected_zoni_cro, ...). RACACIT_DS_ROUTE: comma list of substrings
 * that route, ^ anchoring one to the start (default: wep_* weapons -- the
 * Mag-Net Launcher's sounds are mag_net_*, the Sonic Eruptor's sub_new_* --
 * and their projectiles (proj_pistol_*, proj_ryno_*, proj_rift_*,
 * proj_dynamo_*, proj_buzz_blade_*, proj_xbox_*: the Plasma Striker's),
 * the Zoni, the Aphelion's guns (its fire, missile, kinetic, swarm and plasma
 * sounds; v42-v48 routed every veh_aphelion_* sound, the engine loops too),
 * the comms chime); RACACIT_DS_SKIP: substrings that do not (default:
 * enemies' weapons that carry wep_* names -- the turrets (wep_turret_*, the
 * Valkyries' among them, wep_krell*, wep_pirateturret_*), Vorselon's attacks
 * (wep_vis_*), the Nefarious station's laser (wep_nef_*), thrown enemy bombs
 * (wep_thrown_*); since v52, after the owner heard the controller carry
 * "all sounds" in fights --; the wrench and Clank's staff; Mr. Zurkon's hover
 * hum (a loop for as long as he is out; his lines and shots stay); since v54
 * the loops that only hum -- the time bomb held and active and its ticking
 * (Clank's time bomb hummed on and off through Orvus' lines in Great Clock
 * B, owner v53: "Orvus ... in and out of the controller"; its
 * throw/activate/deactivate stay), the Constructo Bomb's lava pool, the
 * Cryomine's beep/motor/wind -- but not loops that are the firing itself
 * (proj_ryno_rock_loop, a laser's beam loop); a deployed
 * minion's damage and death cries; idle loops of an equipped or deployed
 * weapon).
 * Since v61 the Groovitron's music: its dance tracks are streams named
 * disconapoli_127inf_ab_loop, copkiller_145inf_ab_loop, ... (Axiom's and the
 * global sound tables), followed from the streaming file like _stream sounds
 * ("stick with weapons, their effects, and mr zurkon dialogue, as well as
 * groovitron music", owner, v60). NOT verified in game: no test save has it.
 * Since v50 the player's own hits and explosions route too: the Constructo
 * Pistol's shockwave mod is mostly its blast where the round lands
 * (proj_pistol_explode_dko), and without it the pistol sounded cut off on
 * the controller (owner, v49).
 * v63: a routed sound is played by the controller's own player
 * (tools/ps3recomp/libs/audio/ds_player.c) from the bank's grain script, at
 * one steady level, and ends when the game stops its instance
 * (racacit_snd_stop_hook). v42-v62 marked its samples' addresses and copied
 * whichever synth voices read them (owner, v62: "random noises ... nothing is
 * consistent"). */
extern "C" int  ds_player_enabled(void);
extern "C" void ds_player_scream(uint32_t bank_ea, uint32_t sound, float spk, float felt, uint32_t owner, const char* name);
extern "C" void ds_player_stop(uint32_t owner);
extern "C" void ds_player_bind(uint32_t owner, uint32_t handle, uint32_t snd_globals);
extern "C" void racacit_ds_stream_expect(uint32_t owner, float level, const char* name);   /* ppu_fs.cpp */
extern "C" volatile unsigned long long g_racacit_fire_ms;   /* cellPad.c: fire last pressed (ms) */
extern "C" volatile int g_racacit_fire_held;                /* ...and whether it is down now */
static thread_local int t_ds_cat = 0, t_ds_in = 0;
static thread_local uint32_t t_ds_inst;               /* the sound instance being started (the player's stop key) */
static thread_local char t_ds_name[48];               /* the routed sound being started */
static int racacit_ds_match(const char* name, const char* list)
{
    char tok[64];
    for (const char* p = list; *p; ) {
        const char* q = strchr(p, ',');
        size_t n = q ? (size_t)(q - p) : strlen(p);
        if (n && n < sizeof tok) {
            memcpy(tok, p, n); tok[n] = 0;
            if (tok[0] == '^' ? !strncmp(name, tok + 1, n - 1) : strstr(name, tok) != nullptr) return 1;   /* ^ = at the start */
        }
        if (!q) break;
        p = q + 1;
    }
    return 0;
}
static int racacit_ds_classify(const char* name)
{
    static const char* route = nullptr; static const char* skip = nullptr;
    if (!route) { const char* e = getenv("RACACIT_DS_ROUTE");
                  route = e ? e : "^wep_,^mag_net_,^sub_new_,^proj_pistol_,^proj_ryno_,^proj_rift_,^proj_dynamo_,"
                                  "^proj_buzz_blade_,^proj_xbox_,zoni,^veh_aphelion_fire,^veh_aphelion_missilefire,"
                                  "^veh_aphelion_kinetic,^veh_aphelion_swarm,^veh_aphelion_plasma,helpdesk,"
                                  "^disconapoli_,^restlessdancer_,^teknokrat_,^chainfree_,^checkeredflag_,^copkiller_,^girlrules_,^metalfuture_,"
                                  "^ui_upgrade_"; }
    if (!skip) { const char* e = getenv("RACACIT_DS_SKIP");
                 skip = e ? e : "wep_turret_,wep_krell,wep_pirateturret_,wep_vis_,wep_nef_,wep_thrown_,mrzurkon_hover,"
                                 "handloop,activeloop,lavaloop,beeploop,motorloop,windloop,alarm_clock,"
                                 "wep_wrench_,wep_clank_,damage,death,idle,flyby,ricochet,debris,"
                                 "proximity_beep,proximitylatch,zoom_amb,_amb_,tracking,connector,"
                                 /* the Hydrodisplacer's tank, held: a gurgling loop for as long as it has
                                  * liquid, at a shot's level ("too moist", owner, 0.9.4). It stays on the TV.
                                  * zoni_force_field_cro, the field at Nefarious Station's Zoni: "zoni" routed
                                  * it, a loop that restarts its layer several times a second ("a constant
                                  * churning", owner, 0.9.5). */
                                 "supsoakalive,force_field"; }
    return racacit_ds_match(name, route) && !racacit_ds_match(name, skip) ? 1 : 0;
}
/* The speaker level of a routed sound (v69): one ceiling per kind instead of
 * every sound at 1.0 into the limiter ("a lot of the weapon noises are still
 * overly loud ... there needs to be a clean baseline for how loud certain
 * volumes of weapons can be, with the only exception being zurkon having
 * slightly higher volume", owner, v68). ds_player.c also holds each sample
 * to a fixed loudness first, so these are the levels of equally loud
 * sounds. Since v69 the Constructo Bomb's proximity beep and latch (they
 * repeat for as long as a mine is armed) are not routed at all.
 * RACACIT_DS_LEVEL_SCALE scales them all (default 1). */
static float racacit_ds_level(const char* name)
{
    static float scale = -1.0f;
    if (scale < 0.0f) { const char* e = getenv("RACACIT_DS_LEVEL_SCALE"); scale = e ? (float)atof(e) : 1.0f; }
    static const struct { const char* k; float lv; } t[] = {
        { "zurk", 0.70f },                                       /* Mr. Zurkon: the one above the guns */
        /* The RYNO V: its rockets under its music, the 1812 Overture (a
         * dialogue line, mus_ryno_1812, at 0.91 -- ppu_fs.cpp
         * fs_ds_line_level): "the center piece of the weapon sounds over the
         * actual fx of the bullets" (owner, 0.9.7). */
        { "ryno", 0.30f },
        { "beep", 0.15f }, { "latch", 0.15f }, { "equip", 0.15f }, { "_arm", 0.15f }, { "click", 0.15f },
        { "reload", 0.15f }, { "emptied", 0.15f }, { "^wep_gen_", 0.15f }, { "helpdesk", 0.25f },
        /* the Zoni and the weapon level-up popup: rewards, just above a shot
         * (v77; 0.35 / 0.30 since v70 left them at a third to a sixth of a
         * shot's loudness, measured from the bank -- "still not coming
         * through", owner, v76); quiet samples lifted (ds_player.c) */
        { "zoni", 0.60f }, { "^ui_upgrade_", 0.60f },
        { "explo", 0.45f }, { "impact", 0.45f }, { "blast", 0.45f }, { "shockwave", 0.45f }, { "_hit", 0.45f },
        { "inf_ab_loop", 0.40f },                                /* the Groovitron's music */
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (racacit_ds_match(name, t[i].k)) return t[i].lv * scale;
    return 0.55f * scale;                                        /* a gun's shot */
}
static thread_local float t_ds_lvl = 1.0f;
/* Audio haptics (v57): what the DualSense's actuators play -- the player's
 * guns and projectiles, impacts, explosions, Ratchet's landings and hits --
 * category 4 next to the speaker's 1: the controller's player plays them at
 * its actuator level and cellAudio.c low-passes that into channels 3-4.
 * RACACIT_DS_HAPTIC_ROUTE / RACACIT_DS_HAPTIC_SKIP, same list syntax.
 * v61: never characters' or enemy projectiles' sounds (cha_*, hca_*): enemy
 * robots' hits and explosions matched _hit / explo ("ditch the idea of enemy
 * robots coming through the controller", owner, v60). */
static thread_local int t_ds_hcat = 0;
static int racacit_ds_haptic(const char* name)
{
    static const char* route = nullptr; static const char* skip = nullptr;
    if (!route) { const char* e = getenv("RACACIT_DS_HAPTIC_ROUTE");
                  route = e ? e : "^wep_,^mag_net_,^sub_new_,^proj_,^veh_aphelion_fire,^veh_aphelion_missile,^veh_aphelion_kinetic,"
                                  "^veh_aphelion_swarm,^veh_aphelion_plasma,explo,impact,_hit,hit_,land,crash,smash,break"; }
    if (!skip) { const char* e = getenv("RACACIT_DS_HAPTIC_SKIP");
                 skip = e ? e : "wep_turret_,wep_krell,wep_pirateturret_,wep_vis_,wep_nef_,wep_thrown_,mrzurkon_hover,"
                                 "loop,idle,flyby,ricochet,equip,emptied,wep_gen_,wep_wrench_whoosh,_vox,vocal,ui_,^cha_,^hca_,"
                                 "zoom_amb,_amb_,tracking,connector,proximity_beep,proximitylatch,supsoakalive"; }
    return racacit_ds_match(name, route) && !racacit_ds_match(name, skip) ? 4 : 0;
}
/* The start returned: the instance holds its SCREAM handle at +0x14 (0 if
 * the sound did not start); SCREAM's globals are the word at r2 - 0x48D8. */
static uint32_t s_ds_snd_globals;
extern "C" void racacit_snd_start_end(void)
{
    if (t_ds_inst && s_ds_snd_globals) ds_player_bind(t_ds_inst, vm_read32(t_ds_inst + 0x14), s_ds_snd_globals);
    t_ds_cat = 0; t_ds_hcat = 0; t_ds_in = 0; t_ds_inst = 0;
}

/* A sound instance stopped (patch-lift (rust/racit-lift) #12: func_006DE478 sets the
 * instance's stopping flag and stops its SCREAM sound, func_006DDC58 stops it
 * at once; r3 = the instance): the controller's copy ends with it. */
static void racacit_hb_remove(uint32_t inst);
extern "C" void racacit_snd_stop_hook(ppu_context* ctx, int tag)
{
    (void)tag;
    racacit_hb_remove((uint32_t)ctx->gpr[3]);
    ds_player_stop((uint32_t)ctx->gpr[3]);
}
/* Weapon-aware DualSense triggers (tools/ps3recomp/libs/input/cellPad.c): the
 * equipped weapon id is the word at 0x00E24E78 (the previous one follows it);
 * a weapon's family comes from its fire sounds' names and is remembered per id
 * (seeded with the ids seen on the test save: 17 the Constructo Bomb Glove,
 * 16 the Constructo Pistol, 5 the Sonic Eruptor). */
extern "C" volatile int g_racacit_ds_pad;
extern "C" void racacit_ds_weapon_profile(int p);
extern "C" void racacit_ds_weapon_shot(void);
extern "C" void racacit_ds_weapon_empty(void);
extern "C" void racacit_ds_weapon_shot_left(void);
enum { DSW_MEDIUM, DSW_LIGHT, DSW_HEAVY, DSW_THROW, DSW_BEAM, DSW_DEPLOY };
static int racacit_dsw_family(const char* n)
{
    static const struct { const char* k; int f; } t[] = {
        { "zurkon", DSW_DEPLOY }, { "groovitron", DSW_DEPLOY }, { "chimp", DSW_DEPLOY }, { "dynamo", DSW_DEPLOY }, { "turret", DSW_DEPLOY },
        { "spiral", DSW_BEAM }, { "beam", DSW_BEAM }, { "torch", DSW_BEAM }, { "flame", DSW_BEAM }, { "cryo", DSW_BEAM },
        { "bomb", DSW_THROW }, { "grenade", DSW_THROW }, { "mine", DSW_THROW }, { "spike", DSW_THROW }, { "tesla", DSW_THROW }, { "throw", DSW_THROW },
        { "shotgun", DSW_HEAVY }, { "eruptor", DSW_HEAVY }, { "sonic", DSW_HEAVY }, { "sub_new", DSW_HEAVY }, { "ryno", DSW_HEAVY }, { "launch", DSW_HEAVY },
        { "cannon", DSW_HEAVY }, { "rift", DSW_HEAVY }, { "magnet", DSW_HEAVY }, { "mag_", DSW_HEAVY },
        { "pistol", DSW_LIGHT }, { "blaster", DSW_LIGHT }, { "combust", DSW_LIGHT }, { "rifle", DSW_LIGHT }, { "striker", DSW_LIGHT },
        { "plasma", DSW_LIGHT }, { "laser", DSW_LIGHT }, { "gun", DSW_LIGHT } };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) if (strstr(n, t[i].k)) return t[i].f;
    return -1;
}
static void racacit_dsw_event(const char* name)
{
    static signed char fam[256];
    static int init = 0; static uint32_t last_id = 0xFFFFFFFFu;
    if (!init) { init = 1; memset(fam, -1, sizeof fam); fam[17] = DSW_THROW; fam[16] = DSW_LIGHT; fam[5] = DSW_HEAVY; }
    const uint32_t id = vm_read32(0x00E24E78u);
    if (id != last_id) { last_id = id; racacit_ds_weapon_profile(id < 256 && fam[id] >= 0 ? fam[id] : DSW_MEDIUM); }
    if (!strncmp(name, "veh_aphelion_fire", 17)) {                  /* the ship: blasters on the fire trigger */
        static int ship = 0; if (!ship) { ship = 1; racacit_ds_weapon_profile(DSW_LIGHT); }
        racacit_ds_weapon_shot(); return; }
    if (!strncmp(name, "veh_aphelion_missile", 20)) return;   /* missiles: L1 since v70 (v52-v69: L2, kicked) */
    if (strncmp(name, "wep_", 4) && strncmp(name, "mag_net_", 8) && strncmp(name, "sub_new_", 8)) return;   /* Mag-Net, Sonic Eruptor */
    if (strstr(name, "gen_emptied")) { racacit_ds_weapon_empty(); return; }
    if (!strncmp(name, "wep_gen_", 8)) return;                    /* equip, ammo and the like */
    static const char* const not_shot[] = { "explode", "impact", "_hit", "hit_", "damage", "death", "_vox", "vocal",
                                            "flyby", "ricochet", "debris", "reload", "pickup", "idle", "upgrade",
                                            "equip", "flying", "projectile", "out_of_ammo", "hover" };
    for (unsigned i = 0; i < sizeof not_shot / sizeof not_shot[0]; i++) if (strstr(name, not_shot[i])) return;
    /* The player's shots only: Mr. Zurkon fires on his own and enemies' guns
     * are wep_* too -- in the owner's v54 log Zurkon's shots kicked R2 and
     * flipped the equipped pistol's profile back and forth (5 <-> 1). A shot
     * counts while fire is held or within 250 ms of a press. */
    static const char* const not_mine[] = { "wep_mrzurkon_fire", "wep_turret_", "wep_krell", "wep_pirateturret_",
                                            "wep_vis_", "wep_nef_", "wep_thrown_" };
    for (unsigned i = 0; i < sizeof not_mine / sizeof not_mine[0]; i++) if (!strncmp(name, not_mine[i], strlen(not_mine[i]))) return;
    { const unsigned long long fp = g_racacit_fire_ms, now = ps3_qpc_us() / 1000ull;
      if (!g_racacit_fire_held && !(fp && now - fp < 250ull)) return; }
    const int f = racacit_dsw_family(name);
    if (f >= 0 && id < 256 && fam[id] != f) { fam[id] = (signed char)f; racacit_ds_weapon_profile(f);
        fprintf(stderr, "[ds-trigger] weapon %u plays %s: profile %d%c", id, name, f, 10); }
    racacit_ds_weapon_shot();
}

extern "C" volatile int g_racacit_ctx_hoverboots;   /* cellPad.c */
static uint32_t s_hb_inst[8]; static volatile long s_hb_mu;
/* One of the hoverboots' running loops (gad_hb_super_new_idle / _moving /
 * _thrusting): only these say Ratchet is on them. Not every gad_hb_ sound:
 * the game plays gad_hb_super_new_end_cro a few ms after EVERY weapon shot
 * (hoverboots or not), and counting it put L2 on the game's R2 (the wrench
 * throw) after each shot -- strafing on L2 kept turning into Ratchet raising
 * his wrench (owner, 0.9.8 v111). */
static int racacit_hb_loop_desc(uint32_t desc)
{
    if (!desc || desc >= 0x40000000u || memcmp(vm_base + desc, "gad_hb_", 7)) return 0;
    char nm[64] = { 0 };
    for (int k = 0; k < 63 && vm_base[desc + k]; k++) nm[k] = (char)vm_base[desc + k];
    return strstr(nm, "_idle") || strstr(nm, "_moving") || strstr(nm, "_thrusting");
}
static void racacit_hb_add(uint32_t inst)
{
    while (__sync_lock_test_and_set(&s_hb_mu, 1)) { }
    int n = 0, have = 0;
    for (int i = 0; i < 8; i++) { if (s_hb_inst[i] == inst) have = 1; }
    if (!have) for (int i = 0; i < 8; i++) if (!s_hb_inst[i]) { s_hb_inst[i] = inst; break; }
    for (int i = 0; i < 8; i++) n += s_hb_inst[i] != 0;
    __sync_lock_release(&s_hb_mu);
    if (!g_racacit_ctx_hoverboots && n) fprintf(stderr, "[cellPad] hoverboots on: L2 boosts%c", 10);
    g_racacit_ctx_hoverboots = n > 0;
}
static void racacit_hb_remove(uint32_t inst)
{
    while (__sync_lock_test_and_set(&s_hb_mu, 1)) { }
    int n = 0;
    for (int i = 0; i < 8; i++) {
        if (s_hb_inst[i] == inst) s_hb_inst[i] = 0;
        if (s_hb_inst[i]) {   /* reused for another sound, or stopped without our hook: gone */
            const uint32_t d = vm_read32(s_hb_inst[i] + 0xC);
            if (!racacit_hb_loop_desc(d) || !vm_read32(s_hb_inst[i] + 0x14)) s_hb_inst[i] = 0;
        }
        n += s_hb_inst[i] != 0;
    }
    __sync_lock_release(&s_hb_mu);
    if (g_racacit_ctx_hoverboots && !n) fprintf(stderr, "[cellPad] hoverboots off: L2 strafes%c", 10);
    g_racacit_ctx_hoverboots = n > 0;
}
extern "C" void racacit_snd_play_hook(ppu_context* ctx, int tag)
{
    const int ds_on = ds_player_enabled();
    if (tag == 2 && !ds_on && g_racacit_ds_pad) {        /* triggers only (no speaker): just the weapon events */
        const uint32_t inst = (uint32_t)ctx->gpr[3], desc = vm_read32(inst + 0xC);
        char name[64] = { 0 };
        if (desc && desc < 0x40000000u)
            for (int k = 0; k < 63 && vm_base[desc + k]; k++) name[k] = (char)vm_base[desc + k];
        racacit_dsw_event(name);
    }
    /* Hoverboots on (v72): their loops (gad_hb_super_new_idle / _moving /
     * _thrusting) play for as long as they are, so the instances of gad_hb_*
     * sounds alive say so -- cellPad.c then lets L2 boost (the game's R2;
     * "hoverboot l2", owner). Ended in racacit_snd_stop_hook. */
    if (tag == 2) {
        const uint32_t inst = (uint32_t)ctx->gpr[3], desc = vm_read32(inst + 0xC);
        if (racacit_hb_loop_desc(desc)) racacit_hb_add(inst);
        else if (g_racacit_ctx_hoverboots) racacit_hb_remove(0);   /* re-check the ones held */
    }
    /* RACACIT_FRAMELOG_ON_SOUND=<substring> (test hook): a sound with that in
     * its name arms the draw engine's frame log (RSX_ENG_FRAMELOG_GATE) --
     * the frames of an effect that comes with a sound, logged as it plays. */
    { static const char* fs = (const char*)1; static const char* gate;
      if (fs == (const char*)1) { fs = getenv("RACACIT_FRAMELOG_ON_SOUND"); gate = getenv("RSX_ENG_FRAMELOG_GATE"); }
      if (tag == 2 && fs && gate) {
          const uint32_t desc = vm_read32((uint32_t)ctx->gpr[3] + 0xC);
          char nm[64] = { 0 };
          if (desc && desc < 0x40000000u) for (int k = 0; k < 63 && vm_base[desc + k]; k++) nm[k] = (char)vm_base[desc + k];
          if (strstr(nm, fs)) { FILE* g = fopen(gate, "wb"); if (g) fclose(g);
                                fprintf(stderr, "[framelog] armed by sound %s%c", nm, 10); }
      } }
    if (tag == 2 && ds_on) {                             /* instance start: classify by name */
        const uint32_t inst = (uint32_t)ctx->gpr[3], desc = vm_read32(inst + 0xC);
        char name[64] = { 0 };
        if (desc && desc < 0x40000000u)
            for (int k = 0; k < 63 && vm_base[desc + k]; k++) name[k] = (char)vm_base[desc + k];
        t_ds_in = 1; t_ds_inst = inst;
        if (!s_ds_snd_globals) s_ds_snd_globals = vm_read32((uint32_t)ctx->gpr[2] - 0x48D8u);
        t_ds_cat = name[0] ? racacit_ds_classify(name) : 0;
        t_ds_hcat = name[0] ? racacit_ds_haptic(name) : 0;
        if (t_ds_cat || t_ds_hcat) { strncpy(t_ds_name, name, sizeof t_ds_name - 1); t_ds_name[sizeof t_ds_name - 1] = 0; }
        if (t_ds_cat) t_ds_lvl = racacit_ds_level(name);
        {   /* What each gun plays: every sound (but characters' cha_*) that
             * starts within 60 ms of a fire press -- a shot starts within ~10 --
             * once per (equipped weapon, name): a gun whose shots never reach
             * the controller shows up as "stays on the TV". */
            const unsigned long long f = g_racacit_fire_ms, now = ps3_qpc_us() / 1000ull;
            if (f && now - f < 60ull && name[0] && strncmp(name, "amb_", 4) && strncmp(name, "ui_", 3) && strncmp(name, "cha_", 4)) {
                const uint32_t wid = vm_read32(0x00E24E78u);
                static uint32_t said[256]; static unsigned ns; static volatile long mg;
                uint32_t h = wid * 2654435761u; for (const char* q = name; *q; q++) h = h * 31u + (uint8_t)*q;
                while (__sync_lock_test_and_set(&mg, 1)) { }
                int seen = 0; for (unsigned k = 0; k < ns; k++) if (said[k] == h) { seen = 1; break; }
                if (!seen && ns < 256) said[ns++] = h;
                __sync_lock_release(&mg);
                if (!seen && ns < 256)
                    fprintf(stderr, "[ds-gun] weapon %u: %s %llu ms after fire -> %s%c", wid, name, now - f,
                            t_ds_cat ? "controller" : "stays on the TV", 10);
            }
        }
        if (g_racacit_ds_pad) racacit_dsw_event(name);
        if (t_ds_cat) { const size_t L = strlen(name);          /* a streamed sound: its stream's data is read next */
            if ((L > 7 && !strcmp(name + L - 7, "_stream")) || (L > 11 && !strcmp(name + L - 11, "inf_ab_loop")))   /* the Groovitron's tracks (v61) */
                racacit_ds_stream_expect(inst, t_ds_lvl, name); }
        { static int names = -1; if (names < 0) { const char* e = getenv("RACACIT_DS_NAMES"); names = e && *e == '1'; }
          if (names) {                                   /* every distinct sound once (choosing routes) */
              static uint32_t seen[4096]; static unsigned ns; static volatile long mn;
              uint32_t h = 2166136261u; for (const char* q = name; *q; q++) h = (h ^ (uint8_t)*q) * 16777619u;
              while (__sync_lock_test_and_set(&mn, 1)) { }
              int dup = 0; for (unsigned k = 0; k < ns; k++) if (seen[k] == h) { dup = 1; break; }
              if (!dup && ns < 4096) seen[ns++] = h;
              __sync_lock_release(&mn);
              if (!dup) fprintf(stderr, "[ds-name] %s%s%c", name, t_ds_cat ? "  (routed)" : "", 10);
          } }
        if (!strncmp(name, "wep_", 4) || !strncmp(name, "mag_net_", 8) || !strncmp(name, "sub_new_", 8)) {   /* which weapon makes which sounds */
            const uint32_t wid = vm_read32(0x00E24E78u);   /* equipped weapon id (A Crack in Time) */
            static uint32_t said[512]; static unsigned ns; static volatile long mw;
            uint32_t h = wid * 2654435761u; for (const char* q = name; *q; q++) h = h * 31u + (uint8_t)*q;
            while (__sync_lock_test_and_set(&mw, 1)) { }
            int seen = 0; for (unsigned k = 0; k < ns; k++) if (said[k] == h) { seen = 1; break; }
            if (!seen && ns < 512) said[ns++] = h;
            __sync_lock_release(&mw);
            if (!seen) fprintf(stderr, "[ds-weapon] equipped %u: %s%c", wid, name, 10);
        }
        if (t_ds_cat) {
            static char said[256][40]; static unsigned nsaid; static volatile long mu;
            while (__sync_lock_test_and_set(&mu, 1)) { }
            int seen = 0;
            for (unsigned k = 0; k < nsaid; k++) if (!strncmp(said[k], name, 39)) { seen = 1; break; }
            if (!seen && nsaid < 256) { strncpy(said[nsaid], name, 39); said[nsaid][39] = 0; nsaid++;
                fprintf(stderr, "[ds-route] %s -> controller speaker%c", name, 10); }
            __sync_lock_release(&mu);
        }
    }
    /* SCREAM start (func_00979CF0: r3 bank, r4 sound) inside a routed
     * instance's start: the controller plays that sound itself. */
    if (tag == 3 && ds_on && t_ds_in && (t_ds_cat || t_ds_hcat))
        ds_player_scream((uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4], t_ds_cat ? t_ds_lvl : 0.0f, t_ds_hcat ? 0.5f : 0.0f,
                         t_ds_inst, t_ds_name);
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_SND_TRACE"); on = e && *e == '1'; }
    if (!on) return;
    if (tag == 2) {   /* sound instance start: dump the instance and its spec once per (index, spec) */
        const uint32_t inst = (uint32_t)ctx->gpr[3], spec = vm_read32(inst + 0x8);
        const int idx = (int16_t)(vm_read32(inst + 0x4) & 0xFFFF);
        static uint32_t seen[2048]; static unsigned nseen; static volatile long mu2;
        const uint32_t key = (spec << 12) ^ (uint32_t)(idx & 0xFFF);
        while (__sync_lock_test_and_set(&mu2, 1)) { }
        int dup = 0; for (unsigned k = 0; k < nseen; k++) if (seen[k] == key) { dup = 1; break; }
        if (!dup && nseen < 2048) seen[nseen++] = key;
        __sync_lock_release(&mu2);
        if (dup) return;
        uint32_t chn[6]; racacit_guest_chain(ctx, chn, 6);
        fprintf(stderr, "[snd-inst] flip %u idx=%d inst=%08X spec=%08X chain %06X<%06X<%06X<%06X<%06X<%06X |", cellGcm_flip_request_count(),
                idx, inst, spec, chn[0], chn[1], chn[2], chn[3], chn[4], chn[5]);
        for (uint32_t o = 0; o < 0x60; o += 4) fprintf(stderr, " %08X", vm_read32(inst + o));
        fprintf(stderr, " | spec");
        for (uint32_t o = 0; o < 0xA0; o += 4) fprintf(stderr, " %08X", vm_read32(spec + o));
        fputc(10, stderr);
        return;
    }
    struct Ent { uint32_t tag, a4, c0, c1, c2, n; };
    static Ent tab[2048]; static unsigned ntab; static volatile long mu; static unsigned long long t_last;
    uint32_t ch[7];
    ch[0] = (uint32_t)ctx->lr;
    racacit_guest_chain(ctx, ch + 1, 6);
    const uint32_t a4 = (uint32_t)ctx->gpr[4];
    while (__sync_lock_test_and_set(&mu, 1)) { }
    unsigned i = 0;
    for (; i < ntab; i++)
        if (tab[i].tag == (uint32_t)tag && tab[i].a4 == a4 && tab[i].c0 == ch[0] && tab[i].c1 == ch[1] && tab[i].c2 == ch[2]) break;
    if (i == ntab && ntab < 2048) {
        tab[ntab++] = { (uint32_t)tag, a4, ch[0], ch[1], ch[2], 0 };
        fprintf(stderr, "[snd-new] flip %u t%d r3=%08X r4=%08X r5=%08X r6=%08X r7=%08X chain %06X<%06X<%06X<%06X<%06X<%06X<%06X%c",
                cellGcm_flip_request_count(), tag, (uint32_t)ctx->gpr[3], a4, (uint32_t)ctx->gpr[5],
                (uint32_t)ctx->gpr[6], (uint32_t)ctx->gpr[7], ch[0], ch[1], ch[2], ch[3], ch[4], ch[5], ch[6], 10);
    }
    if (i < ntab) tab[i].n++;
    const unsigned long long now = ps3_qpc_us() / 1000;
    if (!t_last) t_last = now;
    if (now - t_last >= 5000) {
        t_last = now;
        fprintf(stderr, "[snd-top] flip %u:", cellGcm_flip_request_count());
        for (int k = 0; k < 16; k++) {
            unsigned b = ntab;
            for (unsigned q = 0; q < ntab; q++) if (tab[q].n && (b == ntab || tab[q].n > tab[b].n)) b = q;
            if (b == ntab) break;
            fprintf(stderr, " t%u/%08X/%06X<%06X x%u", tab[b].tag, tab[b].a4, tab[b].c0, tab[b].c1, tab[b].n);
            tab[b].n = 0;
        }
        for (unsigned q = 0; q < ntab; q++) tab[q].n = 0;
        fputc(10, stderr);
    }
    __sync_lock_release(&mu);
}

// Disc-only 1.20 fixes begin. (prepare-game-host in rust/racit-lift drops them from the update 1.20 build: 1.20 has them natively.)
/* ---------------------------------------------------------------------------
 * Update 1.20's hero part masks in the disc build
 *
 * func_004C46FC builds the 64-bit part masks (+0x118) of the hero's model
 * and of the companion model func_00330774 returns, from the appearance
 * globals func_004C3C44 unpacked (r2 - 0x5500 -> -0x7FFC): +0xF4 armor style
 * (0..4, also +0x170), +0xF8 skin (1..7, 0 none), +0xFC group (0..2) and its
 * three row choices at +0xD0 + group * 0xC. Update 1.20 (its function at 4C4D9C, not a disc address)
 * changed what that produces:
 *  - skin 7 adds bit 2 to its skin bits and takes reduced armor parts
 *    (style 1 and 0: 0x2A8, 2: 0x20A8, 3: 0x220A8, 4: 0x2220A8), all with the
 *    head test (the hero's +0x2000000 / +2 by func_0061D018);
 *  - armor style 3 no longer takes the head test;
 *  - group 1: row 3's columns give 0x200/0x400/0x800 (the disc swapped the
 *    last two);
 *  - groups 0 and 2: row 2's columns 1 and 2 swap, and an unset row (3) adds
 *    no part (the disc read the byte after the row's three).
 * patch-lift calls this where func_004C46FC's mask paths meet
 * (loc_004C4C68) and it writes both masks as 1.20 would; the rows' bound (4
 * in 1.20, 3 on the disc) and func_004C3C44's default are patched in place.
 * Everything here is a disc 1.00 address: only that lift calls it.
 * -----------------------------------------------------------------------*/
extern "C" uint64_t vm_read64(uint64_t a);
static inline uint64_t racacit_bit64(uint32_t b) { return (b & 64u) ? 0 : (1ull << (b & 63u)); }
extern "C" void racacit_u120_part_masks(ppu_context* ctx)
{
    const uint32_t toc = (uint32_t)ctx->gpr[2];
    const uint32_t tb = vm_read32(toc - 0x5500u);
    const uint32_t G = vm_read32(tb - 0x7FFCu);
    const uint32_t H = vm_read32((uint32_t)ctx->gpr[27] + 0x14u);
    const uint32_t style = vm_read32(G + 0xF4u), skin = vm_read32(G + 0xF8u), group = vm_read32(G + 0xFCu);
    const uint32_t rows = G + 0xD0u + group * 0xCu;
    /* func_0061D018: 1 when the word at (r2 - 0x5088 -> -0x8000) + 4 is 0 */
    const int32_t hw = (int32_t)vm_read32(vm_read32(vm_read32(toc - 0x5088u) - 0x8000u) + 4u);
    const int head = hw == 0;

    uint64_t m;
    bool direct = false, full = true;
    uint64_t sk = 0;
    switch (skin) {
    case 1: sk = 0x2000000000000000ull; break;
    case 2: m = 0x8000000000000000ull; direct = true; break;
    case 3: m = 0x1000000000000000ull; direct = true; break;
    case 4: m = 0x0800000000000000ull | (head ? 0x2000000ull : 2ull) | 1ull; direct = true; break;
    case 5: m = 0x4000000000000000ull; direct = true; break;
    case 6: m = 0x80000000ull; direct = true; break;
    case 7: sk = 0x0000002000000004ull; full = false; break;
    default: break;
    }
    if (!direct) {
        bool test = true, one = true;
        switch ((int32_t)style) {
        case 2: m = sk | (full ? 0x121A8u : 0x20A8u); break;
        case 3: m = sk | (full ? 0x1321A8u : 0x220A8u); test = !full; break;
        case 4: m = sk | (full ? 0x12321A8u : 0x2220A8u); test = one = !full; break;
        case 1: m = sk | (full ? 0x3A8u : 0x2A8u); break;
        default: m = sk | (full ? 0x2ACu : 0x2A8u); break;
        }
        if (test) m |= head ? 0x2000000ull : 2ull;
        if (one) m |= 1ull;
        m |= 0x40ull;   /* +0x170 (the style) is the same in both versions: left as written */
    }
    vm_write64(H + 0x118u, m);

    const uint32_t r0 = vm_read32(rows), r1 = vm_read32(rows + 4u), r2 = vm_read32(rows + 8u);
    if (group == 1) {
        m |= 0x100ull << 32;
        if (r2 == 0) m |= 0x200ull << 32;
        else if (r2 == 1) m |= 0x400ull << 32;
        else if (r2 == 2) m |= 0x800ull << 32;
        m |= racacit_bit64(44u + (r1 + 2u) % 3u);
        vm_write64(H + 0x118u, m);
    } else if (group == 0 || group == 2) {
        /* func_00330774(group): the model the group's choices go on */
        const uint32_t mb = vm_read32(toc - 0x6F60u);
        const uint32_t idx = vm_read32(vm_read32(mb - 0x8000u) + group * 4u + 4u);
        const uint32_t mt = vm_read32(mb - 0x7FFCu);
        if (idx >= vm_read32(mt + 0x18u)) return;
        const uint32_t P = vm_read32(mt) + idx * 0x180u;
        const uint32_t t = vm_read32(vm_read32(P + 0x54u) + 0x94u);
        const uint32_t T = vm_read32(tb - 0x7FCCu);
        const uint32_t a0 = vm_read32(T + group * 12u), a1 = vm_read32(T + group * 12u + 4u),
                       a2 = vm_read32(T + group * 12u + 8u), none = vm_read32(T + 0x24u + group * 4u);
        uint64_t pm = racacit_bit64(vm_read8(t + a0 + r0)) | 1ull;
        if (r1 == 0) pm |= racacit_bit64(vm_read8(t + a1));
        else if (r1 == 1) pm |= racacit_bit64(vm_read8(t + a1 + 2u));
        else if (r1 == 2) pm |= racacit_bit64(vm_read8(t + a1 + 1u));
        if ((int32_t)r2 != (int32_t)none) pm |= racacit_bit64(vm_read8(t + a2 + r2));
        vm_write64(P + 0x118u, pm);
    }
}

/* ---------------------------------------------------------------------------
 * Update 1.20's level heap budget in the disc build (patch_lift step 21).
 * func_0032C7A4, the level loader, extends the level pool so a level gets at
 * least a fixed budget past its image: 0x740000 on the disc for every level.
 * Update 1.20 (func_0032C800) raised it to 0x820000, and to 0x8A0000 on the
 * five space sectors (levels 3, 6, 10, 15 and 18). The current level is the
 * read func_00299EB4 makes through the TOC.
 * -------------------------------------------------------------------------*/
extern "C" uint32_t racacit_u120_level_budget(ppu_context* ctx)
{
    const uint32_t t = vm_read32(ctx->gpr[2] - 0x72C8);
    switch (vm_read32(vm_read32(t - 0x7FFC))) {
    case 3: case 6: case 10: case 15: case 18: return 0x8A0000u;
    default: return 0x820000u;
    }
}

/* ---------------------------------------------------------------------------
 * Update 1.20's space-mission bits resync in the disc build. Five bits at
 * G+0x13D94 (func_002252A4 ORs one in; at 0x1F it unlocks entry 0x1E of the
 * trophy-style table through func_0029DB40) are set on the disc only by a
 * level-script command, so a save that finished those missions without the
 * script setting a bit could never complete the mask. Update 1.20's
 * func_0047B7E8 (an init method) re-derives two of them from saved mission
 * flags, read through the game's named-flag lookup (disc func_00245AB4):
 *   ss4_mission_convoy_completed                     -> bit 8
 *   ss1_mission_radioactive_space_completed and
 *   ss1_mission_tow_complete                         -> bit 1
 * Called at the disc function's return; the flag names (absent from the disc
 * executable) sit below the guest stack pointer during the calls, and every
 * register is put back after them. RACACIT_U120_BITS_LOG=1 logs each run.
 * -------------------------------------------------------------------------*/
void func_00245AB4(ppu_context* ctx);   /* named flag -> r3 (byte) */
void func_002252A4(ppu_context* ctx);   /* G+0x13D94 |= r3 */
extern "C" void racacit_u120_space_bits(ppu_context* ctx)
{
    uint64_t gpr[32], lr = ctx->lr, ctr = ctx->ctr; double fpr[32]; u128 vr[32];
    const uint32_t cr = ctx->cr, xer = ctx->xer, fpscr = ctx->fpscr, vscr = ctx->vscr;
    memcpy(gpr, ctx->gpr, sizeof gpr); memcpy(fpr, ctx->fpr, sizeof fpr); memcpy(vr, ctx->vr, sizeof vr);
    const uint32_t sp = (uint32_t)ctx->gpr[1], nsp = (sp - 0x400u) & ~15u, data = nsp + 0x100u;
    vm_write32(nsp, 0); vm_write32(nsp + 4u, sp);   /* back chain */
    auto flag = [&](const char* name) -> int {
        uint32_t i = 0;
        for (; name[i]; i++) vm_write8(data + i, (uint8_t)name[i]);
        vm_write8(data + i, 0);
        ctx->gpr[1] = nsp; ctx->gpr[2] = gpr[2]; ctx->gpr[3] = data; ctx->gpr[4] = 0; ctx->lr = 0x0047B828u;
        func_00245AB4(ctx); racacit_guest_drain(ctx);
        return (ctx->gpr[3] & 0xFFu) != 0;
    };
    auto set_bit = [&](uint32_t bit) {
        ctx->gpr[1] = nsp; ctx->gpr[2] = gpr[2]; ctx->gpr[3] = bit; ctx->lr = 0x0047B828u;
        func_002252A4(ctx); racacit_guest_drain(ctx);
    };
    const int convoy = flag("ss4_mission_convoy_completed");
    if (convoy) set_bit(8u);
    const int radio = flag("ss1_mission_radioactive_space_completed");
    const int tow = radio ? flag("ss1_mission_tow_complete") : 0;
    if (radio && tow) set_bit(1u);
    static int log = -1;
    if (log < 0) log = getenv("RACACIT_U120_BITS_LOG") ? 1 : 0;
    if (log) {
        const uint32_t g = vm_read32(vm_read32((uint32_t)gpr[2] - 0x7300u) - 0x7FD4u);
        fprintf(stderr, "[u120-bits] convoy %d radioactive %d tow %d -> mask 0x%02X%c",
                convoy, radio, tow, vm_read8(g + 0x13D94u), 10);
    }
    memcpy(ctx->gpr, gpr, sizeof gpr); memcpy(ctx->fpr, fpr, sizeof fpr); memcpy(ctx->vr, vr, sizeof vr);
    ctx->cr = cr; ctx->lr = lr; ctx->ctr = ctr; ctx->xer = xer; ctx->fpscr = fpscr; ctx->vscr = vscr;
}
// Disc-only 1.20 fixes end.

/* ---------------------------------------------------------------------------
 * Frame-rate unlock, step 1: the game clock (patch_lift step 27).
 *
 * The engine steps by real elapsed time: Clock_Tick (func_0066A424, r3 =
 * the clock at 0xF70D00) advances its timers by the timebase delta, clamped
 * to [min_dt, max_dt] (clock+0x04 / +0x08). Every level load (func_0032AD18)
 * sets min_dt to 1/60 s, so above 60 FPS each frame would still advance
 * 1/60 s of game time and the game would run fast. The frame end also sleeps
 * until 0.9 * min_dt has passed (a 66.7 FPS cap in the sync modes gameplay
 * uses).
 *
 * RACACIT_FPS_CAP=<fps> above 60 lowers min_dt to 1/(2*cap) at every tick,
 * which also undoes the level-load reset and shortens that sleep. Unset or
 * <= 60, nothing changes. RACACIT_CLOCK_LOG=1 (or a cap) logs game time and
 * real time against wall time every 5 s: both must stay 1.000.
 * -------------------------------------------------------------------------*/
/* Frame-rate unlock: a frame counter at 60 per second of unpaused time for
 * the code that counts frames as time (docs/design/frame-unlock-audit.md
 * section 2.A). clock+0xD0 counts ticks with dt != 0; v60 advances by the
 * unscaled dt (clock+0x44) of each such tick in 1/60 s steps, seeded from
 * clock+0xD0, so at 60 FPS the two move together. racacit_frame60_at(base)
 * is that counter when `base` is the game clock and a cap above 60 is set,
 * otherwise the plain load it replaces. */
static uint32_t s_f60_clk, s_f60_last, s_f60_v; static float s_f60_acc; static int s_f60_seeded, s_f60_new = 1;
static int racacit_fps_cap(void) { static int c = -1; if (c < 0) { const char* e = getenv("RACACIT_FPS_CAP"); c = e ? atoi(e) : 0; } return c; }
static void racacit_frame60_tick(uint32_t clk)
{
    s_f60_clk = clk;
    const uint32_t d0 = vm_read32(clk + 0xD0u);
    if (!s_f60_seeded) { s_f60_v = s_f60_last = d0; s_f60_seeded = 1; return; }
    if (d0 < s_f60_last) { s_f60_v = s_f60_last = d0; s_f60_acc = 0.0f; return; }   /* Clock_Init reset it (level load): follow */
    if (d0 == s_f60_last) return;                 /* paused: the real counter did not move either */
    s_f60_last = d0;
    s_f60_acc += racacit_rdf(clk + 0x44u);        /* the previous tick's unscaled dt */
    const uint32_t before = s_f60_v;
    while (s_f60_acc >= 1.0f / 60.0f) { s_f60_v++; s_f60_acc -= 1.0f / 60.0f; }
    s_f60_new = s_f60_v != before;
}
/* "Every N frames" gates (audit section 2.B): 1 on frames where the 60 Hz
 * counter advanced, so a gate fires at most once per 1/60 s of game time;
 * always 1 without a cap above 60. */
static unsigned long long s_g60_calls, s_g60_pass;
extern "C" int racacit_new60(void)
{
    const int r = racacit_fps_cap() <= 60 || s_f60_new;
    s_g60_calls++; s_g60_pass += (unsigned)r;
    return r;
}
extern "C" uint32_t racacit_frame60_at(uint32_t base)
{
    if (racacit_fps_cap() <= 60 || base != s_f60_clk || !s_f60_seeded) return vm_read32(base + 0xD0u);
    static unsigned long long n; static unsigned long long t0;
    if (getenv("RACACIT_CLOCK_LOG")) {
        n++;
        const unsigned long long w = (unsigned long long)std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (!t0) t0 = w;
        if (w - t0 >= 5) { fprintf(stderr, "[frame60] v60 %u real %u, %llu reads, gates %llu due / %llu fired in 5 s%c", s_f60_v, vm_read32(base + 0xD0u), n, s_g60_calls, s_g60_pass, 10); t0 = w; n = 0; s_g60_calls = s_g60_pass = 0; }
    }
    return s_f60_v;
}

extern "C" void racacit_clock_tick(ppu_context* ctx)
{
    static int cap = -1;
    if (cap < 0) { const char* e = getenv("RACACIT_FPS_CAP"); cap = e ? atoi(e) : 0; }
    static int log = -1;
    if (log < 0) log = (cap > 60 || (cap > 0 && cap < 60) || getenv("RACACIT_CLOCK_LOG")) ? 1 : 0;
    const uint32_t clk = (uint32_t)ctx->gpr[3];
    racacit_frame60_tick(clk);
    if (cap > 60) {
        const float want = 1.0f / (2.0f * (float)cap);
        if (racacit_rdf(clk + 0x04u) > want) racacit_wrf(clk + 0x04u, want);
    }
    if (!log) return;
    static unsigned long long w0; static float r0, g0; static uint32_t n0;
    const unsigned long long w = (unsigned long long)std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const float r = racacit_rdf(clk + 0x24u), g = racacit_rdf(clk + 0x84u);
    const uint32_t n = vm_read32(clk + 0xD0u);
    if (!w0) { w0 = w; r0 = r; g0 = g; n0 = n; return; }
    if (w - w0 < 5000000ull) return;
    const double dw = (double)(w - w0) / 1e6;
    fprintf(stderr, "[clock] 5 s: real %.3f game %.3f (x wall), %.1f ticked frames/s, min_dt %.5f max_dt %.4f mode %u%c",
            (r - r0) / dw, (g - g0) / dw, (double)(n - n0) / dw, racacit_rdf(clk + 0x04u), racacit_rdf(clk + 0x08u),
            vm_read32(clk), 10);
    w0 = w; r0 = r; g0 = g; n0 = n;
}

/* ---------------------------------------------------------------------------
 * Frame-rate unlock, step 3: the CPU frame limiter func_005C4C00 (1.20
 * func_005C54A0). It waits until a timebase deadline at display+0x2D8
 * (display = TOC-0x5120 -> -0x7FF8 on both versions), then advances it by
 * f1 x display+0x20 (the refresh period, 1/59.94 s), or restarts it from now
 * if the frame was late; display+0x2E0 keeps the slack. With RACACIT_FPS_CAP
 * above 60 this replaces it at its head with the same logic at a 1/cap period
 * (f1 keeps half-rate states at half rate) and a host sleep instead of the
 * game's 50 us polls. A cap under 60 (RACACIT_FPS_CAP=30, the launcher's
 * steady-30 option, 2026-11-23) runs the same logic with a period of at least
 * 1/cap (game time is unaffected: the clock's max_dt is 0.08 s, RACACIT_CLOCK_LOG).
 * Returns 0 (run the original) otherwise. On both the disc and update 1.20, like the rest of
 * the unlock (1.20 gets this hook from versions/BCUS98124-1.20-hooks.json, func_005C54A0).
 * -------------------------------------------------------------------------*/
#include <thread>
extern "C" uint64_t ppu_timebase_now(void);
static uint64_t racacit_rd64(uint32_t ea) { return ((uint64_t)vm_read32(ea) << 32) | vm_read32(ea + 4u); }
static void racacit_wr64(uint32_t ea, uint64_t v) { vm_write32(ea, (uint32_t)(v >> 32)); vm_write32(ea + 4u, (uint32_t)v); }
/* 0.2.0.36, Android: an even 40 fps below 60 on a 120 Hz screen (RACACIT_CADENCE=40; 0 = off, the default since 0.3:
 * frames go when ready as before). Measured 2026-12-03 at the owner's SAVE_2 view (~40 fps, SurfaceFlinger's
 * display times, out/thor_ab_20261108/judder_capture.sh): the game presents every ~24.5 ms and steps its clock
 * by real time, but each frame lands on 2, 3 or 4 refreshes of a 120 Hz screen (71% 3s, frame to frame the time
 * on screen changes for 24% of frames; at 60 Hz 1,2,1,2 -- 69%), so the motion a frame carries is shown for
 * 17, 25 or 33 ms: the stutter the owner sees below 60 that the PS3 does not show (its flips and clock both sit
 * on the TV's vblanks). When the frames average slower than 18 ms (under ~55 fps) this hook holds each frame to
 * 25 ms from the last -- 3 refreshes exactly; the game's Clock_Tick then steps 25 ms too -- and rsx_be_proxy.c
 * paces the presents to the same 25 ms. Back to the game's own 60 once 45 frames in a row took under 14.5 ms.
 * Frames slower than 25 ms are never held (the deadline restarts from now). Only while the screen runs at
 * 110-130 Hz (g_racacit_display_hz, from RecompActivity): at 60 Hz 25 ms frames would alternate 1 and 2. */
#if defined(__ANDROID__)
extern "C" volatile float g_racacit_display_hz;   /* android_companion.cpp */
extern "C" { volatile int g_racacit_cadence40 = 0; }   /* 1 while holding: rsx_be_proxy.c px_pace_present */
static int racacit_cadence40(ppu_context* ctx)
{
    static int mode = -1;
    if (mode < 0) { const char* e = getenv("RACACIT_CADENCE"); mode = e && *e ? atoi(e) : 0; }
    if (mode != 40) return 0;
    const uint64_t tb_hz = 79800000ull;
    const uint64_t now = ppu_timebase_now();
    static uint64_t s_entry, s_exit, s_log_tb; static double s_ema_ms; static int s_on, s_calm; static unsigned s_quiet;
    const double frame_ms = s_entry ? (double)(now - s_entry) * 1000.0 / (double)tb_hz : 0.0;   /* entry to entry, waits included */
    const double work_ms = s_exit ? (double)(now - s_exit) * 1000.0 / (double)tb_hz : 0.0;     /* since this hook's own hold */
    s_entry = now;
    auto say = [&](const char* what) {   /* a line a switch, at most one every 2 s (the rest counted) */
        if (now - s_log_tb >= 2ull * tb_hz) {
            fprintf(stderr, "[cadence] even 40 fps %s (frames averaging %.1f ms, screen %.0f Hz)%s%c", what, s_ema_ms,
                    (double)g_racacit_display_hz, s_quiet ? " (+ switches not logged)" : "", 10);
            s_log_tb = now; s_quiet = 0;
        } else s_quiet++;
    };
    const float hz = g_racacit_display_hz;
    if (!(hz > 110.0f && hz < 130.0f)) {
        if (s_on) { s_on = 0; g_racacit_cadence40 = 0; say("off: the screen is not at 120 Hz"); }
        s_exit = 0; return 0;
    }
    /* What the game runs at: in 60 mode the game's limiter waits to 1/60 at most, so entry to entry is
     * max(work, 16.7); held at 40 the frame's own work. A load's long frame (> 200 ms) is left out. */
    const double sample = s_on ? work_ms : frame_ms;
    if (sample > 0.0 && sample < 200.0) s_ema_ms = s_ema_ms > 0.0 ? s_ema_ms + (sample - s_ema_ms) / 16.0 : sample;
    if (!s_on) {
        if (s_ema_ms > 18.0) { s_on = 1; s_calm = 0; s_exit = 0; say("on"); }
    } else if (work_ms > 0.0 && work_ms < 14.5) {
        if (++s_calm >= 45) { s_on = 0; s_ema_ms = work_ms; say("off: 60 is held again"); }
    } else s_calm = 0;
    g_racacit_cadence40 = s_on;
    if (!s_on) { s_exit = 0; return 0; }
    /* 25 ms from the last (the game's own f1 refresh periods when longer: its half-rate states), the game's
     * deadline at display+0x2D8 and slack at +0x2E0 as the original keeps them. */
    const uint32_t disp = vm_read32(vm_read32((uint32_t)ctx->gpr[2] - 0x5120u) - 0x7FF8u);
    double secs = ctx->fpr[1] / 59.94;
    if (secs < 1.0 / 40.0) secs = 1.0 / 40.0;
    const uint64_t period = (uint64_t)(secs * (double)tb_hz);
    uint64_t t = now, dl = racacit_rd64(disp + 0x2D8u);
    if (dl > t && dl - t <= period) {
        racacit_wr64(disp + 0x2E0u, dl - t);
        while (t < dl) {
            const uint64_t left_us = (dl - t) * 1000000ull / tb_hz;
            if (left_us > 200) std::this_thread::sleep_for(std::chrono::microseconds(left_us - 100));
            t = ppu_timebase_now();
        }
        dl += period;
    } else {   /* late (or a deadline from another cadence): start a new schedule from now */
        racacit_wr64(disp + 0x2E0u, 0);
        dl = t + period;
    }
    racacit_wr64(disp + 0x2D8u, dl);
    s_exit = ppu_timebase_now();
    return 1;
}
#endif

#if defined(__ANDROID__)
/* 0.2.0.39: each frame's WORK for Android's performance hints (android_companion.cpp hint_tick): the main thread's
 * time from one frame-limiter entry to the next, less the wait that limiter did (its deadline at display+0x2D8 minus
 * the time it was entered: the game's own wait at 60, the even-40 hold at 40). hint_tick reported the flip-to-flip
 * time instead -- the waits counted as work -- against a fixed 16.7 ms target, so wherever the game had time to spare
 * Android was told every frame that it was late and kept the 10 hinted threads' clocks up: heat for nothing. The
 * target follows the cadence (g_racacit_frame_target_us: 16667 at 60, 25000 while the even 40 holds). */
extern "C" { volatile unsigned g_racacit_frame_work_us = 0; volatile unsigned g_racacit_frame_target_us = 16667; }
static void racacit_frame_work(ppu_context* ctx)
{
    static uint64_t s_last_entry, s_last_wait;
    const uint64_t tb_hz = 79800000ull, now = ppu_timebase_now();
    const uint32_t disp = vm_read32(vm_read32((uint32_t)ctx->gpr[2] - 0x5120u) - 0x7FF8u);
    const uint64_t dl = racacit_rd64(disp + 0x2D8u);
    const uint64_t wait = dl > now && dl - now < tb_hz / 10u ? dl - now : 0;
    if (s_last_entry && now > s_last_entry && now - s_last_entry < tb_hz) {
        const uint64_t frame = now - s_last_entry, work = frame > s_last_wait ? frame - s_last_wait : 0;
        g_racacit_frame_work_us = (unsigned)(work * 1000000ull / tb_hz);
    }
    s_last_entry = now; s_last_wait = wait;
}
#endif

#if defined(__ANDROID__)
/* 0.2.0.43: the temperature limit's cadence (game/thermal_gov.cpp, RACACIT_TEMP_LIMIT): when the device nears its
 * limit after the clock ceiling, the game is held to an even lower frame rate -- 40, 30, 24 or 20 fps on a 120 Hz
 * screen (3-6 refreshes a frame), 30 or 20 at 60 Hz -- the same way as the even 40: each frame from the last by the
 * period, the game's deadline at display+0x2D8 and slack at +0x2E0 kept as the original keeps them, a host sleep
 * for the wait (the thread sleeping is the heat saved). Its game clock steps the real time (max_dt 0.08 s, so 20 fps
 * plays at full speed). rsx_be_proxy.c paces the presents to the same period (g_racacit_thermal_period_us). */
extern "C" { extern volatile int g_racacit_thermal_fps; }
static int racacit_thermal_hold(ppu_context* ctx, int fps)
{
    const uint64_t tb_hz = 79800000ull;
    const uint32_t disp = vm_read32(vm_read32((uint32_t)ctx->gpr[2] - 0x5120u) - 0x7FF8u);
    double secs = ctx->fpr[1] / 59.94;
    if (secs < 1.0 / (double)fps) secs = 1.0 / (double)fps;
    const uint64_t period = (uint64_t)(secs * (double)tb_hz);
    uint64_t t = ppu_timebase_now(), dl = racacit_rd64(disp + 0x2D8u);
    if (dl > t && dl - t <= period) {
        racacit_wr64(disp + 0x2E0u, dl - t);
        while (t < dl) {
            const uint64_t left_us = (dl - t) * 1000000ull / tb_hz;
            if (left_us > 200) std::this_thread::sleep_for(std::chrono::microseconds(left_us - 100));
            t = ppu_timebase_now();
        }
        dl += period;
    } else {   /* late, or a deadline from another cadence: a new schedule from now */
        racacit_wr64(disp + 0x2E0u, 0);
        dl = t + period;
    }
    racacit_wr64(disp + 0x2D8u, dl);
    return 1;
}
#endif

/* Loading screens: the level loader's screen frame (disc func_0032DCC0, 1.20
 * func_0032DD84, matched by code) draws the loading screen and ends with the
 * frame limiter. Profiling a Zolar Forest load on 1.20 put about 83% of the
 * main thread in that limiter's sleep, so the load moved one loader step per
 * 1/60 s however fast the disk is. The hooks bracket that frame's one call of
 * the frame end (racacit_loading_frame(1) before it, (0) after), and a
 * limiter call inside it keeps loading frames at least 2 ms apart instead of
 * waiting out the 1/60 s. If the frame end skips the limiter, the mark is
 * cleared anyway. Gameplay, menus and cutscenes never run this frame, so they
 * stay paced as before. RACACIT_FAST_LOAD=0 turns it off. On both the disc
 * and update 1.20. */
static thread_local int s_loading_frame;
static thread_local uint64_t s_loading_last;   /* timebase of the last loading frame's end */
extern "C" void racacit_loading_frame(int in_frame_end)
{
    static const int on = [] { const char* e = getenv("RACACIT_FAST_LOAD"); return !(e && e[0] == '0'); }();
    s_loading_frame = on && in_frame_end;
}
/* Wait for a timebase moment with one sleep (from the Windows build). The game polls the clock every 50 us:
 * on Android that was 300 us of spinning, then a sleep and a wake per poll, up to a hundred and more a frame
 * in a light scene. Here the thread sleeps to just before the deadline and spins through the rest. How much it
 * leaves follows how late this device's sleeps really end. */
static uint64_t racacit_wait_until(uint64_t dl)
{
    const double tb_us = 79.8;
    static thread_local double late = 150.0;   /* how late a sleep ends here, us: the worst lately */
    uint64_t now = ppu_timebase_now();
    if (now < dl) {
        const double left = (double)(dl - now) / tb_us;
        if (left > late + 150.0) {
            const double nap = left - late - 30.0;
            std::this_thread::sleep_for(std::chrono::microseconds((long long)nap));
            const uint64_t woke = ppu_timebase_now();
            const double over = (double)(int64_t)(woke - now) / tb_us - nap;
            if (over > late) late = over < 1000.0 ? over : 1000.0;
            else             late += (over - late) * 0.02;
            if (late < 40.0) late = 40.0;
            now = woke;
        }
        while (now < dl) {
#if defined(__aarch64__)
            __asm__ __volatile__("yield" ::: "memory");   /* not sched_yield: it can hand a full core over to the next tick */
#else
            std::this_thread::yield();
#endif
            now = ppu_timebase_now();
        }
    }
    return now;
}
extern "C" int racacit_frame_limit(ppu_context* ctx)
{
    const int cap = racacit_fps_cap();
    const int loading = s_loading_frame;
    s_loading_frame = 0;
#if defined(__ANDROID__)
    racacit_frame_work(ctx);
    if (loading) {
        /* A loading frame (fast loading screens, below) is not held by either cadence: the even 40's present
         * pacing stands aside until the next normal frame decides again (racacit_cadence40). */
        g_racacit_cadence40 = 0;
        g_racacit_frame_target_us = 16667u;
    } else {
        /* The temperature limit's cadence, unless the player's own cap is already as slow (the steady-30
         * option). The even 40 stands aside meanwhile (its flag off, so the present pacing follows the thermal
         * period instead). */
        const int tfps = __atomic_load_n(&g_racacit_thermal_fps, __ATOMIC_ACQUIRE);
        if (tfps > 0 && (cap <= 0 || cap == 60 || cap > tfps)) {
            g_racacit_cadence40 = 0;
            g_racacit_frame_target_us = 1000000u / (unsigned)tfps;
            return racacit_thermal_hold(ctx, tfps);
        }
        g_racacit_frame_target_us = g_racacit_cadence40 ? 25000u : 16667u;
        if ((cap <= 0 || cap == 60) && racacit_cadence40(ctx)) return 1;
    }
#endif
    const uint32_t disp = vm_read32(vm_read32((uint32_t)ctx->gpr[2] - 0x5120u) - 0x7FF8u);
    const uint64_t tb_hz = 79800000ull;
    if (loading) {
        /* At most 500 loading frames a second, so it doesn't spin the GPU. The
         * deadline then reads as late, so the next normal frame restarts its
         * period from its own start, as the original limiter does after a
         * late frame. */
        const uint64_t step = tb_hz / 500u;
        uint64_t now = ppu_timebase_now();
        const uint64_t want = s_loading_last + step;
        if (now < want && want - now <= step) {
            const uint64_t left_us = (want - now) * 1000000ull / tb_hz;
            if (left_us > 200) std::this_thread::sleep_for(std::chrono::microseconds(left_us - 100));
            while ((now = ppu_timebase_now()) < want) {}
        }
        s_loading_last = now;
        racacit_wr64(disp + 0x2E0u, 0);
        racacit_wr64(disp + 0x2D8u, now);
        return 1;
    }
    /* At 60 too (the game's own period, f1 x display+0x20 at the 79.8 MHz timebase): the same deadlines, waited
     * for with one sleep. RACACIT_LIMITER=0: the game's own loop. */
    static const int own = [] { const char* e = getenv("RACACIT_LIMITER"); return e && e[0] == '0'; }();
    const int stock = cap <= 0 || cap == 60;
    float refresh; { const uint32_t w = vm_read32(disp + 0x20u); memcpy(&refresh, &w, 4); }
    if (stock && (own || !(refresh > 0.001f && refresh < 0.1f) || !(ctx->fpr[1] > 0.0 && ctx->fpr[1] < 100.0))) return 0;
    /* Above 60: f1 refresh periods of 1/cap. Under 60 (the steady-30 option for
     * PCs that cannot hold 60: an even 2 refreshes a frame on a 60 Hz screen
     * instead of 20-25 ms frames that judder between 1 and 2): at least 1/cap,
     * and the game's own f1 refresh periods when those are longer. */
    const double secs = stock ? (double)(float)(ctx->fpr[1] * (double)refresh) : cap > 60 ? ctx->fpr[1] / (double)cap
                                 : (ctx->fpr[1] / 59.94 > 1.0 / (double)cap ? ctx->fpr[1] / 59.94 : 1.0 / (double)cap);
    const uint64_t period = (uint64_t)(secs * (double)tb_hz);
    uint64_t now = ppu_timebase_now();
    uint64_t dl = racacit_rd64(disp + 0x2D8u);
    if (now < dl) {
        racacit_wr64(disp + 0x2E0u, dl - now);
        racacit_wait_until(dl);
        dl += period;
    } else {
        racacit_wr64(disp + 0x2E0u, 0);
        dl = now + period;
    }
    racacit_wr64(disp + 0x2D8u, dl);
    return 1;
}
