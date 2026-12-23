/* The interpreter's differential test: this file is compiled for the PC and for
 * the PS3's processor, at several optimisation levels, and both must report the
 * same values. Only defined behaviour, and nothing that depends on byte order
 * unless the bytes are put in order first. */
#include <stdarg.h>
#include <stdint.h>

typedef void (*Emit)(void* u, const char* name, uint64_t v);

static uint64_t s_rng;
static uint64_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return s_rng; }
/* Values at the edges as often as anywhere else. */
static uint64_t pick(void)
{
    static const uint64_t edge[] = { 0, 1, 2, 31, 32, 63, 64, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x7FFFFFFF, 0x80000000u, 0xFFFFFFFFu,
        0x100000000ull, 0x7FFFFFFFFFFFFFFFull, 0x8000000000000000ull, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFF80000000ull, 0xFFFFFFFFFFFF8000ull };
    const uint64_t r = rnd();
    return r & 1 ? edge[(r >> 8) % (sizeof edge / sizeof *edge)] : r & 2 ? rnd() : rnd() >> (r >> 8 & 63);
}
static uint64_t mix(uint64_t h, uint64_t v) { h ^= v; h *= 0x100000001B3ull; return h ^ h >> 29; }
static uint64_t dbits(double d) { uint64_t u; if (d != d) return 0x7FF8; __builtin_memcpy(&u, &d, 8); return u; }
static uint64_t fbits(float f) { uint32_t u; if (f != f) return 0x7FC0; __builtin_memcpy(&u, &f, 4); return u; }
#define NOINLINE __attribute__((noinline))

static NOINLINE uint64_t ints(int n)
{
    uint64_t h = 1;
    for (int i = 0; i < n; i++) {
        const uint64_t a = pick(), b = pick();
        const uint32_t x = (uint32_t)a, y = (uint32_t)b;
        h = mix(h, a + b); h = mix(h, a - b); h = mix(h, a * b); h = mix(h, x * y); h = mix(h, (uint64_t)x * y);
        h = mix(h, (uint64_t)((int64_t)(int32_t)x * (int32_t)y));
        if (b) { h = mix(h, a / b); h = mix(h, a % b); if (!(b == ~0ull)) { h = mix(h, (uint64_t)((int64_t)a / (int64_t)b)); h = mix(h, (uint64_t)((int64_t)a % (int64_t)b)); } }
        if (y) { h = mix(h, x / y); h = mix(h, x % y); if (y != ~0u) { h = mix(h, (uint32_t)((int32_t)x / (int32_t)y)); h = mix(h, (uint32_t)((int32_t)x % (int32_t)y)); } }
        h = mix(h, a & b); h = mix(h, a | ~b); h = mix(h, ~(a ^ b)); h = mix(h, a & ~b); h = mix(h, ~(a | b)); h = mix(h, ~(a & b)); h = mix(h, a ^ b);
        h = mix(h, a << (b & 63)); h = mix(h, a >> (b & 63)); h = mix(h, (uint64_t)((int64_t)a >> (b & 63)));
        h = mix(h, x << (y & 31)); h = mix(h, x >> (y & 31)); h = mix(h, (uint32_t)((int32_t)x >> (y & 31)));
        h = mix(h, x << 7 | x >> 25); h = mix(h, a << 23 | a >> 41); h = mix(h, (x >> 5 & 0x3FF) | (y & ~0x3FFu));
        h = mix(h, (uint64_t)((int64_t)a >> 17)); h = mix(h, (uint32_t)((int32_t)x >> 9)); h = mix(h, (a >> 12 & 0xFFFFF) << 3);
        h = mix(h, (uint64_t)((int64_t)a / 7)); h = mix(h, a / 1000); h = mix(h, x / 10); h = mix(h, (uint32_t)((int32_t)x / -16)); h = mix(h, (uint64_t)((int64_t)a / 256));
        h = mix(h, (a < b) | ((int64_t)a < (int64_t)b) << 1 | (x < y) << 2 | ((int32_t)x < (int32_t)y) << 3 | (a == b) << 4 | (x == y) << 5 | ((int32_t)x > 100) << 6 | (x > 100) << 7);
        h = mix(h, (uint64_t)(int64_t)(int8_t)a); h = mix(h, (uint64_t)(int64_t)(int16_t)a); h = mix(h, (uint64_t)(int64_t)(int32_t)a); h = mix(h, (uint8_t)a); h = mix(h, (uint16_t)a);
        h = mix(h, x ? (uint64_t)__builtin_clz(x) : 99); h = mix(h, a ? (uint64_t)__builtin_clzll(a) : 99); h = mix(h, a ? (uint64_t)__builtin_ctzll(a) : 99); h = mix(h, (uint64_t)__builtin_popcountll(a));
        h = mix(h, __builtin_bswap32(x)); h = mix(h, __builtin_bswap64(a)); h = mix(h, __builtin_bswap16((uint16_t)x));
        const unsigned __int128 w = (unsigned __int128)a * b + a; h = mix(h, (uint64_t)(w >> 64)); h = mix(h, (uint64_t)w);
        const __int128 s = (__int128)(int64_t)a * (int64_t)b - b; h = mix(h, (uint64_t)(s >> 64)); h = mix(h, (uint64_t)(s >> 37));
        const unsigned __int128 t = ((unsigned __int128)a << 64 | b) - ((unsigned __int128)b << 64 | a); h = mix(h, (uint64_t)(t >> 64)); h = mix(h, (uint64_t)t);
        h = mix(h, (uint64_t)(a > b ? a : b)); h = mix(h, (uint64_t)((int32_t)x < 0 ? -(int64_t)(int32_t)x : x));
    }
    return h;
}

static double dval(void)
{
    static const double e[] = { 0.0, -0.0, 1.0, -1.0, 0.5, 1.5, 2.5, -2.5, 3.0, 1e10, -1e10, 1e300, -1e300, 1e-300, 2147483647.0, 2147483648.0, -2147483648.0, 1.0 / 3.0, 16777217.0 };
    const uint64_t r = rnd();
    return r & 1 ? e[(r >> 8) % (sizeof e / sizeof *e)] : ((double)(int64_t)rnd()) * (r & 2 ? 1e-15 : 1e-3);
}
static NOINLINE uint64_t doubles(int n)
{
    uint64_t h = 2;
    for (int i = 0; i < n; i++) {
        const double a = dval(), b = dval(), c = dval();
        h = mix(h, dbits(a + b)); h = mix(h, dbits(a - b)); h = mix(h, dbits(a * b)); h = mix(h, dbits(a / b)); h = mix(h, dbits(-a)); h = mix(h, dbits(__builtin_fabs(b)));
        h = mix(h, dbits(__builtin_fma(a, b, c))); h = mix(h, dbits(__builtin_fma(a, b, -c))); h = mix(h, dbits(-__builtin_fma(a, b, c))); h = mix(h, dbits(-__builtin_fma(a, b, -c)));
        h = mix(h, fbits((float)a)); h = mix(h, (a < b) | (a <= b) << 1 | (a == b) << 2 | (a != b) << 3 | (a > b) << 4 | (a >= b) << 5);
        if (a > -2e9 && a < 2e9) { h = mix(h, (uint32_t)(int32_t)a); }
        if (a > -9e18 && a < 9e18) h = mix(h, (uint64_t)(int64_t)a);
        if (a >= 0 && a < 4e9) h = mix(h, (uint32_t)a);
        h = mix(h, dbits((double)(int32_t)pick())); h = mix(h, dbits((double)(uint32_t)pick())); h = mix(h, dbits((double)(int64_t)(pick() >> 12)));
        h = mix(h, dbits(a < 0 ? c : b)); h = mix(h, dbits(a > b ? a : b));
        h = mix(h, dbits((a - b) / (c == 0 ? 1.0 : c)));
        const double z = (a - a) / (a - a); h = mix(h, (z < a) | (z == z) << 1 | (z != z) << 2 | !(z >= a) << 3);
    }
    return h;
}
static NOINLINE uint64_t floats(int n)
{
    uint64_t h = 3;
    for (int i = 0; i < n; i++) {
        const float a = (float)dval(), b = (float)dval(), c = (float)dval();
        h = mix(h, fbits(a + b)); h = mix(h, fbits(a - b)); h = mix(h, fbits(a * b)); h = mix(h, fbits(a / b)); h = mix(h, dbits(a));
        h = mix(h, fbits(-a)); h = mix(h, (a < b) | (a == b) << 1 | (a > b) << 2);
        if (a > -2e9f && a < 2e9f) h = mix(h, (uint32_t)(int32_t)a);
        h = mix(h, fbits((float)(int32_t)pick()));
        h = mix(h, fbits((a - b) * c));
    }
    return h;
}

/* Loops the compiler turns into vector code at -O2 and above. */
static uint32_t A[64], B[64], C[64]; static float F[64], G[64], H[64]; static uint8_t P[256], Q[256], R[256]; static int16_t S[128], T[128], U[128];
static NOINLINE void v_u32(uint32_t k) { for (int i = 0; i < 64; i++) C[i] = (A[i] + B[i]) ^ (A[i] << 3) ^ (B[i] >> 5) ^ k; }
static NOINLINE void v_mul(void) { for (int i = 0; i < 64; i++) C[i] += A[i] * B[i]; }
static NOINLINE void v_cmp(void) { for (int i = 0; i < 64; i++) C[i] = (int32_t)A[i] > (int32_t)B[i] ? A[i] : B[i] + 1; }
static NOINLINE void v_umin(void) { for (int i = 0; i < 64; i++) C[i] = A[i] < B[i] ? A[i] : B[i]; }
static NOINLINE void v_flt(float k) { for (int i = 0; i < 64; i++) H[i] = F[i] * k + G[i]; }
static NOINLINE void v_fsub(void) { for (int i = 0; i < 64; i++) H[i] = F[i] - G[i] * F[i]; }
static NOINLINE void v_fsel(void) { for (int i = 0; i < 64; i++) H[i] = F[i] > G[i] ? F[i] : -G[i]; }
static NOINLINE void v_cvt(void) { for (int i = 0; i < 64; i++) { C[i] = (uint32_t)(int32_t)F[i]; H[i] = (float)(int32_t)A[i]; } }
static NOINLINE void v_u8(void) { for (int i = 0; i < 256; i++) R[i] = (uint8_t)((P[i] + Q[i] + 1) >> 1) ^ (uint8_t)(P[i] - Q[i]); }
static NOINLINE void v_s16(void) { for (int i = 0; i < 128; i++) U[i] = (int16_t)(S[i] * T[i] + (S[i] > T[i] ? S[i] : T[i])); }
static NOINLINE uint32_t v_sum(void) { uint32_t s = 0; for (int i = 0; i < 256; i++) s += P[i]; return s; }
static NOINLINE int32_t v_dot(void) { int32_t s = 0; for (int i = 0; i < 128; i++) s += S[i] * (T[i] >> 4); return s; }
static NOINLINE void v_widen(void) { for (int i = 0; i < 128; i++) C[i & 63] += (uint32_t)(int32_t)S[i]; for (int i = 0; i < 128; i++) U[i] = (int16_t)P[i]; for (int i = 0; i < 128; i++) R[i] = (uint8_t)S[i]; }
static NOINLINE void v_rev(void) { for (int i = 0; i < 64; i++) C[i] = A[63 - i]; for (int i = 0; i < 32; i++) { C[2 * i] ^= B[i]; C[2 * i + 1] += B[32 + i]; } }
static NOINLINE void v_unaligned(int o) { for (int i = 0; i < 40; i++) C[i + o] = A[i] + B[i + 3]; }
static NOINLINE uint64_t vectors(int n)
{
    uint64_t h = 4;
    for (int k = 0; k < n; k++) {
        for (int i = 0; i < 64; i++) { A[i] = (uint32_t)pick(); B[i] = (uint32_t)pick(); C[i] = (uint32_t)i; F[i] = (float)(int32_t)(rnd() >> 44) * 0.37f - 3000.0f; G[i] = (float)(int32_t)(rnd() >> 48) * -0.11f; }
        for (int i = 0; i < 256; i++) { P[i] = (uint8_t)pick(); Q[i] = (uint8_t)pick(); }
        for (int i = 0; i < 128; i++) { S[i] = (int16_t)pick(); T[i] = (int16_t)pick(); }
#define HC for (int i = 0; i < 64; i++) h = mix(h, C[i])
#define HH for (int i = 0; i < 64; i++) h = mix(h, fbits(H[i]))
        v_u32((uint32_t)k); HC; v_mul(); HC; v_cmp(); HC; v_umin(); HC; v_flt(1.75f); HH; v_fsub(); HH; v_fsel(); HH; v_cvt(); HC; HH;
        v_u8(); for (int i = 0; i < 256; i++) h = mix(h, R[i]);
        v_s16(); for (int i = 0; i < 128; i++) h = mix(h, (uint16_t)U[i]);
        h = mix(h, v_sum()); h = mix(h, (uint32_t)v_dot());
        v_widen(); HC; for (int i = 0; i < 128; i++) h = mix(h, (uint16_t)U[i]); for (int i = 0; i < 128; i++) h = mix(h, R[i]);
        v_rev(); HC; v_unaligned(k & 15); HC;
    }
    return h;
}

/* Calls: many arguments, on the stack too, varargs, structs, function pointers, recursion, a jump table. */
typedef struct { uint32_t a; uint16_t b; uint8_t c; double d; float e[3]; } Mixed;
static NOINLINE uint64_t many(int a, int64_t b, float c, double d, uint8_t e, int f, int g, int h, int i, int64_t j, double k, float l, Mixed m, int n)
{ return mix(mix(mix((uint64_t)(int64_t)a + (uint64_t)b, dbits(c * d)), (uint64_t)(e + f * 2 + g * 3 + h * 4 + i * 5) + (uint64_t)j), dbits(k + l + m.d + m.e[2]) + m.a + m.b + m.c + (uint64_t)(int64_t)n); }
static NOINLINE Mixed make(uint32_t s) { Mixed m = { s, (uint16_t)(s * 7), (uint8_t)(s >> 3), s * 0.5, { s * 1.0f, s * 2.0f, s * 3.0f } }; return m; }
static NOINLINE uint64_t sumv(const char* f, ...)
{
    va_list ap; va_start(ap, f); uint64_t h = 5;
    for (; *f; f++) switch (*f) { case 'i': h = mix(h, (uint64_t)(int64_t)va_arg(ap, int)); break; case 'l': h = mix(h, va_arg(ap, uint64_t)); break; case 'd': h = mix(h, dbits(va_arg(ap, double))); break; }
    va_end(ap); return h;
}
static int add1(int x) { return x + 1; } static int twice(int x) { return x * 2; } static int neg(int x) { return -x; }
static int (*const s_fn[3])(int) = { add1, twice, neg };
static NOINLINE uint32_t ack(uint32_t m, uint32_t n) { return m == 0 ? n + 1 : n == 0 ? ack(m - 1, 1) : ack(m - 1, ack(m, n - 1)); }
static NOINLINE uint32_t table(uint32_t x, uint32_t v)
{
    switch (x) { case 0: return v + 3; case 1: return v * 5; case 2: return v ^ 0x55; case 3: return v >> 3; case 4: return ~v; case 5: return v << 9; case 6: return v - 77; case 7: return v / 9; case 8: return v | 0x8001; case 9: return v % 13; default: return 0; }
}
static NOINLINE uint64_t calls(int n)
{
    uint64_t h = 6;
    for (int i = 0; i < n; i++) {
        const uint32_t r = (uint32_t)pick(); const Mixed m = make(r & 0xFFFFF);
        h = mix(h, many((int)r, (int64_t)pick(), 1.25f, 2.5, (uint8_t)r, i, i + 1, i + 2, i + 3, (int64_t)pick(), 0.125, 8.5f, m, -i));
        h = mix(h, sumv("idlidlidlidddddddddddddd", i, 1.5, pick(), -i, 2.5, pick(), 7, 3.5, pick(), 9, 1., 2., 3., 4., 5., 6., 7., 8., 9., 10., 11., 12., 13., 14.));
        h = mix(h, (uint32_t)s_fn[r % 3](i)); h = mix(h, table((uint32_t)i % 12, r));
    }
    return mix(h, ack(2, 5));
}

/* Memory: all sizes, unaligned, copies, atomics. */
static uint8_t s_buf[512];
static NOINLINE uint64_t memory(int n)
{
    uint64_t h = 7;
    for (int i = 0; i < n; i++) {
        uint8_t* p = s_buf + (rnd() & 63); const uint64_t v = pick();
        *(uint8_t*)p = (uint8_t)v; uint16_t a = (uint16_t)v; uint32_t b = (uint32_t)v; float f = (float)(int32_t)b; double d = (double)f * 1.1;
        __builtin_memcpy(p + 1, &a, 2); __builtin_memcpy(p + 5, &b, 4); __builtin_memcpy(p + 11, &v, 8); __builtin_memcpy(p + 21, &f, 4); __builtin_memcpy(p + 30, &d, 8);
        __builtin_memmove(s_buf + 200 + (i & 31), p, 57);
        __builtin_memcpy(&a, p + 1, 2); __builtin_memcpy(&b, p + 5, 4); uint64_t w; __builtin_memcpy(&w, p + 11, 8); __builtin_memcpy(&f, s_buf + 200 + (i & 31) + 21, 4); __builtin_memcpy(&d, p + 30, 8);
        h = mix(h, a); h = mix(h, (uint64_t)(int64_t)(int16_t)a); h = mix(h, b); h = mix(h, (uint64_t)(int64_t)(int32_t)b); h = mix(h, w); h = mix(h, fbits(f)); h = mix(h, dbits(d));
        if ((i & 7) == 7) { __builtin_memset(s_buf + (i & 127), i, 150); h = mix(h, s_buf[(i & 127) + rnd() % 150]); }
    }
    static uint32_t x; static uint64_t y;
    for (int i = 0; i < 50; i++) {
        h = mix(h, __atomic_fetch_add(&x, 3, __ATOMIC_SEQ_CST)); h = mix(h, __atomic_exchange_n(&y, (uint64_t)i << 33, __ATOMIC_ACQ_REL));
        uint32_t e = 3u * (uint32_t)(i + 1) + (i & 1); h = mix(h, (uint64_t)__atomic_compare_exchange_n(&x, &e, x, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)); h = mix(h, e);
    }
    return h;
}

void compute(Emit emit, void* u, uint64_t seed)
{
    s_rng = seed;
    emit(u, "ints", ints(300)); emit(u, "doubles", doubles(300)); emit(u, "floats", floats(300));
    emit(u, "vectors", vectors(12)); emit(u, "calls", calls(100)); emit(u, "memory", memory(300));
}
