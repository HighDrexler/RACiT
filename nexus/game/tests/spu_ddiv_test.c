/* game/spu_native.c's double division against the sound task's own (the compiler library's __divdf3, lifted).
 *
 *   python -I game/tests/spu_ddiv_cut.py out/spu_src/spu_0001_at_00D13000/spu_recomp.c out/t/dd/lifted.h
 *   zig cc -target x86_64-windows-gnu -O2 -mavx2 -mfma -ffp-contract=off -fno-strict-aliasing -fno-sanitize=undefined -w
 *       -DSPU_LS_DIAG=0 -I tools/ps3recomp/runtime/spu -I tools/ps3recomp/include -I game -I out/t/dd
 *       game/tests/spu_ddiv_test.c game/spu_native.c -o ddiv.exe
 *   ddiv.exe <the task's image as it lies in local store: the ELF at 0xD13000 in EBOOT.ELF, its segments loaded> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>
#define SPU_DRAIN_CALL_STUB
#include "spu_context.h"
#include "spu_helpers.h"
_Thread_local void (*g_spu_trampoline_fn)(spu_context*);
void spu_indirect_branch(spu_context* c) { (void)c; }
volatile long g_spu_xf_exact[8]; int g_spu_xf_stats_on;
int g_spu_tr_active;
#undef spu_drain_call
void (spu_drain_call)(spu_context* c, uint32_t ret) { (void)ret; while (g_spu_trampoline_fn) { void (*f)(spu_context*) = g_spu_trampoline_fn; g_spu_trampoline_fn = 0; f(c); } }
#include "lifted.h"
int nexus_spu_native_ddiv(spu_context* ctx);

static uint64_t s = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
static uint64_t value(int k)
{
    uint64_t m = rnd() & 0xFFFFFFFFFFFFFull, e = 1023 - 40 + rnd() % 80, sg = rnd() & 0x8000000000000000ull;
    if (k == 1) { float f = (float)(int64_t)(rnd() >> 20) * 1e-9f; double d = f; memcpy(&m, &d, 8); return m ^ sg; }  /* what the task divides: floats */
    if (k == 2) m &= 0xFFFFF00000000ull;                       /* short mantissas: exact results and ties */
    if (k == 3) e = 1 + rnd() % 2046;                          /* results out of range too */
    if (k == 4) { static const uint64_t sp[] = { 0, 0x7FF0000000000000ull, 0x7FF8000000000000ull, 1, 0x000FFFFFFFFFFFFFull, 0x0010000000000000ull, 0x7FEFFFFFFFFFFFFFull, 0x3FF0000000000000ull };
                  return sp[rnd() & 7] | sg; }
    if (k == 5) m = rnd() & 7 ? 0xFFFFFFFFFFFFFull - (rnd() & 3) : rnd() & 3;
    return sg | e << 52 | m;
}
int main(int argc, char** argv)       /* the task's image as it lies in local store (its constants), 256 KB */
{
    static spu_context c; c.ls = (uint8_t*)calloc(1, 0x40000 + 64);
    FILE* f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!f || fread(c.ls, 1, 0x40000, f) != 0x40000) { printf("usage: ddiv.exe <local store image>\n"); return 2; }
    fclose(f);
    _mm_setcsr(_mm_getcsr() | 0xE040);                          /* an SPU job's: toward zero, denormals to zero */
    long done = 0, left = 0, bad = 0, low = 0;
    for (long i = 0; i < 3000000; i++) {
        const uint64_t a = value(rnd() % 6), b = value(rnd() % 6);
        for (int k = 0; k < 2; k++) { for (int w = 0; w < 4; w++) c.gpr[3 + k]._u32[w] = (uint32_t)rnd(); }
        c.gpr[3]._u32[0] = (uint32_t)(a >> 32); c.gpr[3]._u32[1] = (uint32_t)a; c.gpr[4]._u32[0] = (uint32_t)(b >> 32); c.gpr[4]._u32[1] = (uint32_t)b;
        c.gpr[1]._u32[0] = 0x3F000; c.gpr[0]._u32[0] = 0x1000; c.host_depth = 1; c.int_enable = 0;
        static spu_context n; n = c;
        const int took = nexus_spu_native_ddiv(&n);
        lifted_ddiv(&c); spu_drain_call(&c, 0);
        if (!took) { left++; continue; }
        done++;
        if (memcmp(&n.gpr[3], &c.gpr[3], 8) && ++bad <= 10)
            printf("%016llX / %016llX: lifted %08X%08X native %08X%08X\n", (unsigned long long)a, (unsigned long long)b, c.gpr[3]._u32[0], c.gpr[3]._u32[1], n.gpr[3]._u32[0], n.gpr[3]._u32[1]);
        low += c.gpr[1]._u32[0] != 0x3F000;
    }
    printf("%ld divisions compared, %ld differ; %ld left to the lifted routine; stack pointer wrong %ld times\n", done, bad, left, low);
    return bad != 0;
}
