/* racacit_native_rand.h -- 2026-12-24: x86 forms of the random numbers of job_B68E80 (effects). spu_recomp.c calls them at
 * the start of the two functions.
 *
 * The numbers are a Mersenne twister's (MT19937). Each effect starts it afresh from its own seed, 624 steps, turns the
 * whole table over once and takes 4 numbers (0x1AA48); more come one by one (0x1A518). Lifted, every step stores a word
 * into a quadword and loads it back for the next: 1.2 ms a frame in a fight, the dearest SPU loop left. Here the table
 * is made in registers and written once.
 *
 * What is the same as lifted: every byte of local store (table, place, the 4 numbers at 0x22050, the three quadwords
 * saved below and above the stack pointer), all of r3, r0, r1, r80-r127, pc and the way out (tests/test_native_rand.c).
 * No caller reads another register the functions change. The lifted code runs when an interrupt waits, when the job's
 * two shuffle tables are others, when the stack lies on the table, or when the generator was never started (place 625).
 * RACACIT_NATIVE_RAND=0 turns the forms off. */
#ifndef RACACIT_NATIVE_RAND_H
#define RACACIT_NATIVE_RAND_H
#if SPU_X86 && SPU_LS_VEC && !SPU_LS_DIAG
#include <stdlib.h>
#include <string.h>
#ifndef RACACIT_RAND_COUNT
#define RACACIT_RAND_COUNT(i) ((void)0)    /* the test counts the calls taken */
#endif
#if defined(RACACIT_RAND_SWITCH)
#define racacit_rand_on() (RACACIT_RAND_SWITCH)
#else
static int racacit_rand_on(void)
{
    static int s_on = -1;
    int v = __atomic_load_n(&s_on, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0, 0)) {
        const char* e = getenv("RACACIT_NATIVE_RAND");
        v = (e && e[0] == '0') ? 0 : 1;
        __atomic_store_n(&s_on, v, __ATOMIC_RELAXED);
    }
    return v;
}
#endif
#define RR_TAB 0x1E580u                    /* 624 words, then the place of the next one */
#define RR_POS 0x1EF40u
static const uint8_t s_racacit_rand_1dc40[16] = { 4,5,6,7, 8,9,10,11, 12,13,14,15, 16,17,18,19 };
static const uint8_t s_racacit_rand_1d6b0[16] = { 0,1,2,3, 4,5,6,7, 8,9,10,11, 16,17,18,19 };

static inline __attribute__((always_inline)) int racacit_rand_ok(const spu_context* ctx, const uint8_t* ls)
{
    return !(ctx->int_enable && (ctx->event_status & ctx->event_mask)) && racacit_rand_on() && !(ctx->gpr[1]._u32[0] & 15u)
        && !memcmp(ls + 0x1DC40, s_racacit_rand_1dc40, 16) && !memcmp(ls + 0x1D6B0, s_racacit_rand_1d6b0, 16);
}
static inline __attribute__((always_inline)) uint32_t racacit_rand_get(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline __attribute__((always_inline)) void racacit_rand_put(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }

/* the table turned over once; t has room for one word more */
static inline __attribute__((always_inline)) void racacit_rand_turn(uint32_t* t)
{
    const __m128i top = _mm_set1_epi32((int)0x80000000u), one = _mm_set1_epi32(1), a = _mm_set1_epi32((int)0x9908B0DFu), zero = _mm_setzero_si128();
#define RR_STEP(i, from) do { \
        const __m128i x = _mm_load_si128((const __m128i*)(t + (i))), n = _mm_loadu_si128((const __m128i*)(t + (i) + 1)); \
        const __m128i y = _mm_or_si128(_mm_and_si128(x, top), _mm_andnot_si128(top, n)); \
        const __m128i odd = _mm_sub_epi32(zero, _mm_and_si128(y, one)); \
        _mm_store_si128((__m128i*)(t + (i)), _mm_xor_si128(_mm_xor_si128(_mm_loadu_si128((const __m128i*)(t + (from))), _mm_srli_epi32(y, 1)), _mm_and_si128(odd, a))); \
    } while (0)
    int i = 0;
    for (; i < 224; i += 4) RR_STEP(i, i + 397);
    t[624] = t[0];                         /* the word after the last is the first, new already */
    RR_STEP(224, 621);
    for (i = 228; i < 624; i += 4) RR_STEP(i, i - 227);
#undef RR_STEP
}
static inline __attribute__((always_inline)) __m128i racacit_rand_mix(__m128i y)
{
    y = _mm_xor_si128(y, _mm_srli_epi32(y, 11));
    y = _mm_xor_si128(y, _mm_and_si128(_mm_slli_epi32(y, 7), _mm_set1_epi32((int)0x9D2C5680u)));
    y = _mm_xor_si128(y, _mm_and_si128(_mm_slli_epi32(y, 15), _mm_set1_epi32((int)0xEFC60000u)));
    return _mm_xor_si128(y, _mm_srli_epi32(y, 18));
}
static inline __attribute__((always_inline)) void racacit_rand_write(uint8_t* ls, const uint32_t* t)
{
    for (int i = 0; i < 624; i += 4) _mm_storeu_si128((__m128i*)(ls + RR_TAB + 4 * i), spu_ls_bswap_words(_mm_load_si128((const __m128i*)(t + i))));
}

/* 0x1AA48: start from the seed in r3, 4 numbers to 0x22050 */
static __attribute__((noinline)) int racacit_rand_1aa48(spu_context* SPU_RESTRICT ctx)
{
    uint8_t* const ls = SPU_LS_BASE(ctx);
    const uint32_t sp = ctx->gpr[1]._u32[0] & SPU_LS_MASK;
    if (!racacit_rand_ok(ctx, ls) || sp < 0x30 || sp + 0x20 > SPU_LS_SIZE || (sp + 0x20 > 0x1D6B0 && sp - 0x30 < 0x22060)) return 0;
    RACACIT_RAND_COUNT(0);
    _Alignas(16) uint32_t t[628];
    uint32_t x = ctx->gpr[3]._u32[0];
    t[0] = x;
    for (uint32_t i = 1; i < 624; i++) { x = (x ^ x >> 30) * 0x6C078965u + i; t[i] = x; }
    racacit_rand_turn(t);
    spu_ls_write128(ctx, sp + 0x10, ctx->gpr[0]);
    spu_ls_write128(ctx, sp - 0x10, ctx->gpr[80]);
    spu_ls_write128(ctx, sp - 0x30, ctx->gpr[1]);
    racacit_rand_write(ls, t);
    racacit_rand_put(ls + RR_POS, 4);
    const __m128i four = racacit_rand_mix(_mm_load_si128((const __m128i*)t));
    _mm_storeu_si128((__m128i*)(ls + 0x22050), spu_ls_bswap_words(four));
    _mm_storeu_si128((__m128i*)ctx->gpr[3]._u32, _mm_shuffle_epi32(four, _MM_SHUFFLE(2, 1, 0, 3)));   /* as the last of 4 calls leaves it */
    return 1;
}

/* 0x1A518: the next number in r3 */
static __attribute__((noinline)) int racacit_rand_1a518(spu_context* SPU_RESTRICT ctx)
{
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint32_t at = racacit_rand_get(ls + RR_POS);
    if (!racacit_rand_ok(ctx, ls) || (int32_t)at < 0 || at == 625) return 0;
    RACACIT_RAND_COUNT(1);
    if (at > 623) {
        _Alignas(16) uint32_t t[628];
        for (int i = 0; i < 624; i += 4) _mm_store_si128((__m128i*)(t + i), spu_ls_bswap_words(_mm_loadu_si128((const __m128i*)(ls + RR_TAB + 4 * i))));
        racacit_rand_turn(t);
        racacit_rand_write(ls, t);
        at = 0;
    }
    racacit_rand_put(ls + RR_POS, at + 1);
    uint32_t q[8];                         /* the quadword of the number, turned until it is in front */
    const __m128i v = spu_ls_bswap_words(_mm_loadu_si128((const __m128i*)(ls + RR_TAB + (4 * at & ~15u))));
    _mm_storeu_si128((__m128i*)q, v); _mm_storeu_si128((__m128i*)(q + 4), v);
    const uint32_t k = at & 3u;
    _mm_storeu_si128((__m128i*)ctx->gpr[3]._u32, racacit_rand_mix(_mm_setr_epi32((int)q[k], (int)q[k + 1], (int)q[k + 2], (int)q[k + 3])));
    return 1;
}
#undef RR_TAB
#undef RR_POS
#else
#define racacit_rand_1aa48(ctx) 0
#define racacit_rand_1a518(ctx) 0
#endif
#endif
