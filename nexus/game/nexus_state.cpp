/* The game's state for the companion screen (Android's second screen: game/android_companion.cpp), and the equip it
 * asks for. Plain memory reads on the main game thread, ten times a second; the equip is the game's own function, from
 * the camera hook, as the cheat menu's calls (cheats.cpp). Everything below was read out of the executable (2026-12-22):
 *
 *   game state      [0xF940E4] -> u16: 2 play, 6 pause and menu screens (show_menu 0x225E40), 14 movie; the rest are
 *                   starts, loads and fades. 0 = no state yet.
 *   movie           the word 0xD906A4: the full-screen movie's index, -1 when there is none.
 *   player manager  [0xD925D0]: hero count +0x140, hero i's handle +0x80 + i*0x28 + 0xC (get_hero 0x1243F8).
 *   a handle        the low 16 bits index the moby table ([0xF8D584], count [0xF8D5A0], 0x180 bytes each); the moby's
 *                   +0x44 holds the handle again, +0x40 its object, +0x30 the position (y up), +0 the matrix's row 0.
 *   its class       [object + 4], with a parent table at 0xEFF2E8 (func_004306AC); Ratchet's is 0x8AF.
 *   weapons         object + 0x4180 the weapon manager: +0x6A0 u16 2 = one is out, +0x6D4 its handle; that object's
 *                   +0x134 -> the id. Owned: object + 0x5040, or [object + 0x1BD8] when the byte 0xED8ED4 is 0;
 *                   bit 0 of the byte at id * 0x68 + 0x61.
 *   controls held   the byte object + 0x1E91: a scene has the player.
 *   equip           func_0020E6D0(handle, id): what the script's hero_equip calls; it checks the class itself.
 *
 * Every pointer goes through safe_read: between levels they are stale, and the kernel's copy fails where a plain read
 * would fault. NEXUS_COMPANION_LOG=1 logs each change (any platform). Test-only: NEXUS_EQUIP_FILE=<path>: when that
 * file appears, the weapon id in it is equipped and the file deleted. */
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/uio.h>
#include <unistd.h>
#endif

#include "ppu_context.h"
#include "nexus_state.h"

extern "C" uint8_t* vm_base;
extern "C" unsigned long long ps3_qpc_us(void);
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
uint32_t nexus_level_index();            /* discord_rpc.cpp */
void func_0020E6D0(ppu_context* ctx);    /* equip(r3 the hero's handle, r4 weapon id) */

namespace {

constexpr uint32_t USER_END = 0x40000000u;
constexpr uint32_t CLASS_RATCHET = 0x8AF;

bool safe_read(uint32_t a, void* out, uint32_t n)
{
    if (a < 0x10000u || a >= USER_END || n > USER_END - a) return false;
#ifdef _WIN32
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), vm_base + a, out, n, &got) && got == n;
#else
    iovec local = { out, n }, remote = { vm_base + a, n };
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)n;
#endif
}
uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
bool rd32(uint32_t a, uint32_t* v) { uint8_t b[4]; if (!safe_read(a, b, 4)) return false; *v = be32(b); return true; }
/* The executable's own data: always there. */
uint32_t word(uint32_t a) { return be32(vm_base + a); }

/* The moby of a handle: its first 0x48 bytes into m. */
bool moby_of(uint32_t handle, uint8_t m[0x48])
{
    const uint32_t idx = handle & 0xFFFFu, base = word(0x00F8D584u);
    return handle && base && idx < word(0x00F8D5A0u) && safe_read(base + idx * 0x180u, m, 0x48) && be32(m + 0x44) == handle;
}

/* func_004306AC: is class `id` `wanted`, or made from it? */
bool is_class(uint32_t id, uint32_t wanted)
{
    for (int depth = 0; depth < 32 && id != 0xFFFFFFFFu; depth++) {
        if (id == wanted) return true;
        id = word(0x00EFF2E8u + (id > 0xC5Fu ? 0xC5Fu : id) * 4u);
    }
    return false;
}

struct Hero { uint32_t handle, object; uint8_t moby[0x48]; };
bool find_hero(Hero* h)
{
    const uint32_t mgr = word(0x00D925D0u);
    uint32_t count, cls;
    if (!mgr || !rd32(mgr + 0x140u, &count) || !count || count > 4) return false;
    if (!rd32(mgr + 0x8Cu, &h->handle) || !moby_of(h->handle, h->moby)) return false;
    h->object = be32(h->moby + 0x40);
    return h->object && rd32(h->object + 4u, &cls);
}

uint32_t inventory(uint32_t object)
{
    uint32_t inv = 0;
    if (vm_base[0x00ED8ED4u]) return object + 0x5040u;
    return rd32(object + 0x1BD8u, &inv) ? inv : 0;
}
bool owned(uint32_t inv, int id)
{
    uint8_t b;
    return inv && safe_read(inv + (uint32_t)id * 0x68u + 0x61u, &b, 1) && (b & 1);
}

/* The order of the companion's list, and what is in it: 1 is Clank's, and the swingshot (2) has a button of its own. */
const int8_t kOrder[] = { 0, 3, 13, 7, 4, 5, 8, 10, 11, 12, 9, 6, 14, 15 };

std::mutex s_mu;
nexus_state s_state = { 0, 0, -1, 0, 0, 0, { 0, 0, 0, 0, 0 }, -1, { 0 } };
std::atomic<int> s_equip{ -1 };
std::atomic<unsigned long long> s_equip_at{ 0 };
bool s_log;
const char* s_equip_file;

int game_mode()
{
    uint8_t b[2];
    const uint32_t p = word(0x00F940E4u);
    return p && safe_read(p, b, 2) ? b[0] << 8 | b[1] : -1;
}

void read_state(nexus_state* s)
{
    memset(s, 0, sizeof *s);
    s->at_us = ps3_qpc_us();
    s->level = (int)nexus_level_index();
    s->mode = game_mode();
    s->weapon = -1;
    for (int& id : s->slots) id = -1;
    if (s->level < 2) return;                      /* no level: whatever the pointers lead to is not a player */
    Hero h;
    if (!find_hero(&h)) return;
    s->hero_ok = 1;
    for (int i = 0; i < 3; i++) s->hero[i] = be32(h.moby + 0x30 + i * 4);
    s->hero[3] = be32(h.moby); s->hero[4] = be32(h.moby + 8);
    uint32_t cls = 0xFFFFFFFFu;
    rd32(h.object + 4u, &cls);
    s->ratchet = is_class(cls, CLASS_RATCHET);
    uint8_t b[2] = { 0, 0 };
    s->locked = safe_read(h.object + 0x1E91u, b, 1) && b[0];
    if (!s->ratchet) return;
    const uint32_t inv = inventory(h.object);
    int n = 0;
    for (int8_t id : kOrder) if (owned(inv, id)) s->slots[n++] = id;
    uint8_t m[0x48]; uint32_t handle, rec, id;
    if (safe_read(h.object + 0x4180u + 0x6A0u, b, 2) && (b[0] << 8 | b[1]) == 2 && rd32(h.object + 0x4180u + 0x6D4u, &handle) &&
        moby_of(handle, m) && rd32(be32(m + 0x40) + 0x134u, &rec) && rd32(rec, &id) && id < NEXUS_WEAPONS)
        s->weapon = (int)id;
}

void log_changes(const nexus_state& s)
{
    static nexus_state was; static bool first = true; static unsigned long long pos_at;
    const bool list = first || memcmp(was.slots, s.slots, sizeof s.slots) != 0;
    if (first || list || was.level != s.level || was.mode != s.mode || was.hero_ok != s.hero_ok || was.ratchet != s.ratchet ||
        was.locked != s.locked || was.weapon != s.weapon) {
        char line[160]; int n = 0; line[0] = 0;
        for (int i = 0; i < NEXUS_WHEEL_SLOTS && s.slots[i] >= 0; i++) n += snprintf(line + n, sizeof line - (size_t)n, " %d", s.slots[i]);
        fprintf(stderr, "[companion] level %d, game state %d, %s%s, weapon %d, owned:%s%c", s.level, s.mode,
                !s.hero_ok ? "no player" : s.ratchet ? "Ratchet" : "Clank", s.locked ? " (a scene)" : "", s.weapon, n ? line : " none", 10);
    }
    if (s.hero_ok && s.at_us - pos_at >= 2000000ull) {
        float f[5]; memcpy(f, s.hero, sizeof f);
        fprintf(stderr, "[companion] at %.1f %.1f %.1f, row 0 %.2f %.2f%c", (double)f[0], (double)f[1], (double)f[2], (double)f[3], (double)f[4], 10);
        pos_at = s.at_us;
    }
    was = s; first = false;
}

/* The game's equip, called as a `bl` would: a fresh frame below the caller's, every register put back after. */
void call_equip(ppu_context* ctx, uint32_t handle, uint32_t weapon)
{
    const ppu_context keep = *ctx;
    const uint32_t sp = (uint32_t)ctx->gpr[1], nsp = (sp - 0x400u) & ~15u;
    uint8_t* p = vm_base + nsp;
    memset(p, 0, 4);                               /* back chain, 64-bit */
    p[4] = (uint8_t)(sp >> 24); p[5] = (uint8_t)(sp >> 16); p[6] = (uint8_t)(sp >> 8); p[7] = (uint8_t)sp;
    ctx->gpr[1] = nsp; ctx->gpr[3] = handle; ctx->gpr[4] = weapon;
    func_0020E6D0(ctx);
    while (g_trampoline_fn) { void (*tf)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf(ctx); }
    memcpy(ctx->gpr, keep.gpr, sizeof keep.gpr); memcpy(ctx->fpr, keep.fpr, sizeof keep.fpr); memcpy(ctx->vr, keep.vr, sizeof keep.vr);
    ctx->cr = keep.cr; ctx->lr = keep.lr; ctx->ctr = keep.ctr; ctx->xer = keep.xer; ctx->fpscr = keep.fpscr; ctx->vscr = keep.vscr;
}

}  // namespace

extern "C" void nexus_state_get(nexus_state* out)
{
    std::lock_guard<std::mutex> g(s_mu);
    *out = s_state;
}

extern "C" int nexus_state_movie(void)
{
    return vm_base && word(0x00D906A4u) != 0xFFFFFFFFu && word(0x00F940E4u) != 0;   /* before the start both are 0 */
}

extern "C" int nexus_state_equip(int weapon)
{
    nexus_state s;
    nexus_state_get(&s);
    if (weapon < 0 || !s.ratchet) return 0;
    for (int id : s.slots) if (id == weapon) {
        s_equip_at.store(ps3_qpc_us());
        s_equip.store(weapon);
        return 1;
    }
    return 0;
}

/* Every frame's end, on the main game thread: ten samples a second. */
extern "C" void nexus_state_sample(void)
{
    static int on = -1;
    static unsigned long long last;
    if (on < 0) {
        const char* e = getenv("NEXUS_COMPANION_LOG"); s_log = e && *e == '1';
        s_equip_file = getenv("NEXUS_EQUIP_FILE");
#ifdef __ANDROID__
        on = 1;
#else
        on = s_log || s_equip_file;                /* nothing shows it on Windows */
#endif
    }
    if (!on || !vm_base) return;
    const unsigned long long now = ps3_qpc_us();
    if (now - last < 100000ull) return;
    last = now;
    nexus_state s;
    read_state(&s);
    { std::lock_guard<std::mutex> g(s_mu); s_state = s; }
    if (s_log) log_changes(s);
    if (s_equip_file) if (FILE* f = fopen(s_equip_file, "r")) {
        int id = -1;
        const bool got = fscanf(f, "%d", &id) == 1;
        fclose(f); remove(s_equip_file);
        fprintf(stderr, "[companion] test: equip %d%s%c", got ? id : -1, got && nexus_state_equip(id) ? "" : ": refused", 10);
    }
}

/* Every frame in a level, on the main game thread, from the camera hook (photo_mode.cpp nexus_photo_lens). */
extern "C" void nexus_state_play(ppu_context* ctx)
{
    const int weapon = s_equip.load(std::memory_order_relaxed);
    if (weapon < 0) return;
    if (ps3_qpc_us() - s_equip_at.load() > 1000000ull) { s_equip.store(-1); return; }   /* never seconds later, mid-scene */
    Hero h; uint32_t cls; uint8_t locked = 1;
    if (game_mode() != 2 || nexus_state_movie() || !find_hero(&h) || !rd32(h.object + 4u, &cls) || !is_class(cls, CLASS_RATCHET) ||
        !safe_read(h.object + 0x1E91u, &locked, 1) || locked || !owned(inventory(h.object), weapon)) return;
    s_equip.store(-1);
    call_equip(ctx, h.handle, (uint32_t)weapon);
    if (s_log) fprintf(stderr, "[companion] equip %d%c", weapon, 10);
}
