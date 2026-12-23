/*
 * ui_sync.cpp (09/11) -- the weapon vendor / weapons menu flicker.
 *
 * The menus (Anark UI) draw their quads twice a frame, and each pass writes the quads' vertices into the same main-memory bytes
 * (func_00629400 copies them with func_0081A9A8, return addresses 0x629574 / 0x6297B0) and pushes draws that read them. On the
 * PS3 the RSX has long read the first pass when the second one writes the same bytes again; here the renderer can still be
 * behind. Most of the time the two passes write the same bytes, so nothing shows; when a menu element appears or goes away
 * (the orange glow, every 1.5 s) the quads after it move by a slot and for one frame two quads are drawn from the other pass's
 * bytes: a piece of the menu (a stat bar, the left frame, the weapon icons) vanishes for a frame
 * (log\shop116 r_T83: positions read as texture coordinates; PS3_WATCH_WRITE=202B4780 -> lr 0x6297B0).
 * func_0081A9A8 is renamed _lifted (tools/ui_copy_ppu_patch.cmake). Here the UI copies are watched: the passes fill the bytes
 * downwards, so a copy above the last one starts a pass, and in a menu it first waits until the renderer has consumed what
 * was queued (main.cpp tod_ui_pass_start). TOD_MENU_SYNC=0 turns it off.
 */
#include "ppu_recomp.h"
#include "ppu_vm_page.h"
extern "C" uint8_t* vm_base;            /* ppu_memory.h (not includable from C++ here) */
extern "C" uint32_t g_ww_lo, g_ww_hi;   /* the write-watch range */
extern "C" int  g_spu_coh_armed;        /* ppu_memory.h: PPU <-> SPU lock-line coherence (spu_coherency.c) */
extern "C" int  spu_coh_is_reserved(uint32_t addr);
extern "C" void spu_lockline_lock(void);
extern "C" void spu_lockline_unlock(void);
extern "C" void spu_coh_notify_write(uint32_t addr);
extern "C" int  g_resv_store_active;
extern "C" void ppu_resv_break_store(uint64_t ea);
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

void func_0081A9A8_lifted(ppu_context* ctx);
extern "C" void tod_ui_pass_start(void);
extern "C" int tod_menu_sync_on(void);

/* RACiT 12/11 (owner: "we need to seriously address the frame dips"): func_0081A9A8 is the game's memory copy, and in the
 * Metropolis street fight it was 24 % of the main thread (run profA: PS3_SAMPLE_MAIN, 43-49 fps with the main thread at
 * 100 %). The lifted code copies a byte, a word, 8 bytes at a time with a page test per run. Here: when the two ranges do
 * not overlap and every 64 KiB page of both takes inline loads (source) and inline stores (destination) -- the same test
 * the lifted fast path makes -- one host memcpy. Anything else (overlap, a watched or SPU-reserved page, a write watch
 * range) takes the lifted copy as before. The game's callers only rely on r3 = the destination (the PPC ABI).
 * TOD_NATIVE_MEMCPY=1 turns it on (off by default: runs mc_on / mc_off showed no main-thread saving -- the sampler's 24 % was
 * its stack fallback, not the copy). */
static bool tod_pages_ok(uint32_t a, uint32_t n, unsigned bits)
{
    const uint32_t b = a + n - 1u;
    if (b < a) return false;
    for (uint32_t p = a >> 16; p <= (b >> 16); p++)
        if ((g_ppu_vm_page[p] & bits) != bits) return false;
    return true;
}
/* TOD_NATIVE_MEMCPY_LOG=1: a line every 65536 copies, how many took which path (main thread only, no lock needed for a count) */
static unsigned long long s_mc_fast, s_mc_coh, s_mc_lifted, s_mc_bytes;
static void tod_mc_note(void)
{
    static int lg = -1;
    if (lg < 0) lg = getenv("TOD_NATIVE_MEMCPY_LOG") ? 1 : 0;
    if (lg && ((s_mc_fast + s_mc_coh + s_mc_lifted) & 0xFFFF) == 0)
        fprintf(stderr, "[memcpy] native %llu, native on reserved pages %llu, lifted %llu; %llu MB copied natively\n",
                s_mc_fast, s_mc_coh, s_mc_lifted, s_mc_bytes >> 20);
}
static int tod_native_memcpy_on(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("TOD_NATIVE_MEMCPY"); on = e && e[0] == '1'; }   /* OFF by default: no fps gain measured (12/11 mc_on/mc_off) */
    return on;
}

void func_0081A9A8(ppu_context* ctx)
{
    const uint32_t lr = (uint32_t)ctx->lr;
    if ((lr == 0x00629574u || lr == 0x006297B0u) && tod_menu_sync_on()) {
        static uint32_t last;
        const uint32_t dst = (uint32_t)ctx->gpr[3];
        if (dst > last) tod_ui_pass_start();
        last = dst;
    }
    const uint32_t d = (uint32_t)ctx->gpr[3], s = (uint32_t)ctx->gpr[4];
    const uint64_t n64 = ctx->gpr[5];
    if (n64 && n64 < 0x10000000ull && tod_native_memcpy_on()) {
        const uint32_t n = (uint32_t)n64;
        const bool apart = (uint64_t)d + n <= s || (uint64_t)s + n <= d;
        if (apart && (d >= g_ww_hi || (uint64_t)d + n <= g_ww_lo)
            && tod_pages_ok(s, n, PPU_VM_PAGE_RD) && tod_pages_ok(d, n, PPU_VM_PAGE_WR)) {
            if (tod_pages_ok(d, n, PPU_VM_PAGE_ST)) {
                memcpy(vm_base + d, vm_base + s, n);   /* vm_base + guest address, as the lifted fast path */
                s_mc_fast++;
            } else {
                /* A page an SPU has reserved a line in (COH): line by line, as VM_WRITE_COH does per store -- a reserved
                 * line is written under the lock-line lock and its SPU told (SPU_EVENT_LR). The lifted copy took this
                 * path for every byte / word (run profB: spu_coh_notify_write among the hot spots). */
                uint32_t a = d, from = s, left = n;
                while (left) {
                    const uint32_t chunk = 128u - (a & 127u) < left ? 128u - (a & 127u) : left;
                    if (g_spu_coh_armed && spu_coh_is_reserved(a)) {
                        spu_lockline_lock();
                        memcpy(vm_base + a, vm_base + from, chunk);
                        spu_coh_notify_write(a);
                        spu_lockline_unlock();
                    } else {
                        memcpy(vm_base + a, vm_base + from, chunk);
                    }
                    a += chunk; from += chunk; left -= chunk;
                }
                s_mc_coh++;
            }
            if (g_resv_store_active > 0)   /* the lifted 32/64-bit stores break PPU reservations on their lines */
                for (uint64_t a = d & ~127u; a < (uint64_t)d + n; a += 128u) ppu_resv_break_store(a);
            s_mc_bytes += n; tod_mc_note();
            ctx->gpr[3] = d;
            return;
        }
    }
    s_mc_lifted++; tod_mc_note();
    func_0081A9A8_lifted(ctx);
}
