/* Native versions of a few lifted game functions: scripts/android/ppu_native.py puts the calls in, and says which.
 *
 * They do what the lifted code does through the same memory: a store looks at its 128-byte line's byte in the store map
 * first (an SPU reservation, a page that is not plain memory) and takes the runtime's slow way there, line by line as the
 * lifted loop would. Anything unusual -- a range outside ordinary memory, source and destination that overlap (the
 * guest's memcpy picks its direction by address, and what it leaves then is its own) -- is left to the lifted code: return 0.
 * NEXUS_PPU_NATIVE=0 turns them off. On builds that are not Android's, NEXUS_PPU_NATIVE_CHECK=1 runs the lifted copy and
 * compares what it wrote with what the native one would have. */
#include "ppu_recomp.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#else
#include <emmintrin.h>
#endif

extern "C" {
extern uint8_t* vm_base;
extern volatile unsigned char ppu_store_map_g[];
void vm_write8(uint64_t addr, uint8_t val);
void vm_write64(uint64_t addr, uint64_t val);
}
#undef vm_write8
#undef vm_write64

static int s_on = 1, s_check;
__attribute__((constructor)) static void settings(void)
{
    const char *a = getenv("NEXUS_PPU_NATIVE"), *b = getenv("NEXUS_PPU_NATIVE_CHECK");
    if (a) s_on = atoi(a);
#if !defined(__ANDROID__)
    if (b) s_check = atoi(b);
#else
    (void)b;
#endif
}

/* ordinary memory: past the null pages, below the top of the short gate's window */
static inline bool plain(uint32_t ea, uint32_t n) { return ea >= 0x10000u && (uint64_t)ea + n <= 0xE0000000ull; }

static __attribute__((noinline, cold)) void slow_line(uint32_t d, uint32_t s, uint32_t n)
{
    while (n) {
        if (!(d & 7) && n >= 8) {
            uint64_t v; memcpy(&v, vm_base + s, 8);
            vm_write64(d, __builtin_bswap64(v));
            d += 8; s += 8; n -= 8;
        } else { vm_write8(d, vm_base[s]); d++; s++; n--; }
    }
}

static inline void copy(uint32_t d, uint32_t s, uint32_t n)
{
    uint8_t* const b = vm_base;
    const uint32_t head = 128 - (d & 127);
    if (n < head || head != 128) {                      /* up to the next line */
        const uint32_t k = n < head ? n : head;
        if (__builtin_expect(ppu_store_map_g[d >> 7], 0)) slow_line(d, s, k);
        else memcpy(b + d, b + s, k);
        d += k; s += k; n -= k;
    }
    for (; n >= 128; d += 128, s += 128, n -= 128) {    /* whole lines */
        if (__builtin_expect(ppu_store_map_g[d >> 7], 0)) { slow_line(d, s, 128); continue; }
#if defined(__aarch64__)
        const uint8x16x4_t v = vld1q_u8_x4(b + s), w = vld1q_u8_x4(b + s + 64);
        vst1q_u8_x4(b + d, v); vst1q_u8_x4(b + d + 64, w);
#else
        for (int i = 0; i < 128; i += 16) _mm_storeu_si128((__m128i*)(b + d + i), _mm_loadu_si128((const __m128i*)(b + s + i)));
#endif
    }
    if (n) {
        if (__builtin_expect(ppu_store_map_g[d >> 7], 0)) slow_line(d, s, n);
        else memcpy(b + d, b + s, n);
    }
}

#if !defined(__ANDROID__)
/* the test build: what the native copy would write, kept until the lifted one has run */
static thread_local struct { uint8_t* buf; uint32_t cap, d, n; } t_chk;
static void expect(uint32_t d, uint32_t s, uint32_t n)
{
    if (t_chk.cap < n) { free(t_chk.buf); t_chk.buf = (uint8_t*)malloc(n + 4096); t_chk.cap = n + 4096; }
    memcpy(t_chk.buf, vm_base + s, n);
    t_chk.d = d; t_chk.n = n;
}
extern "C" void nexus_ppu_native_after(ppu_context* ctx, int which)
{
    (void)ctx;
    static long long calls[2], wrong[2], bytes[2];
    if (!t_chk.n) return;
    const uint32_t n = t_chk.n;
    t_chk.n = 0;
    const long long k = __atomic_add_fetch(&calls[which], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&bytes[which], n, __ATOMIC_RELAXED);
    if (memcmp(t_chk.buf, vm_base + t_chk.d, n) && __atomic_add_fetch(&wrong[which], 1, __ATOMIC_RELAXED) <= 20)
        fprintf(stderr, "[ppu-native] copy %d of %u bytes to %08X: DIFFERS\n", which, n, t_chk.d);
    if (k % 200000 == 0 || k == 1000)
        fprintf(stderr, "[ppu-native] copy %d: checked %lld calls, %lld MB, %lld differed\n", which, k, bytes[which] >> 20, wrong[which]);
}
#endif

static inline int go(ppu_context* ctx, uint32_t d, uint32_t s, uint32_t n)
{
    if (!plain(d, n) || !plain(s, n) || (uint32_t)(d - s) < n || (uint32_t)(s - d) < n) return 0;
#if !defined(__ANDROID__)
    if (s_check) { expect(d, s, n); return 0; }
#endif
    copy(d, s, n);
    (void)ctx;
    return 1;
}

/* memcpy(r3, r4, r5): r3 comes back as a clean 32-bit address, as the guest's own leaves it */
extern "C" int nexus_ppu_native_memcpy(ppu_context* ctx)
{
    const uint64_t n = ctx->gpr[5];
    if (!s_on || n - 1 >= 0x40000000ull) return 0;
    if (!go(ctx, (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4], (uint32_t)n)) return 0;
    ctx->gpr[3] = (uint32_t)ctx->gpr[3];
    return 1;
}

/* r5 / 64 blocks of 64 bytes from r4 to r3, through four vector registers (volatile ones); lvx and stvx clear the low bits */
extern "C" int nexus_ppu_native_copy64(ppu_context* ctx)
{
    const int32_t blocks = (int32_t)ctx->gpr[5] >> 6;
    if (!s_on || blocks <= 0 || blocks > 0x400000) return 0;
    return go(ctx, (uint32_t)ctx->gpr[3] & ~15u, (uint32_t)ctx->gpr[4] & ~15u, (uint32_t)blocks * 64u);
}

/* How many whole groups of sixteen words from ea on hold neither `what` nor (zero_too) a zero, up to `groups`. */
extern "C" uint32_t nexus_ppu_native_find(uint32_t ea, uint32_t groups, uint32_t what, int zero_too)
{
    if (!s_on || !groups || !plain(ea, groups * 64u)) return 0;
    const uint8_t* p = vm_base + ea;
    const uint32_t w = __builtin_bswap32(what), z = zero_too ? 0u : w;
    uint32_t k = 0;
#if defined(__aarch64__)
    const uint32x4_t vw = vdupq_n_u32(w), vz = vdupq_n_u32(z);
    for (; k < groups; k++, p += 64) {
        const uint32x4x4_t v = vld1q_u32_x4((const uint32_t*)p);
        const uint32x4_t a = vorrq_u32(vorrq_u32(vceqq_u32(v.val[0], vw), vceqq_u32(v.val[1], vw)), vorrq_u32(vceqq_u32(v.val[2], vw), vceqq_u32(v.val[3], vw)));
        const uint32x4_t b = vorrq_u32(vorrq_u32(vceqq_u32(v.val[0], vz), vceqq_u32(v.val[1], vz)), vorrq_u32(vceqq_u32(v.val[2], vz), vceqq_u32(v.val[3], vz)));
        if (vmaxvq_u32(vorrq_u32(a, b))) break;
    }
#else
    const __m128i vw = _mm_set1_epi32((int)w), vz = _mm_set1_epi32((int)z);
    for (; k < groups; k++, p += 64) {
        __m128i m = _mm_setzero_si128();
        for (int i = 0; i < 64; i += 16) {
            const __m128i a = _mm_loadu_si128((const __m128i*)(p + i));
            m = _mm_or_si128(m, _mm_or_si128(_mm_cmpeq_epi32(a, vw), _mm_cmpeq_epi32(a, vz)));
        }
        if (_mm_movemask_epi8(m)) break;
    }
#endif
    return k;
}
