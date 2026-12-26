/* cellGcmSys.c, cellGcm_fifo_blocked: a drain that stops on a semaphore ACQUIRE or on a park (a JUMP to itself) names
 * the word it waits for and what it read there; one that did not stop names none; and once that word is written the
 * walk goes on. main.cpp halts the walker on that word (RACACIT_WALKER_WFE).   test_walker_block [rounds] [seed] */
#ifndef WALKER
#define WALKER "../../tools/ps3recomp/libs/video/cellGcmSys.c"
#endif
#include WALKER
static u64 t_seed;
static u32 rnd(void) { t_seed ^= t_seed << 13; t_seed ^= t_seed >> 7; t_seed ^= t_seed << 17; return (u32)(t_seed >> 16); }
static u32 rn(u32 n) { return rnd() % n; }
static long s_bad;
#define BAD(...) do { if (s_bad++ < 12) { printf(__VA_ARGS__); putchar('\n'); } } while (0)
#define EA0 0x30000000u          /* IO page 0 */
static u32 s_at;                 /* where the title writes next (IO) */
static void put_w(u32 w) { vm_write32(EA0 + s_at, w); s_at += 4; }
static void meth(u32 m, u32 v) { put_w(1u << 18 | m); put_w(v); }
static u32 get_(void) { return vm_read32(GCM_CONTROL_GUEST_ADDR + 4); }
static void expect(const char* what, u32 ea, u32 seen, u32 at)
{
    cellGcm_rsx_process_fifo();
    u32 e = 1, s = 1; const int b = cellGcm_fifo_blocked(&e, &s);
    if (b != (ea != 0) || e != ea || (ea && s != seen)) BAD("%s: says %d %08X %08X, should be %08X %08X", what, b, e, s, ea, seen);
    if (get_() != at) BAD("%s: get is %08X, should be %08X", what, get_(), at);
}
int main(int argc, char** argv)
{
    const long rounds = argc > 1 ? atol(argv[1]) : 20000;
    t_seed = 0x9E3779B97F4A7C15ull ^ (argc > 2 ? strtoull(argv[2], 0, 0) * 0x2545F4914F6CDD1Dull : 0);
    vm_base = (uint8_t*)VirtualAlloc(NULL, 0x100000000ull, MEM_RESERVE, PAGE_READWRITE);
    if (!vm_base || !VirtualAlloc(vm_base + EA0, 1u << 20, MEM_COMMIT, PAGE_READWRITE) ||
        !VirtualAlloc(vm_base + VM_HLE_INJECT_BASE, 0x10000, MEM_COMMIT, PAGE_READWRITE)) { puts("no memory"); return 2; }
    memset(s_ea_address_table, 0xFF, sizeof s_ea_address_table); s_ea_address_table[0] = EA0 >> 20;
    s_gcm_context_ea = EA0 + 0xFF000u;
    long n_acq = 0, n_again = 0, n_park = 0, n_open = 0, n_plain = 0;
    s_at = 0x1000; s_fifo_getoff = s_get_published = s_at; vm_write32(GCM_CONTROL_GUEST_ADDR + 4, s_at); vm_write32(GCM_CONTROL_GUEST_ADDR, s_at);
    expect("empty", 0, 0, s_at);
    for (long r = 0; r < rounds; r++) {
        if (s_at > 0xE0000u) {                                  /* back to the start, as a title does */
            put_w(0x20000000u | 0x1000u); s_at = 0x1000; vm_write32(GCM_CONTROL_GUEST_ADDR, s_at); expect("wrap", 0, 0, s_at);
        }
        const u32 kind = rn(4), more = rn(3), off = 0x100u + 16u * rn(200), la = GCM_LABEL_GUEST_BASE + off, v = rnd() | 1u;
        if (kind == 0) {                                        /* an acquire nobody has answered */
            const u32 had = v ^ (1u + rn(1000));
            vm_write32(la, had);
            meth(0x64, off); const u32 at = s_at; meth(0x68, v); for (u32 i = 0; i < more; i++) put_w(0);
            vm_write32(GCM_CONTROL_GUEST_ADDR, s_at);
            for (u32 i = 0, n = 1 + rn(3); i < n; i++) { expect("acquire", la, had, at); n_acq++; }
            if (rn(2)) { vm_write32(la, had ^ 0x5000u); if ((had ^ 0x5000u) != v) { expect("another value", la, had ^ 0x5000u, at); n_again++; } }
            if (rn(2)) vm_write32(la + 16, v);                  /* the label beside it is not it */
            vm_write32(la, v); expect("answered", 0, 0, s_at);
        } else if (kind == 1) {                                 /* a hole an SPU job fills */
            const u32 at = s_at; put_w(0x20000000u | at); for (u32 i = 0; i < 2 + more; i++) put_w(0);
            vm_write32(GCM_CONTROL_GUEST_ADDR, s_at);
            for (u32 i = 0, n = 1 + rn(3); i < n; i++) { expect("park", EA0 + at, 0x20000000u | at, at); n_park++; }
            vm_write32(EA0 + at, rn(2) ? 0u : 0x20000000u | (at + 8u)); expect("filled", 0, 0, s_at);
        } else if (kind == 2) {                                 /* an acquire answered before it is reached */
            vm_write32(la, v); meth(0x64, off); meth(0x68, v); vm_write32(GCM_CONTROL_GUEST_ADDR, s_at); expect("open", 0, 0, s_at); n_open++;
        } else {                                                /* a release */
            meth(0x64, off); meth(0x6C, v); for (u32 i = 0; i < more; i++) put_w(0);
            vm_write32(GCM_CONTROL_GUEST_ADDR, s_at); expect("release", 0, 0, s_at); n_plain++;
            if (vm_read32(la) != v) BAD("release: label is %08X, should be %08X", vm_read32(la), v);
        }
    }
    printf("%ld rounds: %ld stops on an acquire (%ld after another value), %ld on a park, %ld open, %ld releases; %ld bad\n", rounds, n_acq, n_again, n_park, n_open, n_plain, s_bad);
    return s_bad != 0;
}
