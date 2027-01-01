/*
 * Edge zlib inflate, completely on the host.
 *
 * Ratchet & Clank ToD streams its packed/game/game.psarc chunks through Sony's
 * Edge zlib SPU task (edgezlib_inflate_task, the only SPU ELF in the EBOOT).
 * The PPU side is edgeZlibAddInflateQueueElement (EBOOT 0x7E3FA0, called from
 * 0x616EBC for inflate and 0x6174CC for copy), which pushes a 32-byte request
 * on an LFQueue with _cellSpursLFQueuePushBody (its only caller: the `bl` at
 * 0x7E4060, so the push returns to lr = 0x7E4064). We do the task's work in the
 * push itself and never queue anything.
 *
 * Request (big-endian words, built at r1+0x70 of the 0x7E3FA0 frame, read by the
 * task's loop at LS 0x31C8..0x34FC):
 *   +00 compressed EA          +04 output EA
 *   +08 compressed bytes       +0C output bytes       (copy: equal)
 *   +10 work-to-do counter EA | bit 0 (1 inflate, 0 copy)
 *   +14 event flag EA          +18 u16 event flag bits
 *   +1A/+1C: left uninitialised by this build's PPU code and not read by this
 *            task image (no rotqbyi of those bytes), so ignored here.
 * The caller has already stepped over the 2-byte zlib header (it passes
 * stream+2), so the data is a raw deflate stream (optionally followed by the
 * Adler-32).
 *
 * Completion, from the task (0x3494..0x34A8, helper 0xA7F0 = atomic 32-bit
 * decrement returning the OLD value, 0x9308 = cellSpursEventFlagSet): per request
 * the counter is decremented by 1; only when the old value was 1 (it reached 0)
 * is the event flag set with the request's bits. A request without a counter
 * (EA 0) sets the flag unconditionally; without a flag EA nothing is set.
 *
 * TOD_ZLIB_NATIVE=0 disables the handler's work (requests are dropped as before).
 *
 * QfB 2026-12-15: the work used to be done only inside the push, on the game's loader thread (~300 MB/s with zlib:
 * a level is ~435 MB inflated, ~1.4 s of that thread). Every log line now carries the time spent and the host thread.
 * TOD_ZLIB_ASYNC=1 (off by default, to be A/B'd) hands each request to ONE worker thread that does them in push order,
 * as the single SPU task does: QfB pushes "inflate block -> ring slot" then "copy ring slot -> destination" under one
 * counter, so the copy reads the inflate's output and the order must be kept (never several workers). The counter is
 * decremented with a compare-exchange on the guest word, as the SPU's atomic DMA would.
 */
#include "ppu_recomp.h"
#include "qfb_release.h"   /* this release's addresses */
#include "ps3emu/nid.h"
#include "racacit_inflate.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <memory>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <new>
#include <thread>
#include <vector>
#include <zlib.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

extern "C" {
typedef void (*hle_ctx_fn)(ppu_context*);
void ps3_hle_register_ctx(uint32_t nid, const char* name, hle_ctx_fn fn);
void spurs_ef_set_from_spu(uint32_t flag_ea, uint16_t bits);   /* libs/spurs/cellSpurs.c */
extern uint8_t* vm_base;
}

namespace {

constexpr uint32_t kPushCallerLr = QFB_EDGEZLIB_PUSH_LR;   /* QfB: return address of the bl at 0x6C2670 in edgeZlibAddInflateQueueElement 0x6C25A8
                                                   (ToD: 0x7E4064). The request layout is the same (stw +0x70..+0x84, sth +0x88). */

std::atomic<unsigned long long> s_n, s_fail, s_bytes_in, s_bytes_out, s_work_us;
std::mutex s_counter_mtx;

unsigned long long now_us()
{
#ifdef _WIN32
    static LARGE_INTEGER f; LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (unsigned long long)(c.QuadPart / f.QuadPart * 1000000ull + c.QuadPart % f.QuadPart * 1000000ull / f.QuadPart);
#else
    timespec t; timespec_get(&t, TIME_UTC);
    return (unsigned long long)t.tv_sec * 1000000ull + (unsigned long long)t.tv_nsec / 1000ull;
#endif
}
unsigned long thread_id()
{
#ifdef _WIN32
    return (unsigned long)GetCurrentThreadId();
#else
    return 0;
#endif
}

bool enabled()
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("TOD_ZLIB_NATIVE");
        on = !(e && e[0] == '0');
    }
    return on;
}

/* A whole raw deflate block at once, in a buffer of this thread's own, then into guest memory
 * (racacit_inflate.h, from A Crack in Time: 1.6 to 1.7 times zlib's speed; the game's loader thread waits
 * for this work). -1 = not a plain, complete block that fits: zlib then decides, from the start, and nothing has been
 * written. TOD_INFLATE=0 = zlib only; =2 = both, compared, with a line in the log (slower). */
int inflate_mode_env()
{
    static const int on = [] { const char* e = getenv("TOD_INFLATE"); return e && *e ? atoi(e) : 1; }();
    return on;
}
long inflate_fast(const uint8_t* in, uint32_t in_size, uint8_t* out, uint32_t cap)
{
    struct mem { ri_state st; uint8_t in[0x10000 + RI_IN_SLACK]; uint8_t out[0x10080 + RI_OUT_SLACK]; };
    static thread_local std::unique_ptr<mem> m;
    const int on = inflate_mode_env();
    if (!on || !in_size || !cap || in_size > 0x10000 || cap > 0x10080) return -1;
    if (!m) { m.reset(new (std::nothrow) mem()); if (!m) return -1; }
    memcpy(m->in, in, in_size);                    /* the input may end where guest memory does; the decoder reads a little past it */
    memset(m->in + in_size, 0, RI_IN_SLACK);
    const int got = ri_inflate(&m->st, m->in, in_size, m->out, cap);
    if (on == 2) {
        static std::atomic<unsigned long long> n_all, n_left, n_bad;
        static thread_local std::vector<uint8_t> chk(0x10080);
        z_stream z; memset(&z, 0, sizeof z);
        int rc = -1; long zn = 0;
        if (inflateInit2(&z, -15) == Z_OK) {
            z.next_in = m->in; z.avail_in = in_size; z.next_out = chk.data(); z.avail_out = cap;
            rc = inflate(&z, Z_FINISH); zn = (long)z.total_out; inflateEnd(&z);
        }
        if (got < 0) { if (rc == Z_STREAM_END) n_left++; }
        else if (rc != Z_STREAM_END || zn != got || memcmp(chk.data(), m->out, (size_t)got)) n_bad++;
        if ((++n_all & 1023) == 0)
            fprintf(stderr, "[edgezlib] check: %llu blocks, %llu left to zlib, %llu DIFFERENT\n", n_all.load(), n_left.load(), n_bad.load());
    }
    if (got < 0) return -1;
    memcpy(out, m->out, (size_t)got);
    return got;
}

/* Inflate `in` into `out` (capacity `cap`); returns bytes produced or -1. Raw
 * deflate first (what the caller passes), then a zlib-wrapped stream. */
long inflate_any(const uint8_t* in, uint32_t in_size, uint8_t* out, uint32_t cap)
{
    const long f = inflate_fast(in, in_size, out, cap);
    if (f >= 0) return f;
    for (int wbits = -15; ; wbits = 15) {
        z_stream z;
        memset(&z, 0, sizeof z);
        if (inflateInit2(&z, wbits) != Z_OK) return -1;
        z.next_in = const_cast<Bytef*>(in);
        z.avail_in = in_size;
        z.next_out = out;
        z.avail_out = cap;
        const int rc = inflate(&z, Z_FINISH);
        const long got = (long)z.total_out;
        inflateEnd(&z);
        if (rc == Z_STREAM_END) return got;
        if (wbits == 15) return -1;
    }
}

/* Italian main menu typo: "NUOVA GIOCO" -> "NUOVO GIOCO" (same length, so no offset
 * moves). The string sits in /built/anark/frontend/anark_loc_text_tags.it.pkg
 * (IGHW, global_cached.psarc entry 44, at 0x18C3 of its single zlib block), which
 * arrives here as one inflated chunk. Replaced only where the exact original bytes
 * are found in an IGHW chunk, so other languages and versions are untouched.
 *   TOD_LOC_FIX=0 disables. */
void loc_fix(uint8_t* p, long n)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("TOD_LOC_FIX");
        on = !(e && e[0] == '0');
    }
    static const char kOld[] = "\0NUOVA GIOCO\0";   /* NUL-delimited record string */
    const size_t len = sizeof kOld - 1;
    if (!on || n < 0x1000 || n > 0x10000 || memcmp(p, "IGHW", 4)) return;
    for (long i = 0; i + (long)len <= n; i++) {
        if (memcmp(p + i, kOld, len)) continue;
        p[i + 1 + 4] = 'O';   /* NUOVA -> NUOVO */
        static std::atomic<bool> s_logged{false};
        if (!s_logged.exchange(true)) fprintf(stderr, "[loc-fix] applied (NUOVA GIOCO -> NUOVO GIOCO, +0x%lX)\n", i + 1);
        return;
    }
}

struct zjob { uint32_t w[8]; uint32_t lr; unsigned long long n; };

/* the guest's big-endian counter word, decremented atomically; returns the old value */
uint32_t counter_dec(uint32_t ea)
{
    std::lock_guard<std::mutex> g(s_counter_mtx);
    std::atomic_ref<uint32_t> word(*reinterpret_cast<uint32_t*>(vm_base + ea));
    uint32_t raw = word.load();
    for (;;) {
        const uint32_t old = __builtin_bswap32(raw);
        if (old == 0) return 0;
        if (word.compare_exchange_weak(raw, __builtin_bswap32(old - 1u))) return old;
    }
}

void do_job(const zjob& j)
{
    const uint32_t* w = j.w;
    const uint32_t in_ea = w[0], out_ea = w[1], in_size = w[2], out_size = w[3];
    const uint32_t counter_ea = w[4] & ~3u, flag_ea = w[5];
    const bool inflate_mode = (w[4] & 1u) != 0;
    const uint16_t bits = (uint16_t)(w[6] >> 16);

    const unsigned long long t0 = now_us();
    bool ok = true;
    long produced = 0;
    if (in_size > 0x10000 || out_size > 0x10080) ok = false;   /* limits the task enforces */
    else if (inflate_mode) {
        produced = inflate_any(vm_base + in_ea, in_size, vm_base + out_ea, out_size);
        ok = produced >= 0;
        (void)loc_fix;   /* ToD's Italian menu-text fix is not applied to Quest for Booty */
    } else {
        memmove(vm_base + out_ea, vm_base + in_ea, in_size < out_size ? in_size : out_size);
        produced = (long)(in_size < out_size ? in_size : out_size);
    }
    s_work_us += now_us() - t0;
    if (!ok) s_fail++;
    s_bytes_in += in_size;
    s_bytes_out += produced > 0 ? (unsigned long long)produced : 0;

    const unsigned long long n = j.n;
    if (n <= 8 || !ok || n % 500 == 0)
        fprintf(stderr,
                "[edgezlib] #%llu %s in=0x%08X(%u) out=0x%08X(%u) -> %ld%s cnt=0x%08X flag=0x%08X bits=0x%04X lr=0x%08X"
                "  [total %.1f MB -> %.1f MB, %llu failed, %.0f ms of work, thread %lu]\n",
                n, inflate_mode ? "inflate" : "copy", in_ea, in_size, out_ea, out_size, produced,
                ok ? "" : " FAILED (completing anyway)", w[4], flag_ea, bits, j.lr,
                (double)s_bytes_in.load() / 1048576.0, (double)s_bytes_out.load() / 1048576.0, s_fail.load(),
                (double)s_work_us.load() / 1000.0, thread_id());

    /* Completion, as the task does it: counter - 1, flag set when it hits 0. */
    bool set_flag = true;
    if (counter_ea) {
        const uint32_t old = counter_dec(counter_ea);
        if (old == 0) {
            static std::atomic<int> s_u{0};
            if (s_u++ < 4) fprintf(stderr, "[edgezlib] counter 0x%08X already 0 (task would assert)\n", counter_ea);
            set_flag = false;
        } else {
            set_flag = (old == 1);
        }
    }
    if (set_flag && flag_ea) spurs_ef_set_from_spu(flag_ea, bits);
}

/* TOD_ZLIB_ASYNC=1: one worker, push order (see the top of the file) */
bool async_on()
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("TOD_ZLIB_ASYNC");
        on = (e && e[0] == '1') ? 1 : 0;
        if (on) fprintf(stderr, "[edgezlib] TOD_ZLIB_ASYNC=1: requests done by one worker thread, in push order\n");
    }
    return on;
}
std::mutex s_q_mtx;
std::condition_variable s_q_cv;
std::deque<zjob> s_q;
void worker()
{
    for (;;) {
        zjob j;
        {
            std::unique_lock<std::mutex> lk(s_q_mtx);
            s_q_cv.wait(lk, [] { return !s_q.empty(); });
            j = s_q.front();
        }
        do_job(j);
        {
            std::lock_guard<std::mutex> lk(s_q_mtx);
            s_q.pop_front();   /* popped only once done: an empty queue means every request is complete */
        }
    }
}

void push_body(ppu_context* ctx)
{
    const uint32_t q = (uint32_t)ctx->gpr[3];
    const uint32_t src = (uint32_t)ctx->gpr[4];
    const uint32_t lr = (uint32_t)ctx->lr;
    ctx->gpr[3] = 0;   /* CELL_OK */

    static std::atomic<bool> s_unknown_logged{false};
    if (!enabled()) return;
    if (!q || !src || lr != kPushCallerLr) {
        if (!s_unknown_logged.exchange(true))
            fprintf(stderr, "[edgezlib] push to unknown queue q=0x%08X src=0x%08X lr=0x%08X dropped (CELL_OK)\n", q, src, lr);
        return;
    }

    zjob j;
    for (int i = 0; i < 8; i++) j.w[i] = vm_read32(src + 4u * i);   /* the request is copied: the caller's frame goes away */
    j.lr = lr;
    j.n = ++s_n;
    if (!async_on()) { do_job(j); return; }
    static std::once_flag s_started;
    std::call_once(s_started, [] { std::thread(worker).detach(); });
    {
        std::lock_guard<std::mutex> lk(s_q_mtx);
        s_q.push_back(j);
    }
    s_q_cv.notify_one();
}

}  // namespace

extern "C" void tod_register_edgezlib(void)
{
    ps3_hle_register_ctx(ps3_compute_nid("_cellSpursLFQueuePushBody"), "_cellSpursLFQueuePushBody", push_body);
}
