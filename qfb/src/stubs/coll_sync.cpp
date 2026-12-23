/*
 * coll_sync.cpp (sync59) -- collisione SINCRONA nativa nel thread PPU (SPU_COLL_SYNC = 0 / 1 / 2).
 *
 * func_004A34E0 = sottomissione dello SLOT sincrono (record da 160 B a [TOC+0x6CA4] = 10612D80) alle due raw SPU di collisione
 * (img 110 broad + img 111 narrow). Il chiamante (4A3E20 stadio 1, 4A3038 stadio 2, per 63DEF0) poi ATTENDE il completamento
 * (word16 rec+0xC bit 0x100, word16 rec+0x18 bit 0x8000). Questo file sostituisce func_004A34E0 (la definizione lifted e' stata
 * rinominata func_004A34E0_lifted da tools\coll_sync_ppu_patch.cmake) e, per i tipi 0..2, esegue il ticket in modo nativo nel
 * thread chiamante (spu_coll_sync.c: motore di coll53) invece di svegliare le raw SPU.
 *
 * Il "kick" del lifted e' una OR su una parola puntata da [(TOC[0x6C80] + 0x100000) + 0x10] (la linea di claim 10612E80): prima
 * |= 0x180, poi, dopo aver atteso (word & 0x40) == 0 e (*[*TOC[0x6CFC]] & 8) == 0, |= 2. Il lifted gira con quel puntatore DEVIATO
 * su una parola privata (nessuna raw SPU vede nulla), poi il puntatore e' ripristinato subito.
 *   modo 1: ticket nativo; log applicato; se rifiutato/errore -> kick vero (le raw SPU lavorano come sempre).
 *   modo 2: ticket nativo su copia, poi kick vero, attesa della chiusura delle raw SPU e confronto byte per byte del log con la memoria.
 * Il nativo non gira mai in parallelo con le raw SPU sullo stesso record (il kick e' sempre DOPO il nativo).
 */
#include "ppu_recomp.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <atomic>
#include <chrono>
#include <thread>
#ifdef _WIN32
#include <intrin.h>
#endif
/* RACiT Quest for Booty Android (2026-12-20): the submit function and its TOC slots, Tools of Destruction's by default. Quest for
 * Booty US passes func_00389D78 and 0x36E4 / 0x36C0 / 0x373C (CMakeLists.txt; the same function, every TOC offset -0x35C0). */
#ifndef COLL_SUBMIT
#define COLL_SUBMIT        func_004A34E0
#define COLL_SUBMIT_LIFTED func_004A34E0_lifted
#endif
#ifndef COLL_TOC_REC
#define COLL_TOC_REC   0x6CA4   /* the sync slot's 160-byte record */
#endif
#ifndef COLL_TOC_CLAIM
#define COLL_TOC_CLAIM 0x6C80   /* base of the claim line (+0x100000 +0x10) */
#endif
#ifndef COLL_TOC_FLAG
#define COLL_TOC_FLAG  0x6CFC   /* the word the kick waits on (bit 8) */
#endif

extern "C" {
int  spu_coll_sync_mode(void);
int  spu_coll_sync_prepare(void);
void coll_ab_tick(void);   /* 0.3.40: RZ109_BATCH, and the by-period comparison of it */
int  spu_coll_sync_prepare_state(const uint32_t* flagword);   /* 0.3.40: 1 ready, 0 not in time, -1 off (old gate) */
int  spu_coll_sync_run(uint32_t rec);
void spu_coll_sync_apply(void);
int  spu_coll_sync_compare(const uint8_t* rec_snap);
unsigned spu_coll_sync_waitms(void);
void spu_coll_sync_note(int what);
void spu_coll_sync_dbg(char* out, unsigned n);
void spu_coll_sync_dump_post(void);
int64_t sys_memory_allocate(ppu_context* ctx);
}
void COLL_SUBMIT_LIFTED(ppu_context* ctx);

namespace {

uint32_t g_dummy;            /* parola guest privata (64 KB allocati una volta) */
std::atomic<int> g_busy{0};

uint32_t dummy_word(ppu_context* ctx)
{
    if (g_dummy) return g_dummy;
    ppu_context fake;
    memset(&fake, 0, sizeof fake);
    const uint32_t out = (uint32_t)ctx->gpr[1] - 0x800u;       /* parola di scarto sotto lo sp del chiamante */
    vm_write32(out, 0);
    fake.gpr[3] = 0x10000; fake.gpr[4] = 0x200; fake.gpr[5] = out;
    sys_memory_allocate(&fake);
    g_dummy = vm_read32(out);
    fprintf(stderr, "[coll-sync] parola privata del kick a guest 0x%08X\n", g_dummy);
    return g_dummy;
}

/* OR atomica (lwarx/stwcx. come il lifted) */
void rmw_or(ppu_context* ctx, uint32_t ea, uint32_t bits)
{
    for (;;) {
        const uint32_t v = vm_read32(ea);
        ctx->reserve_addr = ea; ctx->reserve_value = v;
        const int ok = (ctx->reserve_addr == ea) && ppu_stwcx32(ea, (uint32_t)ctx->reserve_value, v | bits);
        ctx->reserve_addr = 0;
        if (ok) return;
    }
}

/* il kick del lifted: |= 0x180 ; attesa ; |= 2 */
void real_kick(ppu_context* ctx, uint32_t greal, uint32_t toc)
{
    const uint32_t fp = vm_read32(vm_read32(toc + COLL_TOC_FLAG));
    rmw_or(ctx, greal, 0x180);
    const auto k0 = std::chrono::steady_clock::now(); int said = 0;
    while ((vm_read32(greal) & 0x40u) != 0 || (vm_read32(fp) & 0x8u) != 0) {
#ifdef _WIN32
        _mm_pause();
#endif
        if (!said && std::chrono::steady_clock::now() - k0 > std::chrono::seconds(1)) {
            said = 1; fprintf(stderr, "[coll-sync] real kick stuck 1 s: flags@%08X=%08X fp@%08X=%08X\n", greal, vm_read32(greal), fp, vm_read32(fp)); fflush(stderr); }
    }
    rmw_or(ctx, greal, 2);
}

/* RACiT ToD 12/11 diagnosis: a watchdog thread prints the shared state when the main thread stays in the ORIGINAL submit
 * (COLL_SUBMIT_LIFTED) for over a second: the double-mode freezes stop there with both raw SPUs idle. */
std::atomic<long long> g_in_orig{0};   /* steady ms when the main thread entered the original submit, 0 = not in it */
std::atomic<uint32_t> g_wd_greal{0}, g_wd_rec{0};
std::atomic<int> g_wd_phase{0};            /* where the hook is: 1 diverted submit 2 prepare 3 native 4 real kick 5 wait 6 compare */
std::atomic<long long> g_wd_hook_t{0};      /* steady ms at hook entry (accepted tickets) */
void wd_start()
{
    static std::atomic<int> started{0};
    int z = 0; if (!started.compare_exchange_strong(z, 1)) return;
    std::thread([] {
        long long said_for = 0;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            long long t = g_in_orig.load();
            if (!t) t = g_wd_hook_t.load();
            if (!t || t == said_for) continue;
            const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            if (now - t < 1000) continue;
            said_for = t;
            const uint32_t g = g_wd_greal.load(), rec = g_wd_rec.load();
            { char d[512]; d[0] = 0; spu_coll_sync_dbg(d, sizeof d);
              fprintf(stderr, "[coll-sync] WATCHDOG phase %d (in original submit: %d) for %lld ms; native ctx: %s\n", g_wd_phase.load(), g_in_orig.load() != 0, now - t, d); }
            fprintf(stderr, "[coll-sync]   flags@%08X=%08X line:", g, g ? vm_read32(g) : 0);
            if (g) for (int i = 0; i < 32; i++) fprintf(stderr, "%s%08X", (i & 3) ? "" : " ", vm_read32((g & ~127u) + 4u * i));
            fprintf(stderr, "\n[coll-sync]   rec@%08X:", rec);
            if (rec) for (int i = 0; i < 40; i++) fprintf(stderr, "%s%08X", (i & 3) ? "" : " ", vm_read32(rec + 4u * i));
            fprintf(stderr, "\n"); fflush(stderr);
        }
    }).detach();
}
struct InOrig { InOrig() { g_in_orig.store(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); } ~InOrig() { g_in_orig.store(0); } };

}  // namespace

void COLL_SUBMIT(ppu_context* ctx)
{
    static const int mode = spu_coll_sync_mode();
#if defined(COLL_RING_WAIT)
    coll_ab_tick();
#endif
    if (mode == 0) { COLL_SUBMIT_LIFTED(ctx); return; }
    spu_coll_sync_note(0);
    wd_start();
    { const uint32_t t = (uint32_t)ctx->gpr[2]; g_wd_greal.store(vm_read32(vm_read32(t + COLL_TOC_CLAIM) + 0x100010u)); g_wd_rec.store(vm_read32(t + COLL_TOC_REC)); }
    /* RACiT ToD 12/11: on the lifted engine a type-2 ticket read a garbage count in the double-mode check (main thread looped for minutes
     * in img 110 func_6468): types 0..1 only unless SPU_COLL_SYNC_MAXTYPE=2.
     * RACiT QfB Android 0.3.40: default 2, as ToD Android since 2026-12-18 (that loop was the missing restart target: spu_run_until,
     * spu_coll_l2_lifted.inc, the same file here). About 3 requests a frame in the 0.3.39 runs went to the raw SPUs for this alone; the
     * ring ran types 0..2 on this engine 770048 times without a failure (qr3). SPU_COLL_SYNC_MAXTYPE=1 = the old limit. */
    static const uint32_t maxty = [] { const char* e = getenv("SPU_COLL_SYNC_MAXTYPE"); return e && *e ? (uint32_t)atoi(e) : 2u; }();
    if ((uint32_t)ctx->gpr[4] > maxty) {
        { static int n; if (n < 8) { n++; const uint32_t t = (uint32_t)ctx->gpr[2]; const uint32_t g = vm_read32(vm_read32(t + COLL_TOC_CLAIM) + 0x100010u);
            fprintf(stderr, "[coll-sync] refused type %u: flags@%08X=%08X\n", (unsigned)ctx->gpr[4], g, vm_read32(g)); fflush(stderr); } }
        spu_coll_sync_note(2); { InOrig io; COLL_SUBMIT_LIFTED(ctx); } return; }
    int expect = 0;
    if (!g_busy.compare_exchange_strong(expect, 1)) { spu_coll_sync_note(2); { InOrig io; COLL_SUBMIT_LIFTED(ctx); } return; }
    struct Unbusy { ~Unbusy() { g_busy.store(0); } } unbusy;
    const uint32_t toc = (uint32_t)ctx->gpr[2];
    const uint32_t base = vm_read32(toc + COLL_TOC_CLAIM);
    const uint32_t gaddr = base + 0x100010u;
    const uint32_t greal = vm_read32(gaddr);
    if (greal < 0x10000u || greal >= 0xE0000000u || (greal & 3u)) { spu_coll_sync_note(2); { InOrig io; COLL_SUBMIT_LIFTED(ctx); } return; }
    /* RACiT ToD 12/11: the private LS is a copy of the raw 110 LS. Copied while raw 110 runs a ring ticket (flags 0x40 = busy) it is
     * half-updated and the native ticket reads garbage (main thread looped for minutes on a bad count). Copy only when raw 110 is
     * idle and its claim line did not move during the copy. SPU_COLL_SYNC_IDLE=0 = copy at any time (old). */
    static const int idle_gate = [] { const char* e = getenv("SPU_COLL_SYNC_IDLE"); return !(e && e[0] == '0'); }();
    static std::atomic<long> c_busy{0}, c_moved{0};
    uint8_t line0[128];
    const uint32_t line = greal & ~127u;
    /* RACiT QfB Android 0.3.39: SPU_COLL_SYNC_BUSY_US=<us> (qfb.ini, default 0 = off) -- raw 110 busy: wait up to <us> for it to go idle,
     * then run the ticket natively, instead of refusing at once. A refused ticket goes to the lifted submit, whose kick waits for the same
     * idle bit and then hands the ticket to the raw SPUs (the slow path: 36 % of tickets in qn1, main thread ~40 % in collision waits).
     * The flags are only read here (no 0x180 on the real word): a long ring burst simply times out and falls back as before. */
    static const int busy_us = [] { const char* e = getenv("SPU_COLL_SYNC_BUSY_US"); const int v = e && *e ? atoi(e) : 0; return v > 0 ? v : 0; }();
    static std::atomic<long> c_bw_ok{0}, c_bw_to{0};
    /* RACiT QfB Android 0.3.40: the private LS stays right until a special ticket changes the object tables (spu_coll_sync.c), so
     * neither the idle gate nor a copy a ticket is needed. -1 = off (SPU_COLL_SYNC_STATE=0): the gate below, as before. */
    const int st = spu_coll_sync_prepare_state((const uint32_t*)(vm_base + greal));
    if (st == 0) { spu_coll_sync_note(2); { InOrig io; COLL_SUBMIT_LIFTED(ctx); } return; }
    if (st < 0) {
    if (idle_gate) {
        const uint32_t* const fw = (const uint32_t*)(vm_base + greal);
        if (busy_us > 0 && (__builtin_bswap32(__atomic_load_n(fw, __ATOMIC_ACQUIRE)) & 0x40u)) {
            const auto w0 = std::chrono::steady_clock::now();
            bool idle = false;
            while (std::chrono::steady_clock::now() - w0 < std::chrono::microseconds(busy_us)) {
                if (!(__builtin_bswap32(__atomic_load_n(fw, __ATOMIC_ACQUIRE)) & 0x40u)) { idle = true; break; }
#if defined(__aarch64__)
                __asm__ __volatile__("yield");
#elif defined(_WIN32)
                _mm_pause();
#endif
            }
            if ((((idle ? c_bw_ok : c_bw_to).fetch_add(1, std::memory_order_relaxed) + 1 + (idle ? c_bw_to : c_bw_ok).load(std::memory_order_relaxed)) & 0xFFF) == 0) {
                fprintf(stderr, "[coll-sync] busy waits (%d us): idle in time %ld, timed out %ld, refused %ld\n", busy_us, c_bw_ok.load(), c_bw_to.load(), c_busy.load()); fflush(stderr); }
        }
        memcpy(line0, vm_base + line, 128);
        if (__builtin_bswap32(__atomic_load_n(fw, __ATOMIC_ACQUIRE)) & 0x40u) { if ((c_busy.fetch_add(1) & 0x3FF) == 0) fprintf(stderr, "[coll-sync] raw 110 busy: %ld refused (moved during copy %ld; busy waits ok %ld, timed out %ld)\n", c_busy.load(), c_moved.load(), c_bw_ok.load(), c_bw_to.load()); spu_coll_sync_note(2); { InOrig io; COLL_SUBMIT_LIFTED(ctx); } return; }
    }
    if (!spu_coll_sync_prepare()) { spu_coll_sync_note(2); { InOrig io; COLL_SUBMIT_LIFTED(ctx); } return; }
    if (idle_gate && (memcmp(line0, vm_base + line, 128) != 0 || (vm_read32(greal) & 0x40u))) { c_moved.fetch_add(1); spu_coll_sync_note(2); { InOrig io; COLL_SUBMIT_LIFTED(ctx); } return; }
    }
    const uint32_t dummy = dummy_word(ctx);
    if (!dummy) { spu_coll_sync_note(2); { InOrig io; COLL_SUBMIT_LIFTED(ctx); } return; }
    spu_coll_sync_note(1);
    g_wd_hook_t.store(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    struct HookEnd { ~HookEnd() { g_wd_hook_t.store(0); g_wd_phase.store(0); } } hook_end;
    g_wd_phase.store(1);

    /* 1. il lifted prepara record, mondo e flag; il kick e l'attesa vanno sulla parola privata */
    vm_write32(dummy, 0);
    vm_write32(gaddr, dummy);
    { InOrig io; COLL_SUBMIT_LIFTED(ctx); }   /* diverted kick: watched too */
    vm_write32(gaddr, greal);
    vm_write32(dummy, 0);

    /* 2. ticket nativo sul record appena preparato (nulla e' scritto in memoria guest) */
    uint8_t* const vmb = vm_base;
    const uint32_t rec = vm_read32(toc + COLL_TOC_REC);
    uint8_t snap[160];
    memcpy(snap, vmb + rec, 160);
    const uint32_t f_before = vm_read32(greal);
    g_wd_phase.store(3);
    const int rc = spu_coll_sync_run(rec);
    { static int n; if (n < 24) { n++; fprintf(stderr, "[coll-sync] t%d type %u rc %d flags %08X -> %08X fp %08X\n", n, (unsigned)ctx->gpr[4], rc, f_before, vm_read32(greal), vm_read32(vm_read32(toc + COLL_TOC_FLAG))); fflush(stderr); } }
    if (rc == 0 && mode == 1) { spu_coll_sync_apply(); return; }

    /* 3. kick vero: le raw SPU fanno il lavoro (modo 2, o fallback del modo 1) */
    g_wd_phase.store(4);
    real_kick(ctx, greal, toc);
    g_wd_phase.store(5);
    if (rc != 0) { spu_coll_sync_note(2); return; }
    const auto t0 = std::chrono::steady_clock::now();
    for (;;) {
        const uint16_t w0 = (uint16_t)vm_read16(rec + 0xC), w18 = (uint16_t)vm_read16(rec + 0x18);
        if ((w0 & 0x100u) && (w18 & 0x8000u)) break;
        if (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count() > (long)spu_coll_sync_waitms()) {
            fprintf(stderr, "[coll-sync] wait for raw SPUs timed out: w0 %04X w18 %04X flags %08X\n", (unsigned)(uint16_t)vm_read16(rec + 0xC), (unsigned)(uint16_t)vm_read16(rec + 0x18), vm_read32(greal)); fflush(stderr);
            spu_coll_sync_note(3); return; }
#ifdef _WIN32
        _mm_pause();
#endif
    }
    g_wd_phase.store(6);
    spu_coll_sync_dump_post();
    spu_coll_sync_compare(snap);
    /* diagnosis: SPU_COLL_SYNC_SETTLE_US=<us> -- after the raw SPUs mark the ticket done, wait before the next one can copy the LS
     * (tests whether raw 110 still updates its LS state, e.g. the count at 0x2AD10, after the done bits) */
    static const int settle = [] { const char* e = getenv("SPU_COLL_SYNC_SETTLE_US"); return e ? atoi(e) : 0; }();
    if (settle > 0) { const auto s0 = std::chrono::steady_clock::now(); while (std::chrono::steady_clock::now() - s0 < std::chrono::microseconds(settle)) _mm_pause(); }
}

#if defined(COLL_RING_WAIT)
/* RACiT QfB Android 0.3.40 (2026-12-21): the main thread helps with the collision ring while it waits for its own ring ticket.
 * func_003893F8(r3 = ticket id) polls the record's done bit (+0x18, bit 0x8000). In the 0.3.39 play profile (qr3w) that was 12 % of the
 * main thread, ~2 waits of ~2 ms a frame, with raw 110 busy for 80 % of it: raw 110 takes the ring's tickets one by one and the awaited
 * one is somewhere behind. Here the main thread takes tickets off the front as well, in the order and with the rules of igCollBroadSpu
 * func_980 / 8D0 / 9E0: nothing while the flags word holds 1, 2 or 0x180; ring A first (get +0x10, put +0x14 from the flags word, 2048
 * slots at base + 0x100080), then ring B (+0x18 / +0x1C, 1024 slots at base + 0x170180); get moved on by the runtime's own stwcx., as the
 * PPU moves put on the same line. Left to raw 110: the special tickets (they write its object tables), records with flag bit 0 (they use
 * its shared result pointer), types over 2, and everything behind a special ticket that is not done yet.
 * A ticket the engine refuses after it was taken (never seen in 1.4 million) goes to the raw SPUs through the sync slot.
 * qfb.ini: QFB_RING_HELP=0 = off; QFB_RING_HELP_FAIL=<n> = every n-th ticket takes the refused way (test). */
extern "C" {
int  spu_coll_ring_help_ready(void);
int  spu_coll_ring_help_run(uint32_t rec);
void spu_coll_ring_help_figures(long* ok, long* err, double* us, long* waits, long* late);
int  coll_ab_on(const char* what);
extern volatile int g_ring_help_on;
}
void COLL_RING_WAIT_LIFTED(ppu_context* ctx);

namespace {
long s_h_calls, s_h_waits, s_h_taken, s_h_left, s_h_lost, s_h_back; double s_h_ms;
inline uint32_t rd32a(uint32_t ea) { return __builtin_bswap32(__atomic_load_n((const uint32_t*)(vm_base + ea), __ATOMIC_ACQUIRE)); }
inline uint16_t rd16a(uint32_t ea) { return __builtin_bswap16(__atomic_load_n((const uint16_t*)(vm_base + ea), __ATOMIC_ACQUIRE)); }
inline bool rec_done(uint32_t rec) { return (rd16a(rec + 0x18) & 0x8000u) != 0; }
inline void help_pause() {
#if defined(__aarch64__)
    __asm__ __volatile__("yield");
#else
    _mm_pause();
#endif
}
/* a special ticket (0xF001 / 0xF002) that raw 110 has taken but not finished: done sets 0x100 in the type */
inline bool special_open(uint32_t rec) { const uint16_t t = rd16a(rec + 0xC); return t == 0xFFFFu || ((t & 0xF000u) == 0xF000u && !(t & 0x100u)); }

/* the refused way: the record through the sync slot, on the raw SPUs, and its header back */
void help_hand_back(ppu_context* ctx, uint32_t toc, uint32_t greal, uint32_t rec, int rc)
{
    s_h_back++;
    if (s_h_back <= 8 || (s_h_back & 0xFFF) == 0) { fprintf(stderr, "[ring-help] ticket %08X type %u refused (%d): raw SPUs through the sync slot (#%ld)\n", rec, rd16a(rec + 0xC), rc, s_h_back); fflush(stderr); }
    const uint32_t slot = vm_read32(toc + COLL_TOC_REC);
    uint8_t* const v = vm_base; uint8_t keep[160];
    memcpy(keep, v + slot, 160);
    memcpy(v + slot, v + rec, 160);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    real_kick(ctx, greal, toc);
    const auto t0 = std::chrono::steady_clock::now(); bool ok = false;
    while (!(ok = (rd16a(slot + 0xC) & 0x100u) && rec_done(slot))) {
        if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(2000)) break;
        help_pause();
    }
    for (;;) {   /* as func_00389B28 after its wait: flags &= ~0x180 */
        const uint32_t f = vm_read32(greal);
        ctx->reserve_addr = greal; ctx->reserve_value = f;
        const int st = ppu_stwcx32(greal, f, f & ~0x180u);
        ctx->reserve_addr = 0;
        if (st) break;
    }
    if (!ok) { fprintf(stderr, "[ring-help] the raw SPUs did not finish ticket %08X in 2 s\n", rec); fflush(stderr); }
    memcpy(v + rec, v + slot, 0x18);
    memcpy(v + rec + 0x1A, v + slot + 0x1A, 6);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    __atomic_store_n((uint16_t*)(v + rec + 0x18), (uint16_t)(*(uint16_t*)(v + slot + 0x18) | __builtin_bswap16(0x8000u)), __ATOMIC_RELEASE);
    memcpy(v + slot, keep, 160);
}

/* one ticket off the front: true = one was run */
bool help_one(ppu_context* ctx, uint32_t toc, uint32_t base, uint32_t greal, int fail_n)
{
    if (rd32a(greal) & 0x183u) return false;
    const uint32_t A = base + 0x100080u, B = base + 0x170180u;
    uint32_t get_ea = greal + 0x10u, get = rd32a(get_ea), put = rd32a(greal + 0x14u), mask = 0x7FFu, ring = A;
    if (get > 0x7FFu || special_open(A + ((get - 1u) & 0x7FFu) * 0xA0u)) return false;
    if (get == put) {
        get_ea = greal + 0x18u; get = rd32a(get_ea); put = rd32a(greal + 0x1Cu); mask = 0x3FFu; ring = B;
        if (get == put || get > 0x3FFu || special_open(B + ((get - 1u) & 0x3FFu) * 0xA0u)) return false;
    }
    const uint32_t rec = ring + get * 0xA0u;
    if (rd16a(rec + 0xC) > 2u || (vm_base[rec + 0x20] & 1u)) { s_h_left++; return false; }
    if (spu_coll_sync_prepare_state((const uint32_t*)(vm_base + greal)) != 1) { s_h_left++; return false; }
    g_ring_help_on = 1;   /* from now on raw 110 finishes its tickets in ring order too (spu_coll_ring.inc ring_wait_prev) */
    ctx->reserve_addr = get_ea; ctx->reserve_value = get;
    const int st = ppu_stwcx32(get_ea, get, (get + 1u) & mask);
    ctx->reserve_addr = 0;
    if (!st) { s_h_lost++; return true; }   /* raw 110 took it first: look again at once */
    const int rc = (fail_n > 0 && ++s_h_taken % fail_n == 0) ? 199 : spu_coll_ring_help_run(rec);
    if (fail_n <= 0) s_h_taken++;
    if (rc) help_hand_back(ctx, toc, greal, rec, rc);
    return true;
}
}  // namespace

void COLL_RING_WAIT(ppu_context* ctx)
{
    static const int on = [] { const char* e = getenv("QFB_RING_HELP"); const int v = !(e && e[0] == '0');
        fprintf(stderr, "[ring-help] the main thread helps with the collision ring: %s\n", v ? "on" : "off"); return v; }();
    static const int fail_n = [] { const char* e = getenv("QFB_RING_HELP_FAIL"); return e ? atoi(e) : 0; }();
    const uint32_t toc = (uint32_t)ctx->gpr[2], id = (uint32_t)ctx->gpr[3];
    const uint32_t base = vm_read32(toc + COLL_TOC_CLAIM), greal = vm_read32(base + 0x100010u);
    const uint32_t rec = base + ((id >> 31) ? 0x170180u : 0x100080u) + ((id >> 19) & 0x7FFu) * 0xA0u;
    s_h_calls++;
    if (id != 2u && greal >= 0x10000u && greal < 0xE0000000u && !(greal & 3u) && vm_read32(rec + 0x38) == id && !rec_done(rec)) {
        s_h_waits++;
        const auto t0 = std::chrono::steady_clock::now();
        int expect = 0;
        if (on && spu_coll_sync_mode() == 1 && coll_ab_on("help") && spu_coll_ring_help_ready() && g_busy.compare_exchange_strong(expect, 1)) {
            /* at most 20 ms here (a missed state is then the lifted wait's, as before) */
            for (unsigned n = 0; !rec_done(rec); n++) {
                if (!help_one(ctx, toc, base, greal, fail_n)) help_pause();
                if ((n & 63u) == 63u && std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(20)) break;
            }
            g_busy.store(0);
        }
        COLL_RING_WAIT_LIFTED(ctx);
        s_h_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if ((s_h_waits & 0x3FF) == 0) {
            long ok, err, ow, ol; double us; spu_coll_ring_help_figures(&ok, &err, &us, &ow, &ol);
            fprintf(stderr, "[ring-help] calls %ld, waits %ld (mean %.2f ms); tickets run here %ld (%.1f us each), refused %ld; left to raw 110 %ld, lost to it %ld, handed back %ld; waits for the ticket before %ld (over 2 ms: %ld)\n",
                    s_h_calls, s_h_waits, s_h_ms / (double)s_h_waits, ok, us, err, s_h_left, s_h_lost, s_h_back, ow, ol); fflush(stderr);
        }
        return;
    }
    COLL_RING_WAIT_LIFTED(ctx);
}
#endif
