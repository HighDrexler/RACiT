/*
 * luna_ppu.cpp -- the PowerPC interpreter LunaSDK mods run on (luna_ppu.h).
 *
 * User-mode PowerPC 64 as the PS3's PPU has it: integer, load/store, branch,
 * condition register, floating point and VMX. VMX goes through the runtime's
 * ppu_vmx.h, the helpers the recompiled game itself uses. An instruction that
 * is not here, or an access to the first 64 KB (a null pointer), stops the
 * mod's code with a fault: never a wrong result, never a crash of the game.
 *
 * Not modelled: floating-point exceptions and rounding modes other than to
 * nearest, and the OE (overflow) forms, which compilers do not emit.
 */
#include <cmath>
#include <cstdint>
#include <cstring>
#include <atomic>
#include <chrono>

#include "luna_ppu.h"
#include "ppu_vmx.h"

namespace {

constexpr uint32_t kReturn = 0xFFFFFFF0u;   /* the link register of a call from the host */
constexpr uint32_t kCA = 1u << 29;

inline uint8_t bs(uint8_t v) { return v; }
inline uint16_t bs(uint16_t v) { return (uint16_t)(v << 8 | v >> 8); }
inline uint32_t bs(uint32_t v) { return __builtin_bswap32(v); }
inline uint64_t bs(uint64_t v) { return __builtin_bswap64(v); }

template <class T> inline T rd(const uint8_t* p) { T v; memcpy(&v, p, sizeof v); return bs(v); }
template <class T> inline void wr(uint8_t* p, T v) { v = bs(v); memcpy(p, &v, sizeof v); }

inline double as_d(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
inline uint64_t as_u(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }

/* Bits mb..me in PowerPC numbering (0 = the most significant); wraps. */
inline uint64_t mask(unsigned mb, unsigned me)
{
    const uint64_t a = ~0ull >> mb, b = ~0ull << (63 - me);
    return mb <= me ? (a & b) : (a | b);
}
inline uint64_t rotl64(uint64_t v, unsigned n) { n &= 63; return n ? v << n | v >> (64 - n) : v; }
inline uint64_t rotl32(uint32_t v, unsigned n) { n &= 31; v = n ? v << n | v >> (32 - n) : v; return (uint64_t)v << 32 | v; }

inline int32_t to_i32(double d, bool trunc_)
{
    if (d != d) return INT32_MIN;
    if (!trunc_) d = std::nearbyint(d);
    if (d >= 2147483648.0) return INT32_MAX;
    if (d <= -2147483649.0) return INT32_MIN;
    return (int32_t)d;
}
inline int64_t to_i64(double d, bool trunc_)
{
    if (d != d) return INT64_MIN;
    if (!trunc_) d = std::nearbyint(d);
    if (d >= 9223372036854775808.0) return INT64_MAX;
    if (d < -9223372036854775808.0) return INT64_MIN;
    return (int64_t)d;
}

/* lwarx / ldarx: the value that was read, for the compare of the store. */
struct Reservation { uint32_t ea = 0; uint64_t raw = 0; uint8_t size = 0; };
thread_local Reservation t_res;

struct Cpu {
    racit_ppu* c;

    void cr(unsigned field, uint32_t v) { const unsigned s = 28 - 4 * field; c->cr = (c->cr & ~(0xFu << s)) | (v & 0xF) << s; }
    template <class T> void cmp(unsigned field, T a, T b) { cr(field, (a < b ? 8u : a > b ? 4u : 2u) | c->xer >> 31); }
    void rc(uint32_t insn, uint64_t v) { if (insn & 1) cmp<int64_t>(0, (int64_t)v, 0); }
    void ca(bool v) { c->xer = v ? c->xer | kCA : c->xer & ~kCA; }
    uint64_t ca() const { return c->xer >> 29 & 1; }
    /* a + b + carry in, with the carry out in XER */
    uint64_t adc(uint64_t a, uint64_t b, uint64_t in)
    {
        const uint64_t s = a + b, r = s + in;
        ca(s < a || r < s);
        return r;
    }
    bool bit(unsigned n) const { return c->cr >> (31 - n) & 1; }
    void bit(unsigned n, bool v) { const uint32_t m = 1u << (31 - n); c->cr = v ? c->cr | m : c->cr & ~m; }
    /* BO/BI: whether the branch is taken (CTR is counted down on the way) */
    bool cond(unsigned bo, unsigned bi)
    {
        if (!(bo & 4)) { c->ctr--; if ((c->ctr != 0) == !!(bo & 2)) return false; }
        return (bo & 16) || bit(bi) == !!(bo & 8);
    }
};

/* VMX, primary opcode 4. false: not an instruction we have. */
bool vmx(Cpu& u, uint32_t insn)
{
    racit_ppu* c = u.c;
    const unsigned D = insn >> 21 & 31, A = insn >> 16 & 31, B = insn >> 11 & 31, C = insn >> 6 & 31;
    uint8_t* d = c->vr[D].b;
    const uint8_t *a = c->vr[A].b, *b = c->vr[B].b, *v = c->vr[C].b;
    uint32_t* sat = &c->vscr;
    uint8_t r[16];

    switch (insn & 63) {
    case 32: vmx_vmhaddshs(d, a, b, v, sat); return true;
    case 33: vmx_vmhraddshs(d, a, b, v, sat); return true;
    case 34: vmx_vmladduhm(d, a, b, v); return true;
    case 36: vmx_vmsumubm(d, a, b, v); return true;
    case 37: vmx_vmsummbm(d, a, b, v); return true;
    case 38: vmx_vmsumuhm(d, a, b, v); return true;
    case 39: vmx_vmsumuhs(d, a, b, v, sat); return true;
    case 40: vmx_vmsumshm(d, a, b, v); return true;
    case 41: vmx_vmsumshs(d, a, b, v, sat); return true;
    case 42: for (int i = 0; i < 16; i++) r[i] = (uint8_t)((a[i] & ~v[i]) | (b[i] & v[i])); memcpy(d, r, 16); return true;
    case 43: for (int i = 0; i < 16; i++) { const unsigned s = v[i] & 31; r[i] = s < 16 ? a[s] : b[s - 16]; } memcpy(d, r, 16); return true;
    case 44: { const unsigned n = C & 15; for (unsigned i = 0; i < 16; i++) r[i] = i + n < 16 ? a[i + n] : b[i + n - 16]; memcpy(d, r, 16); return true; }
    case 46: vmx_vmaddfp(d, a, b, v, c->vscr); return true;
    case 47: vmx_vnmsubfp(d, a, b, v, c->vscr); return true;
    }

    /* The compares: bit 10 is the record bit. */
    if ((insn & 63) == 6) {
        uint32_t f;
        switch (insn >> 6 & 15) {
        case 0: f = vmx_vcmpequb(d, a, b); break;
        case 1: f = vmx_vcmpequh(d, a, b); break;
        case 2: f = vmx_vcmpequw(d, a, b); break;
        case 3: f = vmx_vcmpeqfp(d, a, b); break;
        case 7: f = vmx_vcmpgefp(d, a, b); break;
        case 8: f = vmx_vcmpgtub(d, a, b); break;
        case 9: f = vmx_vcmpgtuh(d, a, b); break;
        case 10: f = vmx_vcmpgtuw(d, a, b); break;
        case 11: f = vmx_vcmpgtfp(d, a, b); break;
        case 12: f = vmx_vcmpgtsb(d, a, b); break;
        case 13: f = vmx_vcmpgtsh(d, a, b); break;
        case 14: f = vmx_vcmpgtsw(d, a, b); break;
        case 15: f = vmx_vcmpbfp(d, a, b); break;
        default: return false;
        }
        if (insn >> 10 & 1) u.cr(6, f);
        return true;
    }

#define MOD(name, n, get, set, expr) { for (int i = 0; i < n; i++) { const uint32_t x = get(a, i), y = get(b, i); (void)x; (void)y; set(r, i, expr); } memcpy(d, r, 16); return true; }
#define MRG(n, get, set, from) { for (int i = 0; i < n / 2; i++) { set(r, 2 * i, get(a, from + i)); set(r, 2 * i + 1, get(b, from + i)); } memcpy(d, r, 16); return true; }
#define SPL(n, set, T, expr) { const T s = (T)(expr); for (int i = 0; i < n; i++) set(r, i, s); memcpy(d, r, 16); return true; }
#define LOG(expr) { for (int i = 0; i < 16; i++) r[i] = (uint8_t)(expr); memcpy(d, r, 16); return true; }
    const int32_t simm = (int32_t)(A << 27) >> 27;
    switch (insn & 0x7FF) {
    case 0: MOD(vaddubm, 16, vmx_b, vmx_sb, (uint8_t)(x + y))
    case 64: MOD(vadduhm, 8, vmx_h, vmx_sh, (uint16_t)(x + y))
    case 128: MOD(vadduwm, 4, vmx_w, vmx_sw, x + y)
    case 1024: MOD(vsububm, 16, vmx_b, vmx_sb, (uint8_t)(x - y))
    case 1088: MOD(vsubuhm, 8, vmx_h, vmx_sh, (uint16_t)(x - y))
    case 1152: MOD(vsubuwm, 4, vmx_w, vmx_sw, x - y)
    case 2: MOD(vmaxub, 16, vmx_b, vmx_sb, (uint8_t)(x > y ? x : y))
    case 66: MOD(vmaxuh, 8, vmx_h, vmx_sh, (uint16_t)(x > y ? x : y))
    case 130: MOD(vmaxuw, 4, vmx_w, vmx_sw, x > y ? x : y)
    case 258: MOD(vmaxsb, 16, vmx_b, vmx_sb, (uint8_t)((int8_t)x > (int8_t)y ? x : y))
    case 322: MOD(vmaxsh, 8, vmx_h, vmx_sh, (uint16_t)((int16_t)x > (int16_t)y ? x : y))
    case 386: MOD(vmaxsw, 4, vmx_w, vmx_sw, (int32_t)x > (int32_t)y ? x : y)
    case 514: MOD(vminub, 16, vmx_b, vmx_sb, (uint8_t)(x < y ? x : y))
    case 578: MOD(vminuh, 8, vmx_h, vmx_sh, (uint16_t)(x < y ? x : y))
    case 642: MOD(vminuw, 4, vmx_w, vmx_sw, x < y ? x : y)
    case 770: MOD(vminsb, 16, vmx_b, vmx_sb, (uint8_t)((int8_t)x < (int8_t)y ? x : y))
    case 834: MOD(vminsh, 8, vmx_h, vmx_sh, (uint16_t)((int16_t)x < (int16_t)y ? x : y))
    case 898: MOD(vminsw, 4, vmx_w, vmx_sw, (int32_t)x < (int32_t)y ? x : y)
    case 12: MRG(16, vmx_b, vmx_sb, 0)
    case 76: MRG(8, vmx_h, vmx_sh, 0)
    case 140: MRG(4, vmx_w, vmx_sw, 0)
    case 268: MRG(16, vmx_b, vmx_sb, 8)
    case 332: MRG(8, vmx_h, vmx_sh, 4)
    case 396: MRG(4, vmx_w, vmx_sw, 2)
    case 524: SPL(16, vmx_sb, uint8_t, b[A & 15])
    case 588: SPL(8, vmx_sh, uint16_t, vmx_h(b, A & 7))
    case 652: SPL(4, vmx_sw, uint32_t, vmx_w(b, A & 3))
    case 780: SPL(16, vmx_sb, uint8_t, simm)
    case 844: SPL(8, vmx_sh, uint16_t, simm)
    case 908: SPL(4, vmx_sw, uint32_t, simm)
    case 1028: LOG(a[i] & b[i])
    case 1092: LOG(a[i] & ~b[i])
    case 1156: LOG(a[i] | b[i])
    case 1220: LOG(a[i] ^ b[i])
    case 1284: LOG(~(a[i] | b[i]))
    case 1540: memset(d, 0, 16); vmx_sw(d, 3, c->vscr); return true;   /* mfvscr */
    case 1604: c->vscr = vmx_w(b, 3) & 0x00010001u; return true;       /* mtvscr */

#define BIN(op, fn) case op: fn(d, a, b); return true;
#define SAT(op, fn) case op: fn(d, a, b, sat); return true;
#define FLT(op, fn) case op: fn(d, a, b, c->vscr); return true;
#define FUN(op, fn) case op: fn(d, b, c->vscr); return true;
    BIN(4, vmx_vrlb) BIN(68, vmx_vrlh) BIN(132, vmx_vrlw)
    BIN(260, vmx_vslb) BIN(324, vmx_vslh) BIN(388, vmx_vslw)
    BIN(516, vmx_vsrb) BIN(580, vmx_vsrh) BIN(644, vmx_vsrw)
    BIN(772, vmx_vsrab) BIN(836, vmx_vsrah) BIN(900, vmx_vsraw)
    BIN(1026, vmx_vavgub) BIN(1090, vmx_vavguh) BIN(1154, vmx_vavguw)
    BIN(1282, vmx_vavgsb) BIN(1346, vmx_vavgsh) BIN(1410, vmx_vavgsw)
    BIN(384, vmx_vaddcuw) BIN(1408, vmx_vsubcuw)
    SAT(512, vmx_vaddubs) SAT(576, vmx_vadduhs) SAT(640, vmx_vadduws)
    SAT(768, vmx_vaddsbs) SAT(832, vmx_vaddshs) SAT(896, vmx_vaddsws)
    SAT(1536, vmx_vsububs) SAT(1600, vmx_vsubuhs) SAT(1664, vmx_vsubuws)
    SAT(1792, vmx_vsubsbs) SAT(1856, vmx_vsubshs) SAT(1920, vmx_vsubsws)
    BIN(520, vmx_vmuleub) BIN(8, vmx_vmuloub) BIN(776, vmx_vmulesb) BIN(264, vmx_vmulosb)
    BIN(584, vmx_vmuleuh) BIN(72, vmx_vmulouh) BIN(840, vmx_vmulesh) BIN(328, vmx_vmulosh)
    SAT(1544, vmx_vsum4ubs) SAT(1800, vmx_vsum4sbs) SAT(1608, vmx_vsum4shs)
    SAT(1672, vmx_vsum2sws) SAT(1928, vmx_vsumsws)
    SAT(14, vmx_vpkuhum) SAT(78, vmx_vpkuwum) SAT(142, vmx_vpkuhus) SAT(206, vmx_vpkuwus)
    SAT(270, vmx_vpkshus) SAT(334, vmx_vpkswus) SAT(398, vmx_vpkshss) SAT(462, vmx_vpkswss) SAT(782, vmx_vpkpx)
    BIN(452, vmx_vsl) BIN(708, vmx_vsr) BIN(1036, vmx_vslo) BIN(1100, vmx_vsro)
    FLT(10, vmx_vaddfp) FLT(74, vmx_vsubfp) FLT(1034, vmx_vmaxfp) FLT(1098, vmx_vminfp)
    FUN(266, vmx_vrefp) FUN(330, vmx_vrsqrtefp) FUN(394, vmx_vexptefp) FUN(458, vmx_vlogefp)
    FUN(522, vmx_vrfin) FUN(586, vmx_vrfiz) FUN(650, vmx_vrfip) FUN(714, vmx_vrfim)
    case 526: vmx_vupksb(d, b, 0); return true;
    case 654: vmx_vupksb(d, b, 1); return true;
    case 590: vmx_vupksh(d, b, 0); return true;
    case 718: vmx_vupksh(d, b, 1); return true;
    case 846: vmx_vupkpx(d, b, 0); return true;
    case 974: vmx_vupkpx(d, b, 1); return true;
    case 778: vmx_vcfux(d, b, A); return true;
    case 842: vmx_vcfsx(d, b, A); return true;
    case 906: vmx_vctuxs(d, b, A, sat); return true;
    case 970: vmx_vctsxs(d, b, A, sat); return true;
    }
    return false;
}

} // namespace

bool luna_ppu_run(const LunaPpuHost& h, racit_ppu* c, uint32_t code, LunaPpuFault* fault)
{
    Cpu u{ c };
    uint64_t* const g = c->gpr;
    double* const f = c->fpr;
    uint8_t* const base = h.base;
    uint32_t pc = code, insn = 0, ea = 0;
    const char* why = nullptr;
    c->lr = kReturn;

#define STOP(text) { why = text; goto stop; }
#define MEM(addr, n) { ea = (uint32_t)(addr); if (ea < 0x10000u || ea > 0xFFFFFFFFu - (n)) STOP("bad address (null pointer?)") }
#define LOAD(T, addr) MEM(addr, sizeof(T)) const T m = rd<T>(base + ea);
#define STORE(T, addr, val) MEM(addr, sizeof(T)) wr<T>(base + ea, (T)(val));

    for (;;) {
        if (pc < h.code_lo || pc >= h.code_hi) {
            if (pc == kReturn) return true;
            /* A function outside the module, called or tail-called: either way
             * the code goes on at the link register. */
            const uint32_t back = (uint32_t)c->lr & ~3u;
            insn = 0;
            if (!h.call) STOP("branch out of the module")
            /* The registers a function must preserve: recompiled code does, but a
             * mod must not depend on every hook on the way having done so. */
            uint64_t sg[20]; double sf[18]; racit_vr sv[12];
            memcpy(sg, g + 13, 19 * 8); sg[19] = g[1];
            memcpy(sf, f + 14, sizeof sf); memcpy(sv, c->vr + 20, sizeof sv);
            const uint32_t scr = c->cr;
            if (const char* e = h.call(h.user, c, pc)) STOP(e)
            memcpy(g + 13, sg, 19 * 8); g[1] = sg[19];
            memcpy(f + 14, sf, sizeof sf); memcpy(c->vr + 20, sv, sizeof sv);
            c->cr = (c->cr & 0xFF000FFFu) | (scr & 0x00FFF000u);
            pc = back;
            continue;
        }
        insn = rd<uint32_t>(base + pc);
        const unsigned D = insn >> 21 & 31, A = insn >> 16 & 31, B = insn >> 11 & 31;
        const int64_t simm = (int16_t)insn;
        const uint64_t uimm = insn & 0xFFFF;
        const uint64_t a0 = A ? g[A] : 0;     /* rA, 0 for r0, in an address */
        uint32_t next = pc + 4;

        switch (insn >> 26) {
        case 2: case 3: {   /* tdi, twi */
            const int64_t x = insn >> 26 == 2 ? (int64_t)g[A] : (int32_t)g[A];
            const uint64_t ux = insn >> 26 == 2 ? g[A] : (uint32_t)g[A], uy = insn >> 26 == 2 ? (uint64_t)simm : (uint32_t)simm;
            if (((D & 16) && x < simm) || ((D & 8) && x > simm) || ((D & 4) && x == simm) || ((D & 2) && ux < uy) || ((D & 1) && ux > uy))
                STOP("trap (the mod's own check failed)")
            break;
        }
        case 4: if (!vmx(u, insn)) STOP("unknown vector instruction") break;
        case 7: g[D] = (uint64_t)((int64_t)g[A] * simm); break;                     /* mulli */
        case 8: g[D] = u.adc(~g[A], (uint64_t)simm, 1); break;                      /* subfic */
        case 10: if (insn >> 21 & 1) u.cmp<uint64_t>(D >> 2, g[A], uimm); else u.cmp<uint32_t>(D >> 2, (uint32_t)g[A], (uint32_t)uimm); break;
        case 11: if (insn >> 21 & 1) u.cmp<int64_t>(D >> 2, (int64_t)g[A], simm); else u.cmp<int32_t>(D >> 2, (int32_t)g[A], (int32_t)simm); break;
        case 12: g[D] = u.adc(g[A], (uint64_t)simm, 0); break;                      /* addic */
        case 13: g[D] = u.adc(g[A], (uint64_t)simm, 0); u.cmp<int64_t>(0, (int64_t)g[D], 0); break;
        case 14: g[D] = a0 + (uint64_t)simm; break;                                 /* addi */
        case 15: g[D] = a0 + (uint64_t)(simm * 65536); break;                       /* addis */
        case 16: {                                                                  /* bc */
            const bool t = u.cond(D, A);
            if (insn & 1) c->lr = next;
            if (t) next = (uint32_t)((insn & 2 ? 0 : pc) + (int32_t)(int16_t)(insn & 0xFFFC));
            break;
        }
        case 17: {                                                                  /* sc */
            if (const char* e = h.syscall ? h.syscall(h.user, c) : "system call") STOP(e)
            break;
        }
        case 18:                                                                    /* b */
            if (insn & 1) c->lr = next;
            next = (uint32_t)((insn & 2 ? 0 : pc) + ((int32_t)(insn << 6) >> 6 & ~3));
            break;
        case 19: {
            const uint32_t m = insn >> 1 & 0x3FF;
            switch (m) {
            case 0: u.cr(D >> 2, c->cr >> (28 - 4 * (A >> 2))); break;              /* mcrf */
            case 16: {                                                              /* bclr */
                const uint32_t to = (uint32_t)c->lr & ~3u;
                const bool t = u.cond(D, A);
                if (insn & 1) c->lr = next;
                if (t) next = to;
                break;
            }
            case 528: {                                                             /* bcctr */
                const bool t = (D & 16) || u.bit(A) == !!(D & 8);
                if (insn & 1) c->lr = next;
                if (t) next = (uint32_t)c->ctr & ~3u;
                break;
            }
            case 33: u.bit(D, !(u.bit(A) || u.bit(B))); break;
            case 129: u.bit(D, u.bit(A) && !u.bit(B)); break;
            case 150: std::atomic_thread_fence(std::memory_order_acquire); break;   /* isync */
            case 193: u.bit(D, u.bit(A) != u.bit(B)); break;
            case 225: u.bit(D, !(u.bit(A) && u.bit(B))); break;
            case 257: u.bit(D, u.bit(A) && u.bit(B)); break;
            case 289: u.bit(D, u.bit(A) == u.bit(B)); break;
            case 417: u.bit(D, u.bit(A) || !u.bit(B)); break;
            case 449: u.bit(D, u.bit(A) || u.bit(B)); break;
            default: STOP("unknown instruction")
            }
            break;
        }
        case 20: case 21: case 23: {                                                /* rlwimi, rlwinm, rlwnm */
            const uint64_t r = rotl32((uint32_t)g[D], insn >> 26 == 23 ? (unsigned)g[B] : B);
            const uint64_t k = mask((insn >> 6 & 31) + 32, (insn >> 1 & 31) + 32);
            g[A] = insn >> 26 == 20 ? (r & k) | (g[A] & ~k) : r & k;
            u.rc(insn, g[A]);
            break;
        }
        case 24: g[A] = g[D] | uimm; break;
        case 25: g[A] = g[D] | uimm << 16; break;
        case 26: g[A] = g[D] ^ uimm; break;
        case 27: g[A] = g[D] ^ uimm << 16; break;
        case 28: g[A] = g[D] & uimm; u.cmp<int64_t>(0, (int64_t)g[A], 0); break;
        case 29: g[A] = g[D] & uimm << 16; u.cmp<int64_t>(0, (int64_t)g[A], 0); break;
        case 30: {
            const unsigned sh = B | (insn >> 1 & 1) << 5, mb = (insn >> 6 & 31) | (insn & 0x20);
            const uint64_t s = g[D];
            switch (insn >> 2 & 7) {
            case 0: g[A] = rotl64(s, sh) & mask(mb, 63); break;                     /* rldicl */
            case 1: g[A] = rotl64(s, sh) & mask(0, mb); break;                      /* rldicr */
            case 2: g[A] = rotl64(s, sh) & mask(mb, 63 - sh); break;                /* rldic */
            case 3: { const uint64_t k = mask(mb, 63 - sh); g[A] = (rotl64(s, sh) & k) | (g[A] & ~k); break; }
            case 4: g[A] = rotl64(s, (unsigned)g[B]) & (insn & 2 ? mask(0, mb) : mask(mb, 63)); break;   /* rldcl, rldcr */
            default: STOP("unknown instruction")
            }
            u.rc(insn, g[A]);
            break;
        }
        case 31: {
            const uint64_t x = a0 + g[B], s = g[D], ra = g[A], rb = g[B];
            /* Results: SETD for the arithmetic forms (rD), SETA for the logical ones (rA). */
#define SETD(v) { g[D] = (uint64_t)(v); u.rc(insn, g[D]); break; }
#define SETA(v) { g[A] = (uint64_t)(v); u.rc(insn, g[A]); break; }
#define LDX(n, T, conv) case n: { LOAD(T, x) g[D] = (uint64_t)(conv); break; }
#define LDUX(n, T, conv) case n: { LOAD(T, ra + rb) g[A] = ra + rb; g[D] = (uint64_t)(conv); break; }
#define STX(n, T) case n: { STORE(T, x, s) break; }
#define STUX(n, T) case n: { STORE(T, ra + rb, s) g[A] = ra + rb; break; }
            switch (insn >> 1 & 0x3FF) {
            case 0: if (insn >> 21 & 1) u.cmp<int64_t>(D >> 2, (int64_t)ra, (int64_t)rb); else u.cmp<int32_t>(D >> 2, (int32_t)ra, (int32_t)rb); break;
            case 32: if (insn >> 21 & 1) u.cmp<uint64_t>(D >> 2, ra, rb); else u.cmp<uint32_t>(D >> 2, (uint32_t)ra, (uint32_t)rb); break;
            case 4: case 68: {                                                      /* tw, td */
                const bool w = (insn >> 1 & 0x3FF) == 4;
                const int64_t p = w ? (int32_t)ra : (int64_t)ra, q = w ? (int32_t)rb : (int64_t)rb;
                const uint64_t up = w ? (uint32_t)ra : ra, uq = w ? (uint32_t)rb : rb;
                if (((D & 16) && p < q) || ((D & 8) && p > q) || ((D & 4) && p == q) || ((D & 2) && up < uq) || ((D & 1) && up > uq))
                    STOP("trap (the mod's own check failed)")
                break;
            }
            /* arithmetic */
            case 8: SETD(u.adc(~ra, rb, 1))
            case 10: SETD(u.adc(ra, rb, 0))
            case 40: SETD(rb - ra)
            case 104: SETD(0 - ra)
            case 136: SETD(u.adc(~ra, rb, u.ca()))
            case 138: SETD(u.adc(ra, rb, u.ca()))
            case 200: SETD(u.adc(~ra, 0, u.ca()))
            case 202: SETD(u.adc(ra, 0, u.ca()))
            case 232: SETD(u.adc(~ra, ~0ull, u.ca()))
            case 234: SETD(u.adc(ra, ~0ull, u.ca()))
            case 266: SETD(ra + rb)
            case 233: SETD(ra * rb)
            case 235: SETD((int64_t)(int32_t)ra * (int32_t)rb)
            case 11: SETD(((uint64_t)(uint32_t)ra * (uint32_t)rb) >> 32)
            case 75: SETD((uint64_t)((int64_t)(int32_t)ra * (int32_t)rb) >> 32)
            case 9: SETD((uint64_t)(((unsigned __int128)ra * rb) >> 64))
            case 73: SETD((uint64_t)(((__int128)(int64_t)ra * (int64_t)rb) >> 64))
            /* Division by zero and overflow leave rD undefined: 0 here. */
            case 457: SETD(rb ? ra / rb : 0)
            case 459: SETD((uint32_t)rb ? (uint32_t)ra / (uint32_t)rb : 0)
            case 489: SETD(!rb || (ra == 1ull << 63 && rb == ~0ull) ? 0 : (int64_t)ra / (int64_t)rb)
            case 491: SETD(!(uint32_t)rb || ((uint32_t)ra == 1u << 31 && (uint32_t)rb == ~0u) ? 0 : (uint32_t)((int32_t)ra / (int32_t)rb))
            /* logic */
            case 28: SETA(s & rb)
            case 60: SETA(s & ~rb)
            case 124: SETA(~(s | rb))
            case 284: SETA(~(s ^ rb))
            case 316: SETA(s ^ rb)
            case 412: SETA(s | ~rb)
            case 444: SETA(s | rb)
            case 476: SETA(~(s & rb))
            case 922: SETA((int64_t)(int16_t)s)
            case 954: SETA((int64_t)(int8_t)s)
            case 986: SETA((int64_t)(int32_t)s)
            case 26: SETA((uint32_t)s ? __builtin_clz((uint32_t)s) : 32)
            case 58: SETA(s ? __builtin_clzll(s) : 64)
            /* shifts */
            case 24: SETA(rb & 32 ? 0 : (uint32_t)((uint32_t)s << (rb & 31)))
            case 536: SETA(rb & 32 ? 0 : (uint32_t)s >> (rb & 31))
            case 27: SETA(rb & 64 ? 0 : s << (rb & 63))
            case 539: SETA(rb & 64 ? 0 : s >> (rb & 63))
            case 792: case 824: {                                                   /* sraw, srawi */
                const unsigned n = (insn >> 1 & 0x3FF) == 824 ? B : (unsigned)(rb & 63);
                const int64_t v = (int32_t)s;
                const int64_t r = v >> (n > 31 ? 63 : n);
                u.ca(v < 0 && (n > 31 || (v & ((1ll << n) - 1))));
                SETA(r)
            }
            case 794: case 826: case 827: {                                         /* srad, sradi */
                const unsigned n = (insn >> 1 & 0x3FF) == 794 ? (unsigned)(rb & 127) : B | (insn >> 1 & 1) << 5;
                const int64_t v = (int64_t)s;
                const int64_t r = v >> (n > 63 ? 63 : n);
                u.ca(v < 0 && (n > 63 || (s & ((1ull << n) - 1))));
                SETA(r)
            }
            /* loads and stores */
            LDX(23, uint32_t, m) LDX(87, uint8_t, m) LDX(279, uint16_t, m) LDX(343, uint16_t, (int64_t)(int16_t)m)
            LDX(21, uint64_t, m) LDX(341, uint32_t, (int64_t)(int32_t)m)
            LDUX(55, uint32_t, m) LDUX(119, uint8_t, m) LDUX(311, uint16_t, m) LDUX(375, uint16_t, (int64_t)(int16_t)m)
            LDUX(53, uint64_t, m) LDUX(373, uint32_t, (int64_t)(int32_t)m)
            LDX(534, uint32_t, bs(m)) LDX(790, uint16_t, bs(m)) LDX(532, uint64_t, bs(m))
            STX(151, uint32_t) STX(215, uint8_t) STX(407, uint16_t) STX(149, uint64_t)
            STUX(183, uint32_t) STUX(247, uint8_t) STUX(439, uint16_t) STUX(181, uint64_t)
            case 662: { STORE(uint32_t, x, bs((uint32_t)s)) break; }
            case 918: { STORE(uint16_t, x, bs((uint16_t)s)) break; }
            case 660: { STORE(uint64_t, x, bs(s)) break; }
            case 535: { LOAD(uint32_t, x) f[D] = vmx_f(m); break; }
            case 567: { LOAD(uint32_t, ra + rb) g[A] = ra + rb; f[D] = vmx_f(m); break; }
            case 599: { LOAD(uint64_t, x) f[D] = as_d(m); break; }
            case 631: { LOAD(uint64_t, ra + rb) g[A] = ra + rb; f[D] = as_d(m); break; }
            case 663: { STORE(uint32_t, x, vmx_u((float)f[D])) break; }
            case 695: { STORE(uint32_t, ra + rb, vmx_u((float)f[D])) g[A] = ra + rb; break; }
            case 727: { STORE(uint64_t, x, as_u(f[D])) break; }
            case 759: { STORE(uint64_t, ra + rb, as_u(f[D])) g[A] = ra + rb; break; }
            case 983: { STORE(uint32_t, x, (uint32_t)as_u(f[D])) break; }           /* stfiwx */
            case 597: case 533: case 725: case 661: {                               /* lswi, lswx, stswi, stswx */
                const unsigned op = insn >> 1 & 0x3FF;
                const bool imm = op == 597 || op == 725, load = op == 597 || op == 533;
                const unsigned n = imm ? (B ? B : 32) : c->xer & 127;
                if (!n) break;
                MEM(imm ? a0 : x, n)
                for (unsigned i = 0; i < n; i++) {
                    uint64_t& r = g[(D + i / 4) & 31];
                    const unsigned sh = 24 - 8 * (i & 3);
                    if (!load) base[ea + i] = (uint8_t)(r >> sh);
                    else { if (!(i & 3)) r = 0; r |= (uint64_t)base[ea + i] << sh; }
                }
                break;
            }
            /* atomics: the store succeeds if the memory still holds what was read */
            case 20: { MEM(x, 4) if (ea & 3) STOP("misaligned atomic") uint32_t w = __atomic_load_n((uint32_t*)(base + ea), __ATOMIC_SEQ_CST); t_res = { ea, w, 4 }; g[D] = bs(w); break; }
            case 84: { MEM(x, 8) if (ea & 7) STOP("misaligned atomic") uint64_t w = __atomic_load_n((uint64_t*)(base + ea), __ATOMIC_SEQ_CST); t_res = { ea, w, 8 }; g[D] = bs(w); break; }
            case 150: case 214: {
                const uint8_t n = (insn >> 1 & 0x3FF) == 150 ? 4 : 8;
                MEM(x, n)
                bool ok = false;
                if (t_res.size == n && t_res.ea == ea) {
                    if (n == 4) { uint32_t want = (uint32_t)t_res.raw; ok = __atomic_compare_exchange_n((uint32_t*)(base + ea), &want, bs((uint32_t)s), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
                    else { uint64_t want = t_res.raw; ok = __atomic_compare_exchange_n((uint64_t*)(base + ea), &want, bs(s), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
                }
                t_res.size = 0;
                u.cr(0, (ok ? 2u : 0u) | c->xer >> 31);
                break;
            }
            /* special registers */
            case 19: g[D] = insn >> 20 & 1 ? c->cr & [&] { uint32_t k = 0; for (int i = 0; i < 8; i++) if (insn >> (19 - i) & 1) k |= 0xF0000000u >> 4 * i; return k; }() : c->cr; break;
            case 144: { uint32_t k = 0; for (int i = 0; i < 8; i++) if (insn >> (19 - i) & 1) k |= 0xF0000000u >> 4 * i; c->cr = (c->cr & ~k) | ((uint32_t)s & k); break; }
            case 339: case 371: case 467: {
                const unsigned spr = A | B << 5;
                if ((insn >> 1 & 0x3FF) == 467) {
                    if (spr == 8) c->lr = s; else if (spr == 9) c->ctr = s; else if (spr == 1) c->xer = (uint32_t)s;
                    else if (spr != 256) STOP("unknown special register")
                } else if (spr == 8) g[D] = c->lr; else if (spr == 9) g[D] = c->ctr; else if (spr == 1) g[D] = c->xer;
                else if (spr == 256) g[D] = 0xFFFFFFFFu;                            /* VRSAVE: every register */
                else if (spr == 268 || spr == 269) {                                /* time base: the PS3's 79.8 MHz */
                    const uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
                    const uint64_t tb = ns / 10000 * 798 + ns % 10000 * 798 / 10000;
                    g[D] = spr == 268 ? tb : tb >> 32;
                } else STOP("unknown special register")
                break;
            }
            case 512: u.cr(D >> 2, c->xer >> 28); c->xer &= 0x0FFFFFFFu; break;     /* mcrxr */
            /* order and cache */
            case 598: case 854: std::atomic_thread_fence(std::memory_order_seq_cst); break;   /* sync, lwsync, eieio */
            case 54: case 86: case 246: case 278: case 342: case 374: case 822: case 982: break;   /* cache hints */
            case 1014: { MEM(x & ~127ull, 128) memset(base + ea, 0, 128); break; }  /* dcbz: 128-byte lines */
            /* vector loads and stores */
            case 6: { const unsigned n = (unsigned)x & 15; for (unsigned i = 0; i < 16; i++) c->vr[D].b[i] = (uint8_t)(n + i); break; }
            case 38: { const unsigned n = 16 - ((unsigned)x & 15); for (unsigned i = 0; i < 16; i++) c->vr[D].b[i] = (uint8_t)(n + i); break; }
            case 103: case 359: { MEM(x & ~15ull, 16) memcpy(c->vr[D].b, base + ea, 16); break; }
            case 231: case 487: { MEM(x & ~15ull, 16) memcpy(base + ea, c->vr[D].b, 16); break; }
            case 7: { MEM(x, 1) c->vr[D].b[ea & 15] = base[ea]; break; }
            case 39: { MEM(x & ~1ull, 2) memcpy(c->vr[D].b + (ea & 15), base + ea, 2); break; }
            case 71: { MEM(x & ~3ull, 4) memcpy(c->vr[D].b + (ea & 15), base + ea, 4); break; }
            case 135: { MEM(x, 1) base[ea] = c->vr[D].b[ea & 15]; break; }
            case 167: { MEM(x & ~1ull, 2) memcpy(base + ea, c->vr[D].b + (ea & 15), 2); break; }
            case 199: { MEM(x & ~3ull, 4) memcpy(base + ea, c->vr[D].b + (ea & 15), 4); break; }
            case 519: case 775: { MEM(x, 1) const unsigned n = 16 - (ea & 15); uint8_t t[16] = {}; memcpy(t, base + ea, n); memcpy(c->vr[D].b, t, 16); break; }
            case 551: case 807: { MEM(x, 1) const unsigned n = ea & 15; uint8_t t[16] = {}; memcpy(t + 16 - n, base + (ea & ~15u), n); memcpy(c->vr[D].b, t, 16); break; }
            case 647: case 903: { MEM(x, 1) memcpy(base + ea, c->vr[D].b, 16 - (ea & 15)); break; }
            case 679: case 935: { MEM(x, 1) const unsigned n = ea & 15; memcpy(base + (ea & ~15u), c->vr[D].b + 16 - n, n); break; }
            default: STOP("unknown instruction")
            }
            break;
        }
#define LD(n, T, conv) case n: { LOAD(T, a0 + (uint64_t)simm) g[D] = (uint64_t)(conv); break; } \
        case n + 1: { LOAD(T, g[A] + (uint64_t)simm) g[A] += (uint64_t)simm; g[D] = (uint64_t)(conv); break; }
#define ST(n, T) case n: { STORE(T, a0 + (uint64_t)simm, g[D]) break; } \
        case n + 1: { STORE(T, g[A] + (uint64_t)simm, g[D]) g[A] += (uint64_t)simm; break; }
        LD(32, uint32_t, m) LD(34, uint8_t, m) LD(40, uint16_t, m) LD(42, uint16_t, (int64_t)(int16_t)m)
        ST(36, uint32_t) ST(38, uint8_t) ST(44, uint16_t)
        case 46: { MEM(a0 + (uint64_t)simm, 4 * (32 - D)) for (unsigned i = D; i < 32; i++) g[i] = rd<uint32_t>(base + ea + 4 * (i - D)); break; }
        case 47: { MEM(a0 + (uint64_t)simm, 4 * (32 - D)) for (unsigned i = D; i < 32; i++) wr<uint32_t>(base + ea + 4 * (i - D), (uint32_t)g[i]); break; }
        case 48: { LOAD(uint32_t, a0 + (uint64_t)simm) f[D] = vmx_f(m); break; }
        case 49: { LOAD(uint32_t, g[A] + (uint64_t)simm) g[A] += (uint64_t)simm; f[D] = vmx_f(m); break; }
        case 50: { LOAD(uint64_t, a0 + (uint64_t)simm) f[D] = as_d(m); break; }
        case 51: { LOAD(uint64_t, g[A] + (uint64_t)simm) g[A] += (uint64_t)simm; f[D] = as_d(m); break; }
        case 52: { STORE(uint32_t, a0 + (uint64_t)simm, vmx_u((float)f[D])) break; }
        case 53: { STORE(uint32_t, g[A] + (uint64_t)simm, vmx_u((float)f[D])) g[A] += (uint64_t)simm; break; }
        case 54: { STORE(uint64_t, a0 + (uint64_t)simm, as_u(f[D])) break; }
        case 55: { STORE(uint64_t, g[A] + (uint64_t)simm, as_u(f[D])) g[A] += (uint64_t)simm; break; }
        case 58: {
            const uint64_t ds = (uint64_t)(simm & ~3ll);
            switch (insn & 3) {
            case 0: { LOAD(uint64_t, a0 + ds) g[D] = m; break; }
            case 1: { LOAD(uint64_t, g[A] + ds) g[A] += ds; g[D] = m; break; }
            case 2: { LOAD(uint32_t, a0 + ds) g[D] = (uint64_t)(int64_t)(int32_t)m; break; }
            default: STOP("unknown instruction")
            }
            break;
        }
        case 62: {
            const uint64_t ds = (uint64_t)(simm & ~3ll);
            switch (insn & 3) {
            case 0: { STORE(uint64_t, a0 + ds, g[D]) break; }
            case 1: { STORE(uint64_t, g[A] + ds, g[D]) g[A] += ds; break; }
            default: STOP("unknown instruction")
            }
            break;
        }
        case 59: case 63: {
            const bool sg = insn >> 26 == 59;
            const double fa = f[A], fb = f[B], fc = f[insn >> 6 & 31];
            const unsigned x5 = insn >> 1 & 31;
            if (insn & 1) STOP("unknown instruction")   /* the record forms need the FP exception bits */
            if (x5 >= 18) {
                double r;
                switch (x5) {
                case 18: r = fa / fb; break;
                case 20: r = fa - fb; break;
                case 21: r = fa + fb; break;
                case 22: r = std::sqrt(fb); break;
                case 23: if (sg) STOP("unknown instruction") f[D] = fa >= 0.0 ? fc : fb; goto done;
                case 24: if (!sg) STOP("unknown instruction") r = 1.0 / fb; break;
                case 25: r = fa * fc; break;
                case 26: r = 1.0 / std::sqrt(fb); break;
                case 28: r = std::fma(fa, fc, -fb); break;
                case 29: r = std::fma(fa, fc, fb); break;
                case 30: r = std::fma(fa, fc, -fb); r = r != r ? r : -r; break;
                case 31: r = std::fma(fa, fc, fb); r = r != r ? r : -r; break;
                default: STOP("unknown instruction")
                }
                f[D] = sg ? (double)(float)r : r;
                break;
            }
            if (sg) STOP("unknown instruction")
            switch (insn >> 1 & 0x3FF) {
            case 0: case 32: {                                                      /* fcmpu, fcmpo */
                const uint32_t v = fa != fa || fb != fb ? 1 : fa < fb ? 8 : fa > fb ? 4 : 2;
                u.cr(D >> 2, v);
                c->fpscr = (c->fpscr & ~0xF000u) | v << 12;
                break;
            }
            case 12: f[D] = (double)(float)fb; break;
            case 14: f[D] = as_d(0xFFF8000000000000ull | (uint32_t)to_i32(fb, false)); break;
            case 15: f[D] = as_d(0xFFF8000000000000ull | (uint32_t)to_i32(fb, true)); break;
            case 814: f[D] = as_d((uint64_t)to_i64(fb, false)); break;
            case 815: f[D] = as_d((uint64_t)to_i64(fb, true)); break;
            case 846: f[D] = (double)(int64_t)as_u(fb); break;
            /* sign operations work on the bits: a NaN goes through as it is */
            case 40: f[D] = as_d(as_u(fb) ^ 1ull << 63); break;
            case 72: f[D] = fb; break;
            case 136: f[D] = as_d(as_u(fb) | 1ull << 63); break;
            case 264: f[D] = as_d(as_u(fb) & ~(1ull << 63)); break;
            case 583: f[D] = as_d(0xFFF8000000000000ull | c->fpscr); break;         /* mffs */
            case 711: {                                                             /* mtfsf */
                uint32_t k = 0;
                for (int i = 0; i < 8; i++) if (insn >> (24 - i) & 1) k |= 0xF0000000u >> 4 * i;
                const uint32_t v = (c->fpscr & ~k) | ((uint32_t)as_u(fb) & k);
                if (v & 3) STOP("floating-point rounding mode")
                c->fpscr = v;
                break;
            }
            default: STOP("unknown instruction")
            }
        done:
            break;
        }
        default: STOP("unknown instruction")
        }
        pc = next;
    }

stop:
    if (fault) { fault->what = why; fault->pc = pc; fault->insn = insn; fault->ea = ea; }
    return false;
}
