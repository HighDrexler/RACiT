/* tools/ps3recomp/libs/spurs/racacit_inflate.h against zlib: the same bytes, or a refusal.
 *   test_inflate rand <n>            n random streams (zlib's own deflate, every level and strategy),
 *                                    and each again damaged: refused, or what zlib makes of it
 *   test_inflate psarc <file> [MB]   the segments of a game archive (nothing of it is printed or kept)
 *   test_inflate time <file> [MB]    both on the same segments, MB/s; -DSYSZ: the system's zlib as well
 * Build with tools/zlib's *.c. Every buffer ends in guard bytes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "zlib.h"
#include "racacit_inflate.h"
#ifdef SYSZ
#include <dlfcn.h>
static int (*sz_init)(z_streamp, int, const char*, int); static int (*sz_inf)(z_streamp, int); static int (*sz_end)(z_streamp); static const char* (*sz_ver)(void);
#endif
#ifdef _WIN32
#include <windows.h>
static double now(void) { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return (double)c.QuadPart / (double)f.QuadPart; }
#else
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
#endif
static uint64_t s_rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(uint32_t n) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return n ? (uint32_t)((s_rng >> 11) % n) : 0; }
static ri_state st;
static uint8_t* mine; static uint8_t* theirs; static uint8_t* inbuf;
enum { MAXO = 65536 };
static unsigned long n_same, n_refused, n_bad; static unsigned long long n_bytes;
/* what cellSpurs.c does with zlib */
static int by_zlib(const uint8_t* in, uint32_t n, uint8_t* out, uint32_t max, uint32_t* got)
{
    z_stream z; memset(&z, 0, sizeof z); int r = inflateInit2(&z, -15); if (r != Z_OK) return r;
    z.next_in = (Bytef*)in; z.avail_in = n; z.next_out = out; z.avail_out = max;
    do { r = inflate(&z, Z_NO_FLUSH); } while (r == Z_OK && z.avail_in && z.avail_out);
    *got = (uint32_t)z.total_out; inflateEnd(&z); return r;
}
/* strict: a good stream may not be refused */
static void one(const uint8_t* in, uint32_t n, uint32_t max, int strict)
{
    memcpy(inbuf, in, n);
    for (int i = 0; i < RI_IN_SLACK; i++) inbuf[n + i] = (uint8_t)rnd(256);   /* what lies behind the input must not matter */
    memset(mine + max, 0xA5, RI_OUT_SLACK + 64);
    const int g = ri_inflate(&st, inbuf, n, mine, max);
    for (int i = 0; i < 64; i++) if (mine[max + RI_OUT_SLACK + i] != 0xA5) { n_bad++; printf("wrote past the slack\n"); return; }
    if (g < 0) { n_refused++; if (strict) { n_bad++; printf("refused a good stream (%u -> %u)\n", n, max); } return; }
    uint32_t got = 0; const int r = by_zlib(in, n, theirs, max, &got);
    if (r != Z_STREAM_END || got != (uint32_t)g || memcmp(mine, theirs, got)) { n_bad++; if (n_bad < 20) printf("DIFFERENT: zlib r %d, %u bytes; here %d (in %u, max %u)\n", r, got, g, n, max); return; }
    n_same++; n_bytes += got;
}
static void make(uint8_t* p, uint32_t n)
{
    const uint32_t kind = rnd(7);
    if (kind == 0) { for (uint32_t i = 0; i < n; i++) p[i] = (uint8_t)rnd(256); return; }
    if (kind == 1) { memset(p, (int)rnd(256), n); return; }
    if (kind == 2) { const uint32_t per = 1 + rnd(40); for (uint32_t i = 0; i < n; i++) p[i] = i < per ? (uint8_t)rnd(256) : p[i - per]; for (uint32_t i = 0; i < n / 200; i++) p[rnd(n)] ^= (uint8_t)(1 + rnd(255)); return; }
    if (kind == 3) { const uint32_t a = 1 + rnd(8); for (uint32_t i = 0; i < n; i++) p[i] = (uint8_t)(rnd(a) * rnd(a)); return; }
    uint32_t i = 0;   /* literals from a skewed alphabet and copies from anywhere behind, short and long */
    const uint32_t skew = 1 + rnd(6);
    while (i < n) {
        if (i && rnd(3)) { uint32_t o = 1 + (rnd(2) ? rnd(i < 32 ? i : 32) : rnd(i)); if (o > i) o = i; uint32_t l = 3 + (rnd(4) ? rnd(20) : rnd(400)); while (l-- && i < n) { p[i] = p[i - o]; i++; } }
        else { uint32_t l = 1 + rnd(30); while (l-- && i < n) { uint32_t v = 255; for (uint32_t k = 0; k < skew; k++) v = rnd(v + 1); p[i++] = (uint8_t)v; } }
    }
}
static int rand_test(long n)
{
    uint8_t* src = malloc(MAXO); uint8_t* cmp = malloc(MAXO * 2);
    unsigned long same0 = 0, damaged_ok = 0;
    for (long k = 0; k < n; k++) {
        const uint32_t len = rnd(8) ? 1 + rnd(MAXO) : rnd(300);
        make(src, len);
        z_stream z; memset(&z, 0, sizeof z);
        static const int strat[] = { Z_DEFAULT_STRATEGY, Z_DEFAULT_STRATEGY, Z_DEFAULT_STRATEGY, Z_FILTERED, Z_HUFFMAN_ONLY, Z_RLE, Z_FIXED };
        const int s = strat[rnd(7)], lv = rnd(12) ? 1 + (int)rnd(9) : 0, wb = 9 + (int)rnd(7), ml = 1 + (int)rnd(9);
        if (deflateInit2(&z, lv, Z_DEFLATED, -wb, ml, s) != Z_OK) return 1;
        z.next_in = src; z.avail_in = len; z.next_out = cmp; z.avail_out = MAXO * 2;
        if (deflate(&z, Z_FINISH) != Z_STREAM_END) return 1;
        const uint32_t cn = (uint32_t)z.total_out; deflateEnd(&z);
        if (cn > MAXO * 2 - 64) continue;
        one(cmp, cn, len, 1);
        if (memcmp(mine, src, len)) { n_bad++; printf("not the data that went in\n"); }
        same0 = n_same;
        /* too little room, input cut short, bits flipped */
        if (len > 1) one(cmp, cn, len - 1 - rnd(len - 1), 0);
        if (cn > 1) one(cmp, cn - 1 - rnd(cn > 40 ? 40 : cn - 1), len, 0);
        for (int f = 0; f < 6; f++) {
            uint8_t save[4]; uint32_t at[4]; const int m = 1 + (int)rnd(4);
            for (int i = 0; i < m; i++) { at[i] = rnd(rnd(2) ? cn : cn < 80 ? cn : 80); save[i] = cmp[at[i]]; cmp[at[i]] ^= (uint8_t)(1u << rnd(8)); }
            one(cmp, cn, len, 0);
            for (int i = m - 1; i >= 0; i--) cmp[at[i]] = save[i];
        }
        damaged_ok += n_same - same0;
    }
    /* noise as a stream */
    for (long k = 0; k < n * 4; k++) { const uint32_t c = 1 + rnd(400); for (uint32_t i = 0; i < c; i++) cmp[i] = (uint8_t)rnd(256); if (rnd(2)) cmp[0] = (uint8_t)((cmp[0] & ~7u) | 5u); one(cmp, c, MAXO, 0); }
    printf("random: %lu the same as zlib (%lu of them from damaged streams), %lu refused, %lu WRONG; %.0f MB\n", n_same, damaged_ok, n_refused, n_bad, (double)n_bytes / 1e6);
    return n_bad != 0;
}
static uint64_t be(const uint8_t* p, int n) { uint64_t v = 0; while (n--) v = v << 8 | *p++; return v; }
typedef struct { uint32_t off, n, out; } seg;
int main(int argc, char** argv)
{
    mine = malloc(MAXO + RI_OUT_SLACK + 64); theirs = malloc(MAXO + 64); inbuf = malloc(MAXO * 2 + RI_IN_SLACK);
    if (argc > 2 && !strcmp(argv[1], "rand")) return rand_test(atol(argv[2]));
    if (argc < 3) return 2;
    /* an archive's zlib blocks (2 bytes header, 4 bytes checksum around the raw stream) */
    FILE* f = fopen(argv[2], "rb"); if (!f) return 2;
    const size_t cap = (size_t)(argc > 3 ? atol(argv[3]) : 200) << 20;
    uint8_t* a = malloc(cap); const size_t have = fread(a, 1, cap, f); fclose(f);
    if (have < 32 || memcmp(a, "PSAR", 4)) { printf("not a PSARC\n"); return 2; }
    const uint32_t toc = (uint32_t)be(a + 12, 4), es = (uint32_t)be(a + 16, 4), nf = (uint32_t)be(a + 20, 4), bs = (uint32_t)be(a + 24, 4);
    const uint8_t* sizes = a + 32 + (size_t)es * nf; const int w = bs <= 65536 ? 2 : bs <= 16777216 ? 3 : 4;
    seg* sg = malloc(sizeof(seg) * (toc / 2 + 1)); uint32_t ns = 0;
    for (uint32_t i = 0; i < nf; i++) {
        const uint8_t* e = a + 32 + (size_t)es * i; uint32_t bi = (uint32_t)be(e + 16, 4); uint64_t left = be(e + 20, 5), off = be(e + 25, 5);
        while (left) {
            const uint32_t out = left < bs ? (uint32_t)left : bs; uint32_t n = (uint32_t)be(sizes + (size_t)w * bi, w); if (!n) n = bs; bi++;
            if (off + n > have) break;
            if (n != out && n > 6 && out <= MAXO && a[off] == 0x78 && (a[off] * 256 + a[off + 1]) % 31 == 0) { sg[ns].off = (uint32_t)off + 2; sg[ns].n = n - 6; sg[ns].out = out; ns++; }
            off += n; left -= out;
        }
    }
    unsigned long long in = 0, out = 0; for (uint32_t i = 0; i < ns; i++) { in += sg[i].n; out += sg[i].out; }
    printf("%u segments, %.0f MB -> %.0f MB\n", ns, (double)in / 1e6, (double)out / 1e6);
    if (!strcmp(argv[1], "psarc")) {
        for (uint32_t i = 0; i < ns; i++) one(a + sg[i].off, sg[i].n, sg[i].out, 1);
        printf("archive: %lu the same as zlib, %lu refused, %lu WRONG\n", n_same, n_refused, n_bad); return n_bad != 0;
    }
    for (int turn = 0; turn < 2; turn++) {
        double t = now(); uint32_t got; for (uint32_t i = 0; i < ns; i++) by_zlib(a + sg[i].off, sg[i].n, theirs, sg[i].out, &got);
        const double z = now() - t; t = now(); long bad = 0;
        for (uint32_t i = 0; i < ns; i++) { memcpy(inbuf, a + sg[i].off, sg[i].n); if (ri_inflate(&st, inbuf, sg[i].n, mine, sg[i].out) != (int)sg[i].out) bad++; memcpy(theirs, mine, sg[i].out); }
        const double m = now() - t;
        printf("zlib %.0f MB/s, here %.0f MB/s (with both copies): %.2f times%s\n", (double)out / 1e6 / z, (double)out / 1e6 / m, z / m, bad ? "  REFUSALS" : "");
#ifdef SYSZ
        if (!sz_init) { void* h = dlopen("libz.so", RTLD_NOW); if (h) { sz_ver = dlsym(h, "zlibVersion"); sz_inf = dlsym(h, "inflate"); sz_end = dlsym(h, "inflateEnd"); sz_init = dlsym(h, "inflateInit2_"); } }
        if (sz_init) { t = now(); for (uint32_t i = 0; i < ns; i++) { z_stream s; memset(&s, 0, sizeof s); sz_init(&s, -15, ZLIB_VERSION, (int)sizeof s); s.next_in = a + sg[i].off; s.avail_in = sg[i].n; s.next_out = theirs; s.avail_out = sg[i].out; int r; do { r = sz_inf(&s, Z_NO_FLUSH); } while (r == Z_OK && s.avail_in && s.avail_out); sz_end(&s); }
            printf("the system's zlib (%s) %.0f MB/s\n", sz_ver(), (double)out / 1e6 / (now() - t)); }
#endif
    }
    return 0;
}
