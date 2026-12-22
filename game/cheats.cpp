/* The cheat menu for Into the Nexus (launcher "Cheat menu", RACACIT_CHEATS=1:
 * the in-game Settings menu's Cheats page, tools/ps3recomp/libs/video/
 * rsx_host_ui.c, shared with RACiT). The menu only queues; the work is done
 * here, on the main game thread, from the camera hook that runs every frame
 * in a level (nexus_photo_lens, patch-lift #photo), with the functions the
 * game's own Lua bindings call (found 2026-12-20 from the Lua registry in a
 * RAM dump: each binding's C closure -> OPD -> code):
 *   get_hero                  0x2A24E8: func_0020C1B8(out) writes the hero's
 *                             4-byte handle, pushed as a userdata
 *   health_set_invulnerability 0x2AA028: func_002160A4(handle, on)
 *   hero_heal                 0x2A3EA4: func_0020E614(handle)
 *   heroes_add_bolts          0x2A39B0: func_0020DE88(n, flag), flag = the
 *                             script's 2nd argument as a boolean (0 if left out)
 *   heroes_get_bolts          0x2A3A24: func_0020E048() = the count
 * God mode is set again every 2 s (a respawn or a new level brings a new hero)
 * and healed once when turned on. Weapons and teleport are not done for Nexus:
 * the menu shows "No weapons with levels yet" and no destination.
 * Trophies: none while the cheat menu is on (the runtime's unlock gate).
 * Unlike RACiT, a save is not marked: a save a cheat was used in earns
 * trophies again once the menu is off.
 * NEXUS_GOD=1 (test-only, no menu): god mode from the start, trophies off.
 * Test-only too (with NEXUS_GOD=1): NEXUS_HERO_LOG=1 logs the hero's position
 * once a second; NEXUS_WARP_FILE=<path>: when that file appears, "x y z" in it
 * goes to the game's warp (func_001FC5A0, what Lua warp() calls), any hex guest
 * addresses after it get the position written too, and the file is deleted.
 * The log reads the moby (+0x30; the moby from the handle as photo_mode.cpp's
 * moby_of), which the game rewrites every frame: writing it does not move him.
 * ======================================================================== */
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "ppu_context.h"
#include "rsx_host_ui.h"

extern "C" uint8_t* vm_base;
extern "C" unsigned long long ps3_qpc_us(void);
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
extern "C" void sceNpTrophySetUnlockGate(int (*gate)(void));
void func_0020C1B8(ppu_context* ctx);   /* the hero's handle into *r3 */
void func_002160A4(ppu_context* ctx);   /* invulnerable(r3 handle, r4 on) */
void func_0020E614(ppu_context* ctx);   /* heal(r3 handle) */
void func_0020DE88(ppu_context* ctx);   /* add bolts(r3 n, r4 flag) */
void func_0020E048(ppu_context* ctx);   /* the bolts held */
void func_001FC5A0(ppu_context* ctx);   /* warp(r3 handle, f1-f3 position, r7-r10 flags): Lua warp() 0x2911C0 */

static inline uint32_t be32(uint32_t a) { const uint8_t* p = vm_base + a; return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline void wbe32(uint32_t a, uint32_t v) { uint8_t* p = vm_base + a; p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* A game function called as a `bl` would: on a fresh frame below the
 * caller's, every register put back after. out: r3 = a word in the gap
 * between the new frame and the caller's, read back into *out. Returns r3. */
static uint32_t ch_call(ppu_context* ctx, void (*fn)(ppu_context*), uint32_t r3, uint32_t r4, uint32_t* out = nullptr,
                        const double* fp = nullptr, const uint32_t* r7_10 = nullptr)
{
    uint64_t gpr[32], lr, ctr; double fpr[32]; u128 vr[32]; uint32_t cr, xer, fpscr, vscr;
    memcpy(gpr, ctx->gpr, sizeof gpr); memcpy(fpr, ctx->fpr, sizeof fpr); memcpy(vr, ctx->vr, sizeof vr);
    cr = ctx->cr; lr = ctx->lr; ctr = ctx->ctr; xer = ctx->xer; fpscr = ctx->fpscr; vscr = ctx->vscr;
    const uint32_t sp = (uint32_t)ctx->gpr[1], nsp = (sp - 0x400u) & ~15u, slot = nsp + 0x200u;
    wbe32(nsp, 0); wbe32(nsp + 4, sp);   /* back chain */
    ctx->gpr[1] = nsp;
    if (out) { wbe32(slot, 0); ctx->gpr[3] = slot; } else ctx->gpr[3] = r3;
    ctx->gpr[4] = r4;
    if (fp) for (int k = 0; k < 3; k++) ctx->fpr[1 + k] = fp[k];
    if (r7_10) for (int k = 0; k < 4; k++) ctx->gpr[7 + k] = r7_10[k];
    fn(ctx);
    while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf(ctx); }
    const uint32_t r = (uint32_t)ctx->gpr[3];
    if (out) *out = be32(slot);
    memcpy(ctx->gpr, gpr, sizeof gpr); memcpy(ctx->fpr, fpr, sizeof fpr); memcpy(ctx->vr, vr, sizeof vr);
    ctx->cr = cr; ctx->lr = lr; ctx->ctr = ctr; ctx->xer = xer; ctx->fpscr = fpscr; ctx->vscr = vscr;
    return r;
}

static std::mutex s_mu;
static struct { int cmd, arg; } s_q[16];
static int s_qn;
static volatile int s_god;
static int s_menu, s_test, s_poslog;
static const char* s_warp;

/* The hero's moby from his handle: the low 16 bits index the moby table (base
 * 0xF8D584, count 0xF8D5A0, 0x180 bytes each), and its +0x44 holds the handle. */
static uint32_t hero_moby(uint32_t h)
{
    const uint32_t idx = h & 0xFFFFu;
    if (!h || idx >= be32(0x00F8D5A0u)) return 0;
    const uint32_t m = be32(0x00F8D584u) + idx * 0x180u;
    return m && be32(m + 0x44u) == h ? m : 0;
}
static float rdf(uint32_t a) { const uint32_t v = be32(a); float f; memcpy(&f, &v, 4); return f; }
static void wrf(uint32_t a, float f) { uint32_t v; memcpy(&v, &f, 4); wbe32(a, v); }

static int ch_none_weapons(int*, int) { return 0; }
static int ch_none_weapon(int, char*, int, int*, int*) { return 0; }
static int ch_n_dests(void) { return 0; }
static const char* ch_dest(int) { return ""; }
static void ch_command(int cmd, int arg)
{
    std::lock_guard<std::mutex> g(s_mu);
    if (cmd == RSX_CHEAT_GOD) s_god = arg ? 1 : 0;   /* the row shows it at once */
    if (s_qn < 16) { s_q[s_qn].cmd = cmd; s_q[s_qn].arg = arg; s_qn++; }
}
static int ch_god(void) { return s_god; }
static const rsx_cheat_api k_api = { ch_none_weapons, ch_none_weapon, ch_n_dests, ch_dest, ch_command, ch_god };
static int ch_trophy_gate(void) { return 1; }   /* set only while cheats are on */

extern "C" void nexus_cheats_register(void)   /* main.cpp, after ppu_hle_init */
{
    const char* e = getenv("RACACIT_CHEATS");
    s_menu = e && *e == '1';
    e = getenv("NEXUS_GOD");
    s_test = e && *e == '1';
    if (!s_menu && !s_test) return;
    sceNpTrophySetUnlockGate(ch_trophy_gate);
    if (s_menu) rsx_host_ui_set_cheats(&k_api);
    if (s_test) {
        s_god = 1; ch_command(RSX_CHEAT_GOD, 1);
        e = getenv("NEXUS_HERO_LOG"); s_poslog = e && *e == '1';
        s_warp = getenv("NEXUS_WARP_FILE");
    }
    fprintf(stderr, "[cheats] %s: no trophies while it is on%c",
            s_menu ? "the cheat menu is on (Settings > Cheats)" : "NEXUS_GOD=1 (test): god mode", 10);
}

/* Once a frame in a level, on the main game thread (photo_mode.cpp's camera hook). */
extern "C" void nexus_cheats_tick(ppu_context* ctx)
{
    if (!s_menu && !s_test) return;
    const unsigned long long now = ps3_qpc_us();
    static unsigned long long tick_t, god_t;
    if (now - tick_t < 2000ull) return;   /* a second camera manager in the same frame */
    tick_t = now;
    int q_cmd[16], q_arg[16], qn;
    {   std::lock_guard<std::mutex> g(s_mu);
        qn = s_qn; for (int i = 0; i < qn; i++) { q_cmd[i] = s_q[i].cmd; q_arg[i] = s_q[i].arg; }
        s_qn = 0; }
    for (int i = 0; i < qn; i++) {
        uint32_t hero = 0;
        if (q_cmd[i] == RSX_CHEAT_BOLTS) {
            const uint32_t before = ch_call(ctx, func_0020E048, 0, 0);
            ch_call(ctx, func_0020DE88, (uint32_t)q_arg[i], 0);
            fprintf(stderr, "[cheats] bolts %u -> %u%c", before, ch_call(ctx, func_0020E048, 0, 0), 10);
        } else if (q_cmd[i] == RSX_CHEAT_GOD) {
            ch_call(ctx, func_0020C1B8, 0, 0, &hero);
            if (hero) {
                ch_call(ctx, func_002160A4, hero, q_arg[i] ? 1u : 0u);
                if (q_arg[i]) ch_call(ctx, func_0020E614, hero, 0);
            }
            god_t = now;
            fprintf(stderr, "[cheats] god mode %s (hero %08X)%c", q_arg[i] ? "on, healed" : "off", hero, 10);
        } else {
            fprintf(stderr, "[cheats] command %d is not in Into the Nexus%c", q_cmd[i], 10);
        }
    }
    if (s_poslog || s_warp) {
        static unsigned long long pos_t, warp_t;
        const bool log = s_poslog && now - pos_t > 1000000ull, warp = s_warp && now - warp_t > 250000ull;
        if (log || warp) {
            uint32_t hero = 0;
            ch_call(ctx, func_0020C1B8, 0, 0, &hero);
            const uint32_t m = hero_moby(hero);
            if (m && log) {
                pos_t = now;
                fprintf(stderr, "[cheats] hero at %.2f %.2f %.2f%c", (double)rdf(m + 0x30u), (double)rdf(m + 0x34u), (double)rdf(m + 0x38u), 10);
            }
            if (m && warp) {
                warp_t = now;
                if (FILE* f = fopen(s_warp, "rb")) {
                    float x, y, z;
                    const int n = fscanf(f, "%f %f %f", &x, &y, &z);
                    uint32_t extra[16]; int ne = 0;   /* more copies of the position to write (hex guest addresses) */
                    while (n == 3 && ne < 16 && fscanf(f, "%x", &extra[ne]) == 1) ne++;
                    fclose(f); remove(s_warp);
                    if (n == 3) {
                        /* the game's own warp, as a script's warp(get_hero(), x, y, z) with its
                         * default flags (args 5-8: true, true, false, true) */
                        const double fp[3] = { x, y, z };
                        const uint32_t fl[4] = { 1, 1, 0, 1 };
                        ch_call(ctx, func_001FC5A0, hero, 0, nullptr, fp, fl);
                        for (int k = 0; k < ne; k++) if (extra[k] >= 0x10000u && extra[k] < 0x3FFFFFF0u)
                            { wrf(extra[k], x); wrf(extra[k] + 4u, y); wrf(extra[k] + 8u, z); }
                        fprintf(stderr, "[cheats] hero warped to %.2f %.2f %.2f (+%d copies)%c", (double)x, (double)y, (double)z, ne, 10);
                    }
                }
            }
        }
    }
    if (s_god && now - god_t > 2000000ull) {
        god_t = now;
        uint32_t hero = 0;
        ch_call(ctx, func_0020C1B8, 0, 0, &hero);
        if (hero) ch_call(ctx, func_002160A4, hero, 1);
    }
}
