#!/usr/bin/env python3
"""Fewer checks around guest memory in the lifted PPU code (arm64_lift.py runs this over every file).

A guest load is `the address is ordinary memory? load : the runtime's vm_read*`. The lifted code asks that for every
field it reads, although one answer holds for the whole object: a pointer is either in ordinary memory or it is not, and a
field is never more than 32 KB away from it. So a load written `vm_read32(rg_9 + 0x14)` becomes

    ppu_brd32(rg_9, 0x14)    the first one: asks whether the pointer itself is in the window, then loads pointer + field
    ppu_nrd32(rg_9, 0x14)    asked already on every way here, and rg_9 has not changed since: loads

"On every way here" is a forward must-analysis over the function's labels and gotos. A label that is jumped back to starts
with nothing known, so a loop asks at least once a round: a loop that polls the graphics control page still reaches
vm_read32, which moves its fence on (GCM_REFPOLL). Any other load above the window that comes second gets the memory behind
it, which is what vm_read* returns there too (Nexus creates no raw SPUs, whose mailboxes would be the exception).

Stores keep a test each (an SPU's reservation is per 128-byte line and may appear at any time); they are only written with
pointer and field apart, and tell what a load after them may use. Float loads and stores go straight between memory and a
vector register (ppu_brdf, ppu_nrdf, ppu_bwrf).

The helpers are in ppu_recomp.h (ppu_gate_arm64.h and arm64_lift.py), for arm64 and for the Windows test build alike.
PPU_NEAR_OFF makes every one of them the full test again, to rule this pass out when looking for a fault.
"""
import re

RG = r"rg_(\d+)"
OFF = r"(-?0x[0-9A-F]+)"
FLD = re.compile(r"\{ uint32_t tmp = vm_read32\(" + RG + r" \+ " + OFF + r"\); float ftmp; memcpy\(&ftmp, &tmp, 4\); (rf_\d+) = ftmp; \}")
FSK = re.compile(r"\{ uint32_t tmp = PPU_STK_READ32\((rg_1 \+ -?0x[0-9A-F]+)\); float ftmp; memcpy\(&ftmp, &tmp, 4\); (rf_\d+) = ftmp; \}")
FST = re.compile(r"\{ float ftmp = \(float\)(rf_\d+); uint32_t tmp; memcpy\(&tmp, &ftmp, 4\); vm_write32\(" + RG + r" \+ " + OFF + r", tmp\); \}")
ACC = re.compile(r"\bvm_(read|write)(8|16|32|64)\(" + RG + r" \+ " + OFF + r"(\)|, )")
SET = re.compile(r"\b" + RG + r"\s*(?:[-+*/&|^]|<<|>>)?=(?!=)|&" + RG + r"\b|\+\+" + RG + r"\b|--" + RG + r"\b|\b" + RG + r"(?:\+\+|--)")
LABEL = re.compile(r"^(loc_[0-9A-F]+):")
GOTO = re.compile(r"\bgoto (loc_[0-9A-F]+);")
FUNC = re.compile(r"^(?:static )?void \w+\(ppu_context\* ctx\) \{")
ENDS = re.compile(r"^(?:goto loc_[0-9A-F]+;|\{ return; \}|return;)$")

stats = {"first": 0, "near": 0, "store": 0, "float load": 0, "float store": 0, "functions": 0}


def body(lines):
    """one function's lines, the first being its head"""
    at = {}
    for i, l in enumerate(lines):
        m = LABEL.match(l.strip())
        if m:
            at[m.group(1)] = i
    back = {t for i, l in enumerate(lines) for t in GOTO.findall(l) if at.get(t, -1) <= i}
    known = {}                  # label -> what holds on every goto seen so far
    here = set()                # registers whose value was asked about; None: this line is not reached from above
    out = [lines[0]]
    for i, l in enumerate(lines[1:], 1):
        t = l.strip()
        m = LABEL.match(t)
        if m:
            k = m.group(1)
            if k in back:
                here = set()
            else:
                s = known.get(k)
                here = (here & s if here is not None else set(s)) if s is not None else (here if here is not None else set())
            if t == m.group(0):
                out.append(l)
                continue
        if here is None:        # code after a goto without a label: never run
            here = set()
        first_set = {}
        for m in SET.finditer(l):
            r = next(g for g in m.groups() if g)
            e = l.find(";", m.end())    # `rg_4 = vm_read32(rg_4 + 0x14);` reads before it sets
            first_set.setdefault(r, e if e >= 0 else m.start())
        gained = set()

        def ask(r, pos):
            """1: known already. The line's own later statements must not have changed the register first."""
            if first_set.get(r, 1 << 30) < pos:
                return None
            if r in here or r in gained:
                return 1
            gained.add(r)
            return 0

        def fld(m):
            a = ask(m.group(1), m.start())
            stats["float load"] += 1
            stats["near" if a else "first"] += 1
            return "%s = ppu_%s(rg_%s, %s);" % (m.group(3), "nrdf" if a else "brdf", m.group(1), m.group(2))

        def fst(m):
            stats["float store"] += 1
            ask(m.group(2), m.start())
            return "ppu_bwrf(rg_%s, %s, (float)%s);" % (m.group(2), m.group(3), m.group(1))

        def acc(m):
            rw, n, r, off, tail = m.groups()
            a = ask(r, m.start())
            if rw == "write":
                stats["store"] += 1
                return "ppu_bwr%s(rg_%s, %s, " % (n, r, off)
            stats["near" if a else "first"] += 1
            return "ppu_%s%s(rg_%s, %s%s" % ("nrd" if a else "brd", n, r, off, tail)

        n = FLD.sub(fld, l, count=1)
        if n == l:
            n = FST.sub(fst, l, count=1)
        if n == l:
            n = FSK.sub(lambda m: "%s = ppu_stk_readf(%s);" % (m.group(2), m.group(1)), l, count=1)
        if n == l and "vm_" in l:
            # `a ? vm_read..(rg_9 ..) : ..` would make an answer depend on the way taken: such a line answers nothing
            n = ACC.sub(acc, l)
            if "?" in l or "&&" in l or "||" in l or "for" in l:
                q = min((l.find(x) for x in ("?", "&&", "||", "for") if x in l))
                if any(m.start() > q for m in ACC.finditer(l)):
                    n, gained = l, set()
        for tgt in GOTO.findall(l):
            # what the line asked counts for its goto too: the load comes before the jump
            s = (here | gained) - set(first_set)
            known[tgt] = known[tgt] & s if tgt in known else s
        here = (here | gained) - set(first_set)
        if ENDS.match(t):
            here = None
        out.append(n)
    return out


def convert(s):
    L = s.split("\n")
    out, i = [], 0
    while i < len(L):
        if not FUNC.match(L[i]) or L[i].rstrip().endswith("}"):
            out.append(L[i])
            i += 1
            continue
        j = i + 1
        while L[j] != "}":
            j += 1
        out += body(L[i:j])
        stats["functions"] += 1
        i = j
    return "\n".join(out)


# The Windows test build's form of the helpers (goes after its gate). The arm64 form is in ppu_gate_arm64.h.
WINDOWS = r'''#if defined(PPU_RECOMP_INLINE_VM)
/* scripts/android/ppu_near.py writes these: pointer and field apart. brd: the first load through a pointer asks whether
 * it is ordinary memory; nrd: one before it did. The guest address wraps at 32 bits, as before. */
#if defined(PPU_FASTMEM) && !defined(PPU_NEAR_OFF)
#define PPU_NEAR_TOP 0xDFFF0000u
#define PPU_NEAR_RD(N) \
    static inline uint##N##_t ppu_brd##N(uint64_t b, int32_t o) \
    { return __builtin_expect((uint32_t)b <= PPU_NEAR_TOP, 1) ? ppu_stk_read##N(b + (int64_t)o) : (vm_read##N)(b + (int64_t)o); } \
    static inline uint##N##_t ppu_nrd##N(uint64_t b, int32_t o) { return ppu_stk_read##N(b + (int64_t)o); }
#else
#define PPU_NEAR_RD(N) \
    static inline uint##N##_t ppu_brd##N(uint64_t b, int32_t o) { return ppu_inl_read##N(b + (int64_t)o); } \
    static inline uint##N##_t ppu_nrd##N(uint64_t b, int32_t o) { return ppu_inl_read##N(b + (int64_t)o); }
#endif
#define PPU_NEAR_WR(N) \
    static inline void ppu_bwr##N(uint64_t b, int32_t o, uint##N##_t v) { ppu_inl_write##N(b + (int64_t)o, v); }
PPU_NEAR_RD(8) PPU_NEAR_RD(16) PPU_NEAR_RD(32) PPU_NEAR_RD(64)
PPU_NEAR_WR(8) PPU_NEAR_WR(16) PPU_NEAR_WR(32) PPU_NEAR_WR(64)
static inline float ppu_f_of(uint32_t t) { float f; memcpy(&f, &t, 4); return f; }
static inline float ppu_brdf(uint64_t b, int32_t o) { return ppu_f_of(ppu_brd32(b, o)); }
static inline float ppu_nrdf(uint64_t b, int32_t o) { return ppu_f_of(ppu_nrd32(b, o)); }
static inline float ppu_stk_readf(uint64_t a) { return ppu_f_of(ppu_stk_read32(a)); }
static inline void ppu_bwrf(uint64_t b, int32_t o, float v) { uint32_t t; memcpy(&t, &v, 4); ppu_bwr32(b, o, t); }
#endif
'''
