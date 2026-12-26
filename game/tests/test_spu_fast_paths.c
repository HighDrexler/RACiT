/* test_spu_fast_paths.c -- the short ways of the SPU runtime's transfers (plain copies and lists) against the long one.
 *
 * spu_wrch_go against spu_wrch: the same random MFC commands on two copies of memory, local store and context. Compared
 * after each command: the calls out (hooks, reservations, their order), the committed pages and the tag status; now and
 * then, and at the end, memory, tags and the whole context. Lists have good and odd elements, reserved lines,
 * collision-record sizes, stall marks (acknowledged later) and destinations that land on the list itself.
 *
 * Links with runtime/spu/spu_channels.c, its "__linux__ && __clang__" parts switched on; what else that file refers to is
 * never reached and may be stubs that abort (t_lists/prep.py and mk.sh do both).
 * Args: [commands=200000] [seed=1] [signature module: 0/1] | bench. RACACIT_MFC_LISTS=0: lists the long way in both. */
#include <windows.h>
#undef MFC_GET_CMD
#include "spu_context.h"
#include "spu_coherency.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- what spu_channels.c needs ------------------------------------------------------------------------------- */
_Thread_local unsigned long long t_spu_job_wait_us;
_Thread_local volatile unsigned g_wws_batch_gets, g_spurs_pm_polls, g_spurs_pm_exited;
_Thread_local uint32_t g_spu_pch[8];
_Thread_local unsigned g_spu_pch_n;
uint32_t g_ydkj_real_taskset_ea, g_spu_image_src_ea, g_spu_image_ls_start, g_spu_image_span, g_barrier_sync_watch;
int g_cri_video_dma;
uint8_t* vm_base;
uint8_t g_vm_page_bitmap[8192];
unsigned char spu_coh_bitmap_g[(1u << 25) / 8];
volatile int spu_coh_armed_g = 1;
void* volatile g_sn_defer_ctx;
volatile unsigned g_sn_defer;
extern void spu_wrch(spu_context*, uint32_t, u128), spu_wrch_go(spu_context*, uint32_t, u128);
extern void spu_overlay_register_source(uint32_t, int), spu_overlay_register_region(uint32_t, uint32_t, int), spu_overlay_register_sig(const uint8_t*, int);
extern void (*g_spu_put_hook)(uint32_t, uint32_t);
extern void (*g_audio_put_hook)(uint32_t, uint32_t, uint32_t);
extern volatile uint32_t g_racacit_watch_ea;
extern volatile int g_racacit_watch_img;
extern volatile unsigned long long g_racacit_watch_t;
int (*g_spu_get_copy_hook)(void*, const uint8_t*, uint32_t, uint32_t, uint32_t, uint8_t*, const uint8_t*);
int (*g_spu_put_skip_hook)(void*, const uint8_t*, uint32_t, uint32_t, uint32_t);
void spu_tr_note(void) {}
void spu_lockguard_x(void) {}
unsigned spu_sn_defer_ticks(void) { return 0; }
static unsigned long long s_ms = 5;
unsigned long long ps3_ms_now(void) { return s_ms; }
void spu_irq_regs_forget(spu_context* c) { (void)c; }
volatile int g_spu_direct = -1;
void spu_direct_init(void) { g_spu_direct = 0; }
void yz_lockstep_register(spu_context* c) { (void)c; }
void yz_lockstep_unregister(spu_context* c) { (void)c; }
int spu_run_with_halt(void (*entry)(spu_context*), spu_context* ctx);
unsigned long long ps3_qpc_us(void) { return 77; }
uint8_t* spurs_lane_ls_window(spu_context* c, uint32_t ea) { (void)c; (void)ea; return NULL; }

static uint64_t s_rng = 1, s_calls;          /* s_calls: a hash of every call out, in order */
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 16); }
static uint32_t rnd32(void) { return rnd() ^ (rnd() << 16); }
static void called(uint32_t what, uint32_t a, uint32_t b, uint32_t c)
{
    const uint32_t v[4] = { what, a, b, c };
    for (int i = 0; i < 4; i++) { s_calls = (s_calls ^ v[i]) * 0x100000001B3ull; s_calls ^= s_calls >> 29; }
}
int spu_coh_is_reserved(uint32_t a) { return spu_coh_is_reserved_fast(a); }
void spu_lockline_lock(void) { called(1, 0, 0, 0); }
void spu_lockline_unlock(void) { called(2, 0, 0, 0); }
void spu_coh_notify_write_except(uint32_t a, const void* s) { (void)s; called(3, a, 0, 0); }
void spu_coh_notify_write(uint32_t a) { called(4, a, 0, 0); }
static void put_hook(uint32_t ea, uint32_t n) { called(5, ea, n, 0); }
static void audio_hook(uint32_t ea, uint32_t lsa, uint32_t n) { called(6, ea, lsa, n); }
static int get_hook(void* s, const uint8_t* ls, uint32_t lsa, uint32_t ea, uint32_t n, uint8_t* d, const uint8_t* m)
{   /* as racacit_collrec_get: looks at 0xA0-byte GETs only, and makes some of the copies itself */
    (void)s; (void)ls; (void)lsa; (void)m;
    if (n != 0xA0) return 0;
    called(7, ea, 0, 0);
    if (!(ea & 0x100)) return 0;
    memset(d, 0x5A, n);
    return 1;
}
static int skip_hook(void* s, const uint8_t* ls, uint32_t lsa, uint32_t ea, uint32_t n) { (void)s; (void)ls; (void)lsa; called(8, ea, n, 0); return (ea >> 7) % 5 == 0; }

/* ---- dma ------------------------------------------------------------------------------------------------------ */
#define SPAN 0x120000u                       /* memory in use; its last two 64 KB pages are not committed */
static uint8_t *s_mem[2], s_pages[2][8192], s_init[SPAN];
static spu_context* s_ctx[2];
static void side(int k) { vm_base = s_mem[k]; memcpy(g_vm_page_bitmap, s_pages[k], 8192); }
static void leave(int k) { memcpy(s_pages[k], g_vm_page_bitmap, 8192); }
static void channel(int k, int fast, uint32_t ch, uint32_t v)
{
    u128 x; x._u32[0] = v; x._u32[1] = ~v; x._u32[2] = 1; x._u32[3] = 2;
    if (fast) spu_wrch_go(s_ctx[k], ch, x);
    else spu_wrch(s_ctx[k], ch, x);
}
static void both32(uint32_t lsa, uint32_t v) { v = __builtin_bswap32(v); for (int k = 0; k < 2; k++) memcpy(s_ctx[k]->ls + (lsa & 0x3FFFCu), &v, 4); }

static void dma_open(int sig)
{
    static const uint8_t mark[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    for (uint32_t i = 0; i < SPAN - 0x20000; i += 4) { const uint32_t r = rnd32(); memcpy(s_init + i, &r, 4); }
    if (sig) { spu_overlay_register_sig(mark, 300); for (uint32_t i = 0; i < 40; i++) memcpy(s_init + 0x30000 + 0x400 * i + (i & 3) * 16, mark, 16); }
    spu_overlay_register_region(0x20000, 0x800, 301); spu_overlay_register_region(0x21000, 0x400, 302);
    spu_overlay_register_source(0x22010, 303); spu_overlay_register_source(0x23000, 304);
    for (int k = 0; k < 2; k++) {
        s_mem[k] = (uint8_t*)VirtualAlloc(NULL, 0x110000000ull, MEM_RESERVE, PAGE_READWRITE);
        if (!s_mem[k] || !VirtualAlloc(s_mem[k], SPAN - 0x20000, MEM_COMMIT, PAGE_READWRITE)) { puts("no memory"); exit(2); }
        memcpy(s_mem[k], s_init, SPAN - 0x20000);
        s_ctx[k] = (spu_context*)_aligned_malloc(sizeof(spu_context), 64);
        if (!s_ctx[k]) exit(2);
        memset(s_ctx[k], 0, sizeof(spu_context));
        spu_context_init(s_ctx[k], 0);
        s_ctx[k]->ls = s_ctx[k]->ls_store;
        for (int i = 0; i < 16; i++) s_pages[k][i >> 3] |= (uint8_t)(1u << (i & 7));
        memcpy(s_ctx[k]->ls, s_init + 0x40000, 0x40000);
    }
    g_spu_put_hook = put_hook; g_audio_put_hook = audio_hook; g_spu_get_copy_hook = get_hook; g_spu_put_skip_hook = skip_hook;
}
static uint32_t any_size(void)
{
    static const uint32_t odd[] = { 0, 3, 17, 24, 0x4010, 0x7000, 12, 31 };
    if (rnd() % 3) return 16u * (1 + rnd() % 16);
    if (rnd() % 3) return 16u * (1 + rnd() % 1024);
    if (rnd() % 3) return 1u << (rnd() % 4);
    return rnd() % 2 ? 0xA0 : odd[rnd() % 8];
}
/* 1 = equal */
static int same_state(void)
{
    int ok = 1;
    spu_context save[2];
    static uint32_t tags[2];
    for (int k = 0; k < 2; k++) {
        memcpy(save[k].mfc_store, s_ctx[k]->mfc_store, sizeof save[k].mfc_store);
        save[k].ls = s_ctx[k]->ls; save[k].dcache_id = s_ctx[k]->dcache_id;
        tags[k] = 0;
        memset(s_ctx[k]->mfc_store, 0, sizeof s_ctx[k]->mfc_store); s_ctx[k]->ls = NULL; s_ctx[k]->dcache_id = 0;
    }
    const uint8_t *a = (const uint8_t*)s_ctx[0], *b = (const uint8_t*)s_ctx[1];
    for (size_t z = 0; z < sizeof(spu_context); z++) if (a[z] != b[z]) { ok = 0; printf("context differs at 0x%zX\n", z); break; }
    for (int k = 0; k < 2; k++) {
        memcpy(s_ctx[k]->mfc_store, save[k].mfc_store, sizeof save[k].mfc_store);
        s_ctx[k]->ls = save[k].ls; s_ctx[k]->dcache_id = save[k].dcache_id;
        channel(k, 0, MFC_WrTagMask, 0xFFFFFFFFu); channel(k, 0, MFC_WrTagUpdate, 0); tags[k] = s_ctx[k]->mfc_tag_status;
    }
    if (tags[0] != tags[1]) { ok = 0; printf("tags %08X %08X\n", tags[0], tags[1]); }
    for (uint32_t p = 1; p < SPAN >> 16; p++)
        if (((s_pages[0][p >> 3] >> (p & 7)) & 1) && memcmp(s_mem[0] + (p << 16), s_mem[1] + (p << 16), 65536)) { ok = 0; printf("memory page %X differs\n", p); break; }
    return ok;
}
static int dma(long trials, int sig)
{
    static const uint32_t cmds[] = { 0x40, 0x41, 0x42, 0x20, 0x21, 0x22 }, lists[] = { 0x44, 0x45, 0x46, 0x24, 0x25, 0x26 },
                          odd[] = { 0x43, 0x23, 0x30, 0x31, 0x47, 0x34, 0xC0, 0xC8, 0xCC, 0x10040, 0x89, 0x60, 0x00 };
    static const int32_t ids[] = { 101, 101, 150, 474, 2, 22, 23, 3, 1, 0, 24 };
    long bad = 0, n_lists = 0, n_stalls = 0;
    uint32_t pe = 0, pl = 0, pn = 16, pc = 0x40;
    dma_open(sig);
    for (long i = 0; i < trials && bad < 5; i++) {
        if (rnd() % 64 == 0) {
            const int32_t id = ids[rnd() % 11];
            const uint32_t pm = rnd() % 2, em = rnd() % 4, st = rnd() % 8 ? 0 : 1u << (rnd() % 32);
            for (int k = 0; k < 2; k++) {
                s_ctx[k]->image_id = id; s_ctx[k]->policy_mode = (int)pm; s_ctx[k]->event_mask = em; s_ctx[k]->pc = (uint32_t)(i * 4) & 0x3FFFC;
                if (st || rnd() % 1 == 0) { s_ctx[k]->list_stall_mask = st; for (int t = 0; t < 32; t++) s_ctx[k]->list_stall_remaining[t] = 0; }
            }
            g_barrier_sync_watch = rnd() % 40 ? 0 : 0x30000;
            g_racacit_watch_ea = rnd() % 2 ? 0 : 0x10000 + (rnd() % 0x80000 & ~3u);
            spu_coh_armed_g = rnd() % 8 != 0;
        }
        if (rnd() % 8 == 0) { const uint32_t a = (0x10000 + rnd() % (SPAN - 0x10000)) >> 7; spu_coh_bitmap_g[a >> 3] ^= (unsigned char)(1u << (a & 7)); }
        uint32_t cmd = rnd() % 16 ? cmds[rnd() % 6] : odd[rnd() % 13], n = any_size();
        uint32_t ea = 0x10000 + rnd() % (SPAN - 0x10000), lsa = rnd() % 0x40000;
        if (rnd() % 8) ea &= ~15u;
        if (rnd() % 10) lsa = (lsa & ~15u) | (ea & 15u);
        switch (rnd() % 40) {
        case 0: ea = rnd() % 0x10000 & ~15u; break;
        case 1: ea = 0xF0000000u + (rnd() % 0x700000 & ~15u); break;
        case 2: lsa = 0x40000 - 16u * (rnd() % 8); break;
        case 3: lsa += 0x40000u * (rnd() % 5); break;
        case 4: ea = 0x20000; lsa = 0x5000 + (rnd() % 2) * 0x100; break;
        case 5: ea = 0x21000; lsa = 0x7000; break;
        case 6: ea = 0x22010; lsa = 0x9010; break;
        case 7: ea = 0x23000; break;
        case 8: lsa = 0x5000 + (rnd() % 0x2800 & ~15u); break;
        case 9: ea = 0x20000 + (rnd() % 0x100 & ~15u); lsa = 0x5000 + (ea - 0x20000); break;
        case 10: ea = 0xEFFFFFF0u; n = 32; cmd = 0x43; break;
        case 11: ea = 0x30000 + 0x400 * (rnd() % 40); ea += ((ea >> 10) & 3) * 16; lsa = (rnd() % 0x3000) & ~15u; n = 512 + 16 * (rnd() % 64); cmd = 0x40; break;
        }
        if (rnd() % 3 == 0) {   /* a list: made in both local stores, its address goes where the EA does */
            cmd = lists[rnd() % 6];
            const uint32_t elems = 1 + rnd() % (rnd() % 4 ? 8 : 60), at = (rnd() % 12 ? rnd() % 0x3F000 & ~7u : lsa + 16u * (rnd() % 8)) & 0x3FFF8u;
            ea = at | (rnd() % 60 ? 0 : 4) | (rnd() % 60 ? 0 : 0x40000);
            n = 8 * elems + (rnd() % 60 ? 0 : 4);
            for (uint32_t e = 0; e < elems; e++) {
                uint32_t size = rnd() % 4 ? 16u * (1 + rnd() % 24) : any_size(), a = 0x10000 + rnd() % (SPAN - 0x30000);
                if (rnd() % 8 || size >= 16) a &= rnd() % 60 ? ~15u : ~0u; else a &= ~(size - 1u);
                if (rnd() % 60 == 0) a = rnd() % 2 ? rnd() % 0x10000 & ~15u : 0xF0000000u + (rnd() % 0x700000 & ~15u);
                if (rnd() % 100 == 0) a = SPAN - 0x20000 - 16;             /* runs into a page not committed yet */
                if (rnd() % 60 == 0) size = 0;
                const uint32_t stall = rnd() % 40 == 0 ? 0x80000000u : 0;
                n_stalls += stall != 0;
                both32(at + 8 * e, size | stall | (rnd() % 60 ? 0 : 0x00010000u)); both32(at + 8 * e + 4, a);
            }
            n_lists++;
        }
        if (rnd() % 12 == 0) { ea = pe; lsa = pl; n = pn; cmd = pc; }       /* the same again */
        pe = ea; pl = lsa; pn = n; pc = cmd;
        const uint32_t eah = rnd() % 50 ? 0 : 1, tag = rnd() % 64, mask = rnd() % 3 ? 1u << (tag & 31) : rnd(), upd = rnd() % 3, ack = rnd() % 2 ? tag & 31 : 99;
        const int reps = rnd() % 500 == 0 ? 300 : 1;
        for (int q = 0; q < reps; q++) {
            uint64_t calls[2];
            for (int k = 0; k < 2; k++) {
                side(k); s_calls = 1; g_racacit_watch_img = -1; g_racacit_watch_t = 0;
                channel(k, k, MFC_LSA, lsa); channel(k, k, MFC_EAH, eah); channel(k, k, MFC_EAL, ea); channel(k, k, MFC_Size, n); channel(k, k, MFC_TagID, tag);
                channel(k, k, MFC_Cmd, cmd); channel(k, k, MFC_WrTagMask, mask); channel(k, k, MFC_WrTagUpdate, upd);
                called(9, (uint32_t)g_racacit_watch_img, (uint32_t)g_racacit_watch_t, s_ctx[k]->mfc_tag_status);
                if (ack < 32 && (s_ctx[k]->list_stall_mask & (1u << ack))) channel(k, k, MFC_WrListStallAck, ack);
                calls[k] = s_calls; leave(k);
            }
            int ok = calls[0] == calls[1] && !memcmp(s_pages[0], s_pages[1], 8192) && s_ctx[0]->list_stall_mask == s_ctx[1]->list_stall_mask;
            if (ok && (i % 256 == 0 || i == trials - 1)) { side(0); ok = same_state(); }
            if (!ok) {
                bad++;
                printf("command %ld: cmd %X lsa %X ea %X size %X tag %u eah %u image %d: calls %016llx %016llx stalled %X %X\n", i, cmd, lsa, ea, n, tag, eah, (int)s_ctx[0]->image_id,
                       (unsigned long long)calls[0], (unsigned long long)calls[1], s_ctx[0]->list_stall_mask, s_ctx[1]->list_stall_mask);
                break;
            }
        }
    }
    printf("dma: %s, %ld commands (%ld lists, %ld stall marks), %ld differ\n", bad ? "FAIL" : "ok", trials, n_lists, n_stalls, bad);
    return bad != 0;
}

/* Lists over 192 MB of main memory nobody has in a cache, and plain copies that are. */
static double now_ns(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return (double)t.QuadPart * 1e9 / (double)f.QuadPart; }
static int bench(void)
{
    enum { MEM = 0x0C000000 };
    dma_open(0);
    side(1);
    if (!VirtualAlloc(vm_base + 0x10000000u, MEM, MEM_COMMIT, PAGE_READWRITE)) return 2;
    memset(vm_base + 0x10000000u, 1, MEM); memset(g_vm_page_bitmap, 0xFF, sizeof g_vm_page_bitmap);
    s_ctx[1]->image_id = 101; s_ctx[0]->image_id = 101;
    for (int i = 0; i < 100; i++) { channel(1, 1, MFC_LSA, 0x8000 + 16u * (uint32_t)(i & 1)); channel(1, 1, MFC_EAL, 0x100); channel(1, 1, MFC_Size, 8); both32(0x100, 0); channel(1, 1, MFC_Cmd, 0x44); }
    static const uint32_t size[] = { 32, 128, 512, 2048 };
    for (int z = 0; z < 4; z++) for (int kind = 0; kind < 2; kind++) {
        double best[2] = { 1e18, 1e18 };
        for (int round = 0; round < 6; round++) for (int fast = 0; fast < 2; fast++) {
            double t = 0;
            for (int l = 0; l < 400; l++) {
                for (uint32_t e = 0; e < 16; e++) { both32(0x100 + 8 * e, size[z]); both32(0x104 + 8 * e, kind ? 0x10000000u + ((rnd32() % (MEM - 4096)) & ~127u) : 0x30000u + e * 2048u); }
                const double t0 = now_ns();
                channel(1, fast, MFC_LSA, 0x8000 + 16u * (uint32_t)(l & 1)); channel(1, fast, MFC_EAL, 0x100); channel(1, fast, MFC_Size, 128); channel(1, fast, MFC_TagID, 3);
                channel(1, fast, MFC_Cmd, 0x44); channel(1, fast, MFC_WrTagMask, 8); channel(1, fast, MFC_WrTagUpdate, 2);
                t += now_ns() - t0;
            }
            if (t / 400 < best[fast]) best[fast] = t / 400;
        }
        printf("  list of 16 x %4u bytes, %s: long way %.0f ns, short way %.0f ns\n", size[z], kind ? "cold  " : "cached", best[0], best[1]);
    }
    return 0;
}

int main(int argc, char** argv)
{
    if (argc > 1 && !strcmp(argv[1], "bench")) return bench();
    s_rng = (argc > 2 ? strtoull(argv[2], NULL, 0) : 1) * 0x9E3779B97F4A7C15ull;
    return dma(argc > 1 ? atol(argv[1]) : 200000, argc > 3 && atoi(argv[3]));
}
