/* PPU_RECOMP_INLINE_VM (defined for the lifted translation units only): the
 * ordinary-memory case of every guest load and store inlined into the lifted
 * code -- the same test the runtime's vm_read* / vm_write* make first, and
 * those functions for everything else (diagnostics, MMIO windows, the null
 * page, SPU-reserved lines). A call per access was a fifth of the main
 * thread's host time. The runtime's own sources include this header too and
 * keep the plain declarations. */
#if defined(PPU_RECOMP_INLINE_VM)
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
extern uint8_t* vm_base;
extern volatile int spu_coh_armed_g;
extern unsigned char spu_coh_bitmap_g[];
/* The fast-path gate as one snapshot, filled by ppu_run (ppu_inl_cfg_refresh)
 * before any guest code and constant from then on -- so declared const here:
 * the compiler keeps it in registers instead of reloading vm_base, g_vm_diag,
 * ppu_hle_inject_base and ppu_vm_size (each through an import stub) after
 * every guest store. Ordinary memory is [lo, lo + span) less the GCM control
 * page at `hole`; span 0 (diagnostics on, or not filled yet) sends every
 * access to the runtime's vm_read* / vm_write*. Same test as before. */
typedef struct { uint8_t* base; uint64_t span; uint32_t lo, hole, lim; } ppu_inl_cfg_t;
extern const ppu_inl_cfg_t ppu_inl_cfg;
#ifdef __cplusplus
}
#endif
#if defined(__aarch64__) && defined(PPU_INL_NO_HOLE)
/* Every guest access on ARM, about a third of the instructions of lifted code. The compiler reloaded
 * the gate after each guest store: volatile, unaliased or not, it does not keep them across one. A load
 * written as an asm with no memory operand can be kept for the whole function, and is right to be: the
 * gate does not change once guest code runs. One compare, since the window starts at a fixed address and
 * its last 8 bytes going the slow way costs nothing (ppu_inl_cfg_refresh: lim). spu_coh_armed_g is not
 * tested: it only says the bitmap has been used, and the bitmap is zero until then. A store took 16
 * instructions and 5 loads, a load 9 and 3. */
__attribute__((visibility("hidden"))) extern unsigned char spu_coh_bitmap_g[];
static inline __attribute__((always_inline)) uint8_t* ppu_inl_base(void)
{ uint8_t* p; __asm__("adrp %x0, ppu_inl_cfg\n\tldr %x0, [%x0, #:lo12:ppu_inl_cfg]" : "=r"(p)); return p; }
static inline __attribute__((always_inline)) uint32_t ppu_inl_lim(void)
{ uint64_t p; __asm__("adrp %x0, ppu_inl_cfg+24\n\tldr %w0, [%x0, #:lo12:ppu_inl_cfg+24]" : "=r"(p)); return (uint32_t)p; }
#define PPU_INL_B ppu_inl_base()
#define PPU_INL_ARM 1
/* The slow way is rare, and it was the reason for most of the rest: a call the compiler knows nothing
 * about might change the context, so every guest register went back to memory around every guest
 * access, and came back after it. These calls go to stubs that keep every register (ppu_loader.cpp),
 * in asm that claims no memory, so the registers stay in host registers from one real call to the next.
 * True: the slow path does not write the context. Nor do its logs need it current. */
#define PPU_SLOW_CLOBBERS "x16", "x17", "x30", "cc"
/* PPU_FASTMEM: the Windows gate's rule (below). The window's top is a constant (0xE0000000, ppu_run checks it), the
 * null page reads as zeros, and all that a store has to look out for is one byte per 128-byte line. */
#if defined(PPU_FASTMEM)
#ifdef __cplusplus
extern "C" {
#endif
__attribute__((visibility("hidden"))) extern volatile unsigned char ppu_store_map_g[];
#ifdef __cplusplus
}
#endif
#define PPU_INL_BAD(e)  ((e) > 0xE0000000u - 8u)
#define PPU_INL_WBAD(e) __builtin_expect(ppu_store_map_g[(e) >> 7] != 0, 0)
#else
#define PPU_INL_BAD(e)  ((uint32_t)((e) - 0x10000u) >= ppu_inl_lim())
#define PPU_INL_WBAD(e) (__builtin_expect(PPU_INL_BAD(e), 0) || \
                         __builtin_expect((spu_coh_bitmap_g[(e) >> 10] >> (((e) >> 7) & 7)) & 1u, 0))
#endif
#define PPU_INL_RD(T, N, SWAP) \
    static inline __attribute__((always_inline)) T ppu_inl_read##N(uint64_t a) { \
        const uint32_t e = (uint32_t)a; uint8_t* const b_ = ppu_inl_base(); \
        if (__builtin_expect(PPU_INL_BAD(e), 0)) { \
            register uint64_t x0 __asm__("x0") = a; \
            __asm__ volatile("bl ppu_slow_r" #N : "+r"(x0) : : PPU_SLOW_CLOBBERS); \
            return (T)x0; } \
        const T v = *(volatile T __attribute__((aligned(1)))*)(b_ + e); return SWAP(v); }
#define PPU_INL_WR(T, N, SWAP) \
    static inline __attribute__((always_inline)) void ppu_inl_write##N(uint64_t a, T v) { \
        const uint32_t e = (uint32_t)a; uint8_t* const b_ = ppu_inl_base(); \
        if (PPU_INL_WBAD(e)) { \
            register uint64_t x0 __asm__("x0") = a; register uint64_t x1 __asm__("x1") = v; \
            __asm__ volatile("bl ppu_slow_w" #N : : "r"(x0), "r"(x1) : PPU_SLOW_CLOBBERS); \
            return; } \
        const T s = SWAP(v); *(volatile T __attribute__((aligned(1)))*)(b_ + e) = s; }
#define PPU_NOSWAP(x) (x)
PPU_INL_RD(uint8_t, 8, PPU_NOSWAP)
PPU_INL_RD(uint16_t, 16, __builtin_bswap16)
PPU_INL_RD(uint32_t, 32, __builtin_bswap32)
PPU_INL_RD(uint64_t, 64, __builtin_bswap64)
PPU_INL_WR(uint8_t, 8, PPU_NOSWAP)
PPU_INL_WR(uint16_t, 16, __builtin_bswap16)
PPU_INL_WR(uint32_t, 32, __builtin_bswap32)
PPU_INL_WR(uint64_t, 64, __builtin_bswap64)
#else
#define PPU_INL_B ppu_inl_cfg.base
static inline int ppu_inl_ok(uint32_t ea, uint32_t n)
{
    if ((uint64_t)(uint32_t)(ea - ppu_inl_cfg.lo) + n > ppu_inl_cfg.span) return 0;
#if !defined(PPU_INL_NO_HOLE)   /* a port whose ppu_run clips the window at the hole (ppu_inl_clip_hole) */
    if ((uint32_t)(ea - ppu_inl_cfg.hole) < 0x1000u) return 0;
#endif
    return 1;
}
static inline int ppu_inl_wok(uint32_t ea, uint32_t n)
{
    if (!ppu_inl_ok(ea, n)) return 0;
    if (!spu_coh_armed_g) return 1;
    const uint32_t l = ea >> 7;
    return !((spu_coh_bitmap_g[l >> 3] >> (l & 7)) & 1u);
}
#endif
/* Guest loads and stores are volatile: other threads (SPUs, the RSX, other
 * PPU threads) write this memory, and with the gate constant the compiler
 * would otherwise be free to keep a polled value in a register or reorder
 * guest stores between barriers -- the old per-access reload of vm_base
 * had kept them in program order by accident. Measured: same code size. */
typedef uint16_t __attribute__((aligned(1))) ppu_vu16;
typedef uint32_t __attribute__((aligned(1))) ppu_vu32;
typedef uint64_t __attribute__((aligned(1))) ppu_vu64;
/* The slow way is rare: said so, its call goes out of line, and a guest store is not a taken branch
 * over it. */
#ifdef __cplusplus
extern "C" {
#endif
__attribute__((cold)) uint8_t  vm_read8 (uint64_t addr);
__attribute__((cold)) uint16_t vm_read16(uint64_t addr);
__attribute__((cold)) uint32_t vm_read32(uint64_t addr);
__attribute__((cold)) uint64_t vm_read64(uint64_t addr);
__attribute__((cold)) void     vm_write8 (uint64_t addr, uint8_t  val);
__attribute__((cold)) void     vm_write16(uint64_t addr, uint16_t val);
__attribute__((cold)) void     vm_write32(uint64_t addr, uint32_t val);
__attribute__((cold)) void     vm_write64(uint64_t addr, uint64_t val);
#ifdef __cplusplus
}
#endif
#if !defined(PPU_INL_ARM)
static inline uint8_t ppu_inl_read8(uint64_t a)
{ const uint32_t e = (uint32_t)a; uint8_t* const b_ = PPU_INL_B; if (__builtin_expect(ppu_inl_ok(e, 1), 1)) return *(volatile uint8_t*)(b_ + e); return vm_read8(a); }
static inline uint16_t ppu_inl_read16(uint64_t a)
{ const uint32_t e = (uint32_t)a; uint8_t* const b_ = PPU_INL_B; if (__builtin_expect(ppu_inl_ok(e, 2), 1)) { uint16_t v = *(volatile ppu_vu16*)(b_ + e); return __builtin_bswap16(v); } return vm_read16(a); }
static inline uint32_t ppu_inl_read32(uint64_t a)
{ const uint32_t e = (uint32_t)a; uint8_t* const b_ = PPU_INL_B; if (__builtin_expect(ppu_inl_ok(e, 4), 1)) { uint32_t v = *(volatile ppu_vu32*)(b_ + e); return __builtin_bswap32(v); } return vm_read32(a); }
static inline uint64_t ppu_inl_read64(uint64_t a)
{ const uint32_t e = (uint32_t)a; uint8_t* const b_ = PPU_INL_B; if (__builtin_expect(ppu_inl_ok(e, 8), 1)) { uint64_t v = *(volatile ppu_vu64*)(b_ + e); return __builtin_bswap64(v); } return vm_read64(a); }
static inline void ppu_inl_write8(uint64_t a, uint8_t v)
{ const uint32_t e = (uint32_t)a; uint8_t* const b_ = PPU_INL_B; if (__builtin_expect(ppu_inl_wok(e, 1), 1)) { *(volatile uint8_t*)(b_ + e) = v; return; } vm_write8(a, v); }
static inline void ppu_inl_write16(uint64_t a, uint16_t v)
{ const uint32_t e = (uint32_t)a; uint8_t* const b_ = PPU_INL_B; if (__builtin_expect(ppu_inl_wok(e, 2), 1)) { const uint16_t s = __builtin_bswap16(v); *(volatile ppu_vu16*)(b_ + e) = s; return; } vm_write16(a, v); }
static inline void ppu_inl_write32(uint64_t a, uint32_t v)
{ const uint32_t e = (uint32_t)a; uint8_t* const b_ = PPU_INL_B; if (__builtin_expect(ppu_inl_wok(e, 4), 1)) { const uint32_t s = __builtin_bswap32(v); *(volatile ppu_vu32*)(b_ + e) = s; return; } vm_write32(a, v); }
static inline void ppu_inl_write64(uint64_t a, uint64_t v)
{ const uint32_t e = (uint32_t)a; uint8_t* const b_ = PPU_INL_B; if (__builtin_expect(ppu_inl_wok(e, 8), 1)) { const uint64_t s = __builtin_bswap64(v); *(volatile ppu_vu64*)(b_ + e) = s; return; } vm_write64(a, v); }
#endif /* !PPU_INL_ARM */
/*STK*/#define vm_read8   ppu_inl_read8
#define vm_read16  ppu_inl_read16
#define vm_read32  ppu_inl_read32
#define vm_read64  ppu_inl_read64
#define vm_write8  ppu_inl_write8
#define vm_write16 ppu_inl_write16
#define vm_write32 ppu_inl_write32
#define vm_write64 ppu_inl_write64
#endif /* PPU_RECOMP_INLINE_VM */
/* Vector, byte-reversed and dcbz guest accesses (lvx/stvx, lve*x/stve*x,
 * lwbrx/stwbrx/..., dcbz): straight to vm_base as before, but volatile, and a
 * store into a 128-byte line an SPU has reserved goes through the runtime
 * (ppu_vst_coh: the lock-line lock and the SPU's lost-reservation notify) like
 * every scalar store already did. A raw stvx landing inside an SPU's PUTLLC
 * lost the PPU's bits: A Crack in Time's job submit ORs its ready bits into a
 * table with lvx/vor/stvx, and the job manager took them with GETLLAR/PUTLLC
 * -- a job that never ran, the main thread waiting forever for its record
 * (level 14, 2026-10-19). */
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
extern uint8_t* vm_base;
extern volatile int spu_coh_armed_g;
extern unsigned char spu_coh_bitmap_g[];
void ppu_vst_coh(uint32_t ea, const void* src, uint32_t n);   /* ppu_loader.cpp */
#ifdef __cplusplus
}
#endif
typedef uint16_t __attribute__((aligned(1))) ppu_raw16;
typedef uint32_t __attribute__((aligned(1))) ppu_raw32;
typedef uint64_t __attribute__((aligned(1))) ppu_raw64;
#if defined(PPU_RECOMP_INLINE_VM) && defined(__aarch64__) && defined(PPU_INL_NO_HOLE)
#define PPU_VM_BASE ppu_inl_base()
#else
#define PPU_VM_BASE vm_base
#endif
static inline void ppu_vld(void* dst, uint32_t ea, uint32_t n)
{
    const volatile uint8_t* s = (const volatile uint8_t*)(PPU_VM_BASE + ea);
    switch (n) {
    case 16: { const uint64_t a = *(const volatile ppu_raw64*)s, b = *(const volatile ppu_raw64*)(s + 8);
               memcpy(dst, &a, 8); memcpy((uint8_t*)dst + 8, &b, 8); return; }
    case 8:  { const uint64_t a = *(const volatile ppu_raw64*)s; memcpy(dst, &a, 8); return; }
    case 4:  { const uint32_t a = *(const volatile ppu_raw32*)s; memcpy(dst, &a, 4); return; }
    case 2:  { const uint16_t a = *(const volatile ppu_raw16*)s; memcpy(dst, &a, 2); return; }
    default: for (uint32_t i = 0; i < n; i++) ((uint8_t*)dst)[i] = s[i]; return;
    }
}
static inline int ppu_line_reserved(uint32_t ea)
{
#if !(defined(PPU_RECOMP_INLINE_VM) && defined(__aarch64__) && defined(PPU_INL_NO_HOLE))
    if (!spu_coh_armed_g) return 0;
#endif
#if defined(PPU_INL_ARM) && defined(PPU_FASTMEM)
    return ppu_store_map_g[ea >> 7];
#else
    const uint32_t l = ea >> 7;
    return (spu_coh_bitmap_g[l >> 3] >> (l & 7)) & 1u;
#endif
}
static inline void ppu_vst(uint32_t ea, const void* src, uint32_t n)
{
    if (__builtin_expect(ppu_line_reserved(ea), 0)) { ppu_vst_coh(ea, src, n); return; }
    volatile uint8_t* d = (volatile uint8_t*)(PPU_VM_BASE + ea);
    switch (n) {
    case 16: { uint64_t a, b; memcpy(&a, src, 8); memcpy(&b, (const uint8_t*)src + 8, 8);
               *(volatile ppu_raw64*)d = a; *(volatile ppu_raw64*)(d + 8) = b; return; }
    case 8:  { uint64_t a; memcpy(&a, src, 8); *(volatile ppu_raw64*)d = a; return; }
    case 4:  { uint32_t a; memcpy(&a, src, 4); *(volatile ppu_raw32*)d = a; return; }
    case 2:  { uint16_t a; memcpy(&a, src, 2); *(volatile ppu_raw16*)d = a; return; }
    default: for (uint32_t i = 0; i < n; i++) d[i] = ((const uint8_t*)src)[i]; return;
    }
}
static inline void ppu_vzero(uint32_t ea, uint32_t n)   /* dcbz: one 128-byte line */
{
    static const uint8_t z[128] = {0};
    if (__builtin_expect(ppu_line_reserved(ea), 0)) { ppu_vst_coh(ea, z, n); return; }
    volatile uint8_t* d = (volatile uint8_t*)(PPU_VM_BASE + ea);
    for (uint32_t i = 0; i < n; i += 8) *(volatile ppu_raw64*)(d + i) = 0;
}


/* Syscall handler */
