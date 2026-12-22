#!/usr/bin/env python3
"""Registers in locals over the whole lift (the successor of ppu_locals.py).

usage: python -I ppu_regs.py <plain lift dir> <out dir> [--jobs N] [--poison] [--stats]

ppu_locals.py keeps r0-r31, f0-f31, CR, XER and CTR in C locals inside one function, and writes
every changed one back to ctx before each guest call and each return, then reloads all of them after
each call: it sees one function at a time, so it must assume a callee reads and changes everything.
This pass reads the whole lift first and works out, for every function,

  READ  the registers whose value on entry it (or anything it calls) may read,
  MOD   the registers that may hold something else when it returns,
  OUT   the registers some caller reads after it returns,

and then hands over only those: a call writes back what is dirty and in READ (or in MOD and still
needed afterwards), and reloads what is in MOD and still needed. Carry and condition-field results
that nothing reads are no longer stored at every call and return, so the compiler drops them.

r14-r31 / f14-f31: a function that saves one on entry and puts it back at every exit (the lifter's
_cs_N snapshots; the f registers are paired here by the same rule) leaves it out of MOD, its save is
not a read, and the store to the guest stack is dropped: nothing reads that slot any more. The
caller keeps the value in its own local, so ctx may hold an old value of a preserved register while
a callee runs. That is only visible to host code that looks at ctx: NEXUS-PATCH lines, system calls
and the call sites in FULL_SITES get a full write-back.

Tail calls (g_trampoline_fn = X; return) become real ones (clang::musttail), so a direct call no
longer has to look at the thread-local trampoline afterwards.

What is assumed, besides the shape of the lifted code (checked; anything unknown stops the run):
an indirect callee, a system call and an HLE function keep the PPC ABI's preserved registers
(r14-r31, f14-f31, cr2-cr4). PPU_CSCHECK=1 (ppu_loader.cpp) checks that at run time.

--poison: a test build. Every register this pass leaves stale in ctx at a call or a return is
overwritten with a marker there, so a wrong READ or OUT set shows at once.

Line numbers are kept, one input line = one output line.
"""
import concurrent.futures as cf
import collections
import glob
import os
import pickle
import re
import sys
import time

NG, NF = 32, 32
def G(i): return 1 << i
def F(i): return 1 << (32 + i)
def C(i): return 1 << (64 + i)
CA, XR, CTR = 1 << 72, 1 << 73, 1 << 74
ALL = (1 << 75) - 1
def ors(xs):
    r = 0
    for x in xs:
        r |= x
    return r
VOL = ors([G(0)] + [G(i) for i in range(3, 13)] + [F(i) for i in range(14)] +
          [C(i) for i in (0, 1, 5, 6, 7)]) | CA | XR | CTR
FIXED = G(1) | G(2) | G(13)
# What an unknown callee may read: the argument registers (r11 with them: the system call number), and
# the call target. Not r0, r12, CR or XER, which carry nothing into a function.
CALL_IN = ors([G(i) for i in range(3, 12)] + [F(i) for i in range(1, 14)]) | CTR | FIXED
CALL_MOD = VOL | G(2)                 # ... and change
R1 = G(1)
NVG = ors(G(i) for i in range(14, 32))
NVF = ors(F(i) for i in range(14, 32))
# What an unknown caller may read after a return: the results, and everything it takes as preserved.
RET_ABI = ors([G(3), G(4), G(5), G(6), F(1), F(2), F(3), F(4), C(2), C(3), C(4)]) | FIXED | NVG | NVF
TOP = "top"

# Two kinds of "needed", in one number: the low half is a register some line of the lift reads; the high
# half (<< SH) one that only an unknown reader might take (an argument of a call through a pointer, a
# result handed to a caller the lift does not show). The second kind ends at a call: a volatile register
# does not survive one, so nothing can pass it on -- except the results r3, r4, f1, f2.
SH = 75
def un(x): return (x | x >> SH) & ALL
def both(x): return x | x << SH
SOFT_KEEP = (ALL & ~VOL | G(3) | G(4) | F(1) | F(2)) << SH
def past_call(lo): return lo & (ALL | SOFT_KEEP)
UNK_IN = FIXED | CTR | CALL_IN << SH
SYS_IN = UNK_IN | G(11)
RET_IN = RET_ABI & ~VOL | (RET_ABI & VOL) << SH

# Call sites (return address) whose callee ends in a system call where the runtime reads the
# caller's registers (sys_timer.c, RACACIT_FENCE_WAIT): everything is written back there.
FULL_SITES = {0x006CDE78, 0x005F70BC, 0x00570B5C, 0x005F70B4}

HDR = re.compile(r'^void (func_[0-9A-F]+)\(ppu_context\* ctx\) \{$')
LABEL = re.compile(r'^(loc_[0-9A-F]+):\s*;?\s*$')
CALL = re.compile(r'^ctx->lr = (0x[0-9A-Fa-f]+); (func_[0-9A-F]+)\(ctx\); DRAIN_TRAMPOLINE\(ctx\);$')
ICALL = re.compile(r'^(?:if \(/\* cond: \w+ \*/ 1\) \{ )?ps3_indirect_call\(ctx\); DRAIN_TRAMPOLINE\(ctx\);(?: \})?$')
CICALLR = re.compile(r'^(?:if \((.*)\) \{ ps3_indirect_call\(ctx\); DRAIN_TRAMPOLINE\(ctx\); return; \}|'
                     r'ps3_indirect_call\(ctx\); (?:DRAIN_TRAMPOLINE\(ctx\); )?return;)$')
HLE = re.compile(r'^ps3_hle_call\(0x[0-9A-Fa-f]+u?, ctx\); return;$')
SWITCH = re.compile(r'^switch \(\(uint32_t\)ctx->ctr\) \{ ((?:case 0x[0-9A-Fa-f]+u: goto loc_[0-9A-F]+;\s*)+)'
                    r'default: ps3_indirect_call\(ctx\); return; \} return;$')
TAIL = re.compile(r'^(?:if \((.*)\) )?\{ g_trampoline_fn = \(void\(\*\)\(void\*\)\)(func_[0-9A-F]+); return; \}$')
RET = re.compile(r'^(?:if \((.*)\) )?return;$')
GOTO = re.compile(r'^(?:if \((.*)\) )?goto (loc_[0-9A-F]+);$')
ANYGOTO = re.compile(r'\bgoto\s+(loc_[0-9A-F]+)\s*;')
ESC = re.compile(r'\bctx\b(?!\s*->)')
PLAIN_PATCH = re.compile(r'/\* NEXUS-PATCH (?:zp-late|spin-hint)')     # hooks that take no ctx

CS_REG = re.compile(r'^uint64_t _cs_(\d+) = ctx->gpr\[(\d+)\];$')
CS_REST = re.compile(r'^ctx->gpr\[(\d+)\] = _cs_(\d+);$')
SAVE_G = re.compile(r'^vm_write64\(ctx->gpr\[1\] \+ (-?0x[0-9A-Fa-f]+|-?\d+), ctx->gpr\[(1[4-9]|2\d|3[01])\]\);$')
SAVE_F = re.compile(r'^\{ uint64_t tmp; memcpy\(&tmp, &ctx->fpr\[(1[4-9]|2\d|3[01])\], 8\); '
                    r'vm_write64\(ctx->gpr\[1\] \+ (-?0x[0-9A-Fa-f]+|-?\d+), tmp\); \}$')
LOAD_F = re.compile(r'^\{ uint64_t tmp = vm_read64\(ctx->gpr\[1\] \+ (-?0x[0-9A-Fa-f]+|-?\d+)\); '
                    r'memcpy\(&ctx->fpr\[(1[4-9]|2\d|3[01])\], &tmp, 8\); \}$')
CS_MEM = re.compile(r'^uint64_t _cs_(\d+) = vm_read64\(ctx->gpr\[1\] \+ (-?0x[0-9A-Fa-f]+|-?\d+)\);$')
LOAD_G = re.compile(r'^ctx->gpr\[(1[4-9]|2\d|3[01])\] = vm_read64\(ctx->gpr\[1\] \+ (-?0x[0-9A-Fa-f]+|-?\d+)\);$')
R1_ACC = re.compile(r'vm_(read|write)(8|16|32|64)\(ctx->gpr\[1\] \+ (-?0x[0-9A-Fa-f]+|-?\d+)')
R1_ADDR = re.compile(r'ctx->gpr\[1\] \+ \(int64_t\)\((-?0x[0-9A-Fa-f]+|-?\d+)\)|'
                     r'uint64_t _a = ctx->gpr\[1\]; uint64_t _r = _a \+ \(uint64_t\)\(int64_t\)\((-?0x[0-9A-Fa-f]+|-?\d+)\)')
R1_ALLOC = re.compile(r'^vm_write64\(ctx->gpr\[1\] \+ (-0x[0-9A-Fa-f]+), ctx->gpr\[1\]\); ctx->gpr\[1\] \+= (-0x[0-9A-Fa-f]+);$')
R1_POP = re.compile(r'^ctx->gpr\[1\] = ctx->gpr\[1\] \+ \(int64_t\)\((-?0x[0-9A-Fa-f]+|-?\d+)\);$')
R1_WRITE = re.compile(r'ctx->gpr\[1\] (?:=(?!=)|[+\-|&^]=)|&ctx->gpr\[1\]')

# CR, field by field.
SETF = re.compile(r'ctx->cr\s*=\s*\(ctx->cr & ~\(0xFu\s*<<\s*(\d+)\)\)\s*\|\s*\((\w+)\s*<<\s*(\d+)\);')
SETF_SC = re.compile(r'ctx->cr = \(ctx->cr & ~\(0xFu << (\d+)\)\) \| \(_sc \? \(2u << (\d+)\) : 0u\);')
SETF_C0 = re.compile(r'ctx->cr = \(ctx->cr & 0x0FFFFFFFu\) \| \(_c << 28\);')
MCRF = re.compile(r'\{ uint32_t field = \(ctx->cr >> (\d+)\) & 0xF; ctx->cr = \(ctx->cr & ~\(0xFu << (\d+)\)\) \| \(field << (\d+)\); \}')
SETB = re.compile(r'ctx->cr = \(ctx->cr & ~\(1u << \(31 - (\d+)\)\)\) \| \((.*?) << \(31 - (\d+)\)\);')
RDF = re.compile(r'\(\(ctx->cr >> (\d+)\) & (\d+)\)')
RDB = re.compile(r'\(ctx->cr >> \(31 - (\d+)\)\) & 1')
MFCR = re.compile(r'^ctx->gpr\[(\d+)\] = ctx->cr;$')
MTCRF = re.compile(r'^ctx->cr = \(ctx->cr & 0x([0-9A-Fa-f]+)u\) \| \(\(uint32_t\)ctx->gpr\[(\d+)\] & 0x([0-9A-Fa-f]+)u\);$')
MTCR = re.compile(r'^ctx->cr = \(uint32_t\)ctx->gpr\[(\d+)\];$')
SETCA = re.compile(r'ctx->xer = \(ctx->xer & ~\(1u << 29\)\) \| ')
RDCA = re.compile(r'\(ctx->xer >> 29\) & 1')
RDSO = re.compile(r'\(ctx->xer >> 31\) & 1u')
CRGET = " | ".join(f"(rc{i}_ << {28 - 4 * i})" for i in range(8))

TOK = re.compile(r'\b(rg_(\d+)|rf_(\d+)|rc(\d)_|rca_|rxer_|rctr_)(?![0-9A-Za-z_])')


def bit_of(m):
    if m.group(2) is not None: return G(int(m.group(2)))
    if m.group(3) is not None: return F(int(m.group(3)))
    if m.group(4) is not None: return C(int(m.group(4)))
    return {"rca_": CA, "rxer_": XR, "rctr_": CTR}[m.group(1)]


def bits(mask):
    while mask:
        b = mask & -mask
        yield b.bit_length() - 1
        mask ^= b


def wb(mask):
    """ctx <- locals"""
    out = []
    cr = 0
    for i in bits(mask):
        if i < 32: out.append(f"ctx->gpr[{i}] = rg_{i}; ")
        elif i < 64: out.append(f"ctx->fpr[{i - 32}] = rf_{i - 32}; ")
        elif i < 72: cr |= 1 << (i - 64)
        elif i == 74: out.append("ctx->ctr = rctr_; ")
    if cr:
        fs = [i for i in range(8) if cr >> i & 1]
        keep = 0xFFFFFFFF
        for i in fs: keep &= ~(0xF << (28 - 4 * i))
        val = " | ".join(f"(rc{i}_ << {28 - 4 * i})" for i in fs)
        out.append(f"ctx->cr = {val}; " if not keep else f"ctx->cr = (ctx->cr & 0x{keep:08X}u) | {val}; ")
    if mask & CA and mask & XR: out.append("ctx->xer = rxer_ | rca_; ")
    elif mask & CA: out.append("ctx->xer = (ctx->xer & ~(1u << 29)) | rca_; ")
    elif mask & XR: out.append("ctx->xer = (ctx->xer & (1u << 29)) | rxer_; ")
    return "".join(out)


def load_of(i):
    if i < 32: return f"rg_{i}", f"ctx->gpr[{i}]", "uint64_t"
    if i < 64: return f"rf_{i - 32}", f"ctx->fpr[{i - 32}]", "double"
    if i < 72: return f"rc{i - 64}_", f"(ctx->cr >> {28 - 4 * (i - 64)}) & 15u", "uint32_t"
    if i == 72: return "rca_", "ctx->xer & (1u << 29)", "uint32_t"
    if i == 73: return "rxer_", "ctx->xer & ~(1u << 29)", "uint32_t"
    return "rctr_", "ctx->ctr", "uint64_t"


def rl(mask):
    return "".join("%s = %s; " % load_of(i)[:2] for i in bits(mask))


def poison(mask):
    out = []
    for i in bits(mask):
        if i < 32: out.append(f"ctx->gpr[{i}] = 0xBAD0BAD0BAD0BAD0ull; ")
        elif i < 64: out.append(f"ctx->fpr[{i - 32}] = -1.2345e+200; ")
        elif i == 74: out.append("ctx->ctr = 0xBAD0BAD0u; ")
    return "".join(out)


def poison_locals(mask):
    return "".join(f"rg_{i} = 0xBAD2BAD2BAD2BAD2ull; " if i < 32 else f"rf_{i - 32} = -1.2345e+201; "
                   for i in bits(mask) if i < 64)


class Bad(Exception):
    pass


# arithmetic written more cheaply (HELPERS below)
FP1 = re.compile(r'ppu_fp_single\(ppu_(fadd|fsub|fmul|fdiv|fmadd_core)\(([^()]*)\)\)')
VPERM = re.compile(re.escape("uint8_t tmp[16]; for (int i = 0; i < 16; i++) { uint8_t sel = c[i] & 0x1F; tmp[i] = (sel < 16) ? "
                             "a[sel] : b[sel - 16]; } memcpy(d, tmp, 16); }"))
LVLX = re.compile(re.escape("for (int i = 0; i < 16; i++) d[i] = (sh + (uint32_t)i < 16) ? m[sh + i] : 0; }"))
LVRX = re.compile(re.escape("for (int i = 0; i < 16; i++) d[i] = ((uint32_t)i >= 16u - sh) ? m[i - (int)(16u - sh)] : 0; }"))


def localize(s):
    """One lifted line with its registers as locals. Raises Bad on a form it does not know."""
    if "ctx->cr" in s:
        m = MFCR.match(s)
        if m: return f"rg_{m.group(1)} = (uint32_t)({CRGET});"
        m = MTCR.match(s)
        if m:
            v = f"(uint32_t)rg_{m.group(1)}"
            return "{ const uint32_t v_ = %s; %s }" % (v, " ".join(f"rc{i}_ = (v_ >> {28 - 4 * i}) & 15u;" for i in range(8)))
        m = MTCRF.match(s)
        if m:
            keep, src, take = int(m.group(1), 16), m.group(2), int(m.group(3), 16)
            if keep ^ take != 0xFFFFFFFF: raise Bad("mtcrf masks")
            fs = []
            for i in range(8):
                n = take >> (28 - 4 * i) & 15
                if n not in (0, 15): raise Bad("mtcrf partial field")
                if n: fs.append(f"rc{i}_ = (v_ >> {28 - 4 * i}) & 15u;")
            return "{ const uint32_t v_ = (uint32_t)rg_%s; %s }" % (src, " ".join(fs))

        def fld(sh):
            sh = int(sh)
            if sh % 4 or sh > 28: raise Bad("cr shift")
            return 7 - sh // 4

        def setf(mm):
            if mm.group(1) != mm.group(3): raise Bad("cr field shift")
            return f"rc{fld(mm.group(1))}_ = {mm.group(2)};"

        def setsc(mm):
            if mm.group(1) != mm.group(2): raise Bad("cr field shift")
            return f"rc{fld(mm.group(1))}_ = _sc ? 2u : 0u;"

        def mcrf(mm):
            if mm.group(2) != mm.group(3): raise Bad("mcrf shift")
            return f"rc{fld(mm.group(2))}_ = rc{fld(mm.group(1))}_;"

        def setb(mm):
            if mm.group(1) != mm.group(3): raise Bad("cr bit shift")
            b = int(mm.group(1))
            return f"rc{b // 4}_ = (rc{b // 4}_ & ~{1 << (3 - b % 4)}u) | ({mm.group(2)} << {3 - b % 4});"

        def rdf(mm):
            if int(mm.group(2)) > 15: raise Bad("cr mask")
            return f"(rc{fld(mm.group(1))}_ & {mm.group(2)})"

        def rdb(mm):
            b = int(mm.group(1))
            return f"(rc{b // 4}_ >> {3 - b % 4}) & 1"
        s = MCRF.sub(mcrf, s)
        s = SETF.sub(setf, s)
        s = SETF_SC.sub(setsc, s)
        s = SETF_C0.sub("rc0_ = _c;", s)
        s = RDF.sub(rdf, s)
        s = RDB.sub(rdb, s)
        s = SETB.sub(setb, s)
        if "ctx->cr" in s: raise Bad("cr form: " + s[:160])
    if "ctx->xer" in s:
        s = SETCA.sub("rca_ = ", s)
        s = RDCA.sub("(rca_ >> 29) & 1", s)
        s = RDSO.sub("(rxer_ >> 31) & 1u", s)
        s = re.sub(r'(ppc_sra[wd])\(&ctx->xer,', r'\1(&rca_,', s)
        if "ctx->xer" in s: raise Bad("xer form: " + s[:160])
    s = re.sub(r'ctx->gpr\[(\d+)\]', r'rg_\1', s)
    s = re.sub(r'ctx->fpr\[(\d+)\]', r'rf_\1', s)
    s = re.sub(r'ctx->ctr\b', 'rctr_', s)
    if re.search(r'ctx->(gpr|fpr)', s): raise Bad("register array: " + s[:160])
    s = FP1.sub(r'ppu_\1_s(\2)', s)
    s = VPERM.sub("ppu_vperm(d, a, b, c); }", s)
    s = LVLX.sub("ppu_lvlx(d, m, sh); }", s)
    s = LVRX.sub("ppu_lvrx(d, m, sh); }", s)
    # a load off the stack pointer needs no window test (ppu_recomp.h, ppu_stk_read*)
    s = re.sub(r'\bvm_read(8|16|32|64)\((rg_1 \+ -?(?:0x[0-9A-Fa-f]+|\d+))\)', r'PPU_STK_READ\1(\2)', s)
    return s


COND_WORDS = re.compile(r'\b(if|for|while|else|switch|do)\b')


def effects(t):
    """(use, kill, write) of a localized line."""
    s = re.sub(r'/\*.*?\*/', '', t)
    may = COND_WORDS.search(s) is not None
    # `if (((rctr_ = (uint32_t)(rctr_ - 1)) != 0)) goto`: the write is in the condition, always done
    u = k = w = 0
    for m in TOK.finditer(s):
        b = bit_of(m)
        rest = s[m.end():]
        before = s[:m.start()].rstrip()
        if s[:m.start()].endswith("&") and not before.endswith("&&"):
            head = before[:-1].rstrip()
            if m.group(1) == "rca_" and re.search(r'ppc_sra[wd]\($', head):
                w |= b; k |= b
            elif head.endswith("memcpy("):
                w |= b
                if not may and re.match(r',\s*&\w+,\s*8\)', rest): k |= b
                else: u |= b
            elif re.search(r'memcpy\(&?\w+,$', head):
                u |= b
            else:
                raise Bad("address of a register: " + s[:160])
            continue
        r = rest.lstrip()
        if re.match(r'=(?!=)', r):
            w |= b
            if not may or m.group(1) == "rctr_" and re.match(r'^\s*if \(\(\(rctr_ = ', s): k |= b
        elif re.match(r'(\+|-|\*|/|%|\||&|\^|<<|>>)=(?!=)', r) or r.startswith("++") or r.startswith("--"):
            u |= b; w |= b
        else:
            u |= b
    return u, k, w


# Line kinds
N, LAB, KCALL, KICALL, KCICALLR, KSYS, KHLE, KSWITCH, KTAIL, KRET, KGOTO, KFULL = range(12)


class Fn:
    __slots__ = ("name", "file", "hdr", "kind", "txt", "use", "kill", "write", "arg", "tgt", "cond",
                 "rest", "save", "used", "succ", "cont", "raw", "nodes", "calls", "tails", "r1ops",
                 "csg", "csf", "odd", "fops", "snap")


def strip_comment(s):
    return re.sub(r'\s*/\*(?:(?!\*/).)*\*/\s*$', '', s).rstrip()


def parse_fn(name, body):
    f = Fn()
    f.name = name
    n = len(body)
    f.kind = [N] * n; f.txt = [None] * n; f.use = [0] * n; f.kill = [0] * n; f.write = [0] * n
    f.arg = [None] * n; f.tgt = [()] * n; f.cond = [False] * n
    f.odd = []
    f.rest = [0] * n; f.save = [0] * n; f.cont = [False] * n; f.r1ops = [None] * n
    labels = {}
    raw = [l.strip() for l in body]
    f.raw = raw
    for k in range(1, n):
        if raw[k].startswith("else"): f.cont[k] = True
    used = 0
    csg = 0

    def full(k, s):
        """A line that gets the whole ctx: a patch hook, or anything this pass does not know. Hooks keep
        the preserved registers unless the line sets one."""
        f.kind[k] = KFULL; f.txt[k] = s; f.cond[k] = True
        f.tgt[k] = tuple(ANYGOTO.findall(s))
        f.arg[k] = bool(re.search(r'\breturn\b', s))
        w = CALL_MOD
        for m in re.finditer(r'ctx->([gf])pr\[(\d+)\]\s*[-+|&^]?=(?!=)|&ctx->([gf])pr\[(\d+)\]', s):
            i = int(m.group(2) or m.group(4))
            w |= G(i) if (m.group(1) or m.group(3)) == "g" else F(i)
        if re.search(r'ctx->cr\s*=(?!=)', s): w |= ors(C(i) for i in range(8))
        f.write[k] = w
    for k, s in enumerate(raw):
        if "//" in re.sub(r'"(?:\\.|[^"\\])*"', '""', re.sub(r'/\*.*?\*/', '', s)):
            raise Bad(f"{name}: // comment: {s[:120]}")
        patched = "NEXUS-PATCH" in s and not PLAIN_PATCH.search(s)
        if patched or f.cont[k] or (k + 1 < n and f.cont[k + 1]):
            full(k, s)
            continue
        m = LABEL.match(s)
        if m:
            f.kind[k] = LAB; f.txt[k] = s; labels[m.group(1)] = k
            continue
        c = strip_comment(s)
        m = CALL.match(c)
        if m:
            f.kind[k] = KCALL; f.arg[k] = (m.group(2), int(m.group(1), 16), m.group(1)); continue
        if ICALL.match(c):
            f.kind[k] = KICALL; continue
        if c == "lv2_syscall(ctx);":
            f.kind[k] = KSYS; continue
        if HLE.match(c):
            f.kind[k] = KHLE; f.txt[k] = c; continue
        m = SWITCH.match(c)
        if m:
            f.kind[k] = KSWITCH; f.arg[k] = m.group(1).strip()
            f.tgt[k] = tuple(ANYGOTO.findall(m.group(1))); f.use[k] = CTR; used |= CTR
            continue
        kd = None
        m = CICALLR.match(c)
        if m: kd = KCICALLR; co = m.group(1)
        if kd is None:
            m = TAIL.match(c)
            if m: kd = KTAIL; co = m.group(1); f.arg[k] = m.group(2)
        if kd is None:
            m = RET.match(c)
            if m: kd = KRET; co = m.group(1)
        if kd is None:
            m = GOTO.match(c)
            if m: kd = KGOTO; co = m.group(1); f.tgt[k] = (m.group(2),)
        if kd is not None:
            f.kind[k] = kd
            f.cond[k] = co is not None
            if co is not None:
                t = localize(co)
                if ESC.search(t): raise Bad(f"{name}: ctx in a condition: {s[:160]}")
                f.txt[k] = t
                u, kk, w = effects("if (" + t + ") goto")
                f.use[k], f.kill[k], f.write[k] = u, kk, w
                used |= u | w
            continue
        if ESC.search(re.sub(r'/\*.*?\*/', '', s)):
            full(k, s)
            f.odd.append(re.sub(r'0x[0-9A-Fa-f]+', 'K', s)[:160])
            continue
        if "g_trampoline_fn" in s or re.search(r'\b(return|goto)\b', re.sub(r'/\*.*?\*/', '', s)):
            if "nexus_zp_late" not in s:
                raise Bad(f"{name}: unknown control line: {s[:200]}")
            f.kind[k] = KGOTO; f.cond[k] = True; f.tgt[k] = tuple(ANYGOTO.findall(s))
            t = re.match(r'^if \((.*)\) goto ', s).group(1)
            f.txt[k] = localize(t); u, kk, w = effects("if (" + f.txt[k] + ") goto")
            f.use[k], f.kill[k], f.write[k] = u, kk, w
            used |= u | w
            continue
        t = localize(s)
        f.txt[k] = t
        u, kk, w = effects(t)
        m = CS_REG.match(s)
        if m:
            r = int(m.group(1))
            if r != int(m.group(2)): raise Bad("cs mismatch")
            for j in range(k):         # a snapshot of the entry value, or this pass has it wrong
                if f.write[j] & G(r) or f.kind[j] not in (N, KFULL) or f.kind[j] == KFULL and "NEXUS-PATCH" not in raw[j]:
                    raise Bad(f"{name}: _cs_ after other code: {raw[j][:120]}")
            csg |= G(r)
            f.save[k] = G(r)          # a read only if the function does not put it back
        m = CS_REST.match(s)
        if m:
            f.rest[k] = -G(int(m.group(1)))      # resolved below: only a register snapshot counts
        f.use[k], f.kill[k], f.write[k] = u, kk, w
        used |= u | w
        m = R1_ALLOC.match(s)
        if m:
            if m.group(1) != m.group(2): raise Bad(f"{name}: stdu {s}")
            f.r1ops[k] = int(m.group(1), 16)
        else:
            m = R1_POP.match(s)
            if m: f.r1ops[k] = int(m.group(1), 0)
            elif R1_WRITE.search(s): f.r1ops[k] = TOP
    for k in range(n):
        if f.rest[k] < 0:
            r = -f.rest[k]
            f.rest[k] = r if r & csg else 0
    f.csg = csg
    frame_ops(f)
    f.csf = 0
    pair_saves(f)
    f.used = used
    succ = []
    for k in range(n):
        kd = f.kind[k]
        out = []
        if kd in (KRET, KTAIL, KCICALLR, KGOTO):
            if f.cond[k] and k + 1 < n: out.append(k + 1)
        elif kd in (KHLE, KSWITCH):
            pass
        elif k + 1 < n:
            out.append(k + 1)
        for g in f.tgt[k]:
            if g not in labels: raise Bad(f"{name}: goto to unknown label {g}")
            out.append(labels[g])
        succ.append(tuple(out))
    f.succ = succ
    f.calls = [f.arg[k][0] for k in range(n) if f.kind[k] == KCALL]
    f.tails = [f.arg[k] for k in range(n) if f.kind[k] == KTAIL]
    return f


def frame_ops(f):
    """Per line, what matters for "does this register hold what the caller had in it" across the pieces of a
    cut-up function: ("s", offset, reg) a preserved register stored to the frame, ("k", offset, size) another
    store there, ("l", offset, reg) a reload, ("c", reg) a restore from the _cs_ snapshot. f.snap: where
    the snapshots come from (None = the register itself, else the frame offset)."""
    f.fops = [None] * len(f.raw)
    f.snap = {}
    for k, s in enumerate(f.raw):
        if f.kind[k] != N: continue
        m = CS_REG.match(s)
        if m: f.snap[G(int(m.group(1)))] = None; continue
        m = CS_MEM.match(s)
        if m: f.snap[G(int(m.group(1)))] = int(m.group(2), 0); continue
        m = CS_REST.match(s)
        if m: f.fops[k] = ("c", G(int(m.group(1)))); continue
        m = SAVE_G.match(s)
        if m: f.fops[k] = ("s", int(m.group(1), 0), G(int(m.group(2)))); continue
        m = SAVE_F.match(s)
        if m: f.fops[k] = ("s", int(m.group(2), 0), F(int(m.group(1)))); continue
        m = LOAD_G.match(s)
        if m: f.fops[k] = ("l", int(m.group(2), 0), G(int(m.group(1)))); continue
        m = LOAD_F.match(s)
        if m: f.fops[k] = ("l", int(m.group(1), 0), F(int(m.group(2)))); continue
        if f.r1ops[k] is not None: continue
        m = R1_ACC.search(s)
        if m and m.group(1) == "write": f.fops[k] = ("k", int(m.group(3), 0), int(m.group(2)) // 8)


def pair_saves(f):
    """Marks the prologue stores of preserved registers (f.save): the first store of the register, before
    anything writes it, to a frame slot that nothing else in the function reads (the lifter's _cs_N has
    already replaced the r registers' reloads). For f14-f31 the reloads are paired here, by the lifter's
    rule for the r registers: one slot, written once, read only by reloads of the same register."""
    saves, loads = [], collections.defaultdict(list)
    for k, s in enumerate(f.raw):
        if f.kind[k] != N: continue
        m = SAVE_F.match(s)
        if m:
            saves.append((k, F(int(m.group(1))), int(m.group(2), 0))); continue
        m = SAVE_G.match(s)
        if m:
            saves.append((k, G(int(m.group(2))), int(m.group(1), 0))); continue
        m = LOAD_F.match(s)
        if m: loads[F(int(m.group(2)))].append((k, int(m.group(1), 0)))
    if not saves: return
    writes, reads, addr = [], [], set()
    for k, s in enumerate(f.raw):
        for m in R1_ACC.finditer(s):
            (writes if m.group(1) == "write" else reads).append((k, int(m.group(3), 0), int(m.group(2)) // 8))
        for m in R1_ADDR.finditer(s):
            addr.add(int(m.group(1) or m.group(2), 0))
    first_def = {}
    for k in range(len(f.raw)):
        w = f.write[k] & (NVG | NVF)
        while w:
            first_def.setdefault(w & -w, k); w &= w - 1
    # the frame must be allocated already, or never: the same offset must mean the same slot
    alloc = [kk for kk in range(len(f.raw)) if f.r1ops[kk] is not None and not (isinstance(f.r1ops[kk], int) and f.r1ops[kk] > 0)]
    done = set()
    for k, r, off in saves:
        if r in done or first_def.get(r, 1 << 30) <= k: continue
        if alloc and (len(alloc) > 1 or alloc[0] > k): continue
        if any(off - 8 < a < off + 8 for a in addr): continue
        rd = [kk for kk, o, w in reads if o < off + 8 and off < o + w]
        if r & NVG:
            if rd: continue
        else:
            if any(kk != k and o < off + 8 and off < o + w for kk, o, w in writes): continue
            lk = [kk for kk, o in loads.get(r, ()) if o == off]
            if not lk or set(rd) - set(lk): continue
            f.csf |= r
            i = r.bit_length() - 33
            for kk in lk:
                f.rest[kk] = r
                f.txt[kk] = f"rf_{i} = _cf_{i};"
                f.use[kk], f.kill[kk], f.write[kk] = 0, r, r
        f.save[k] = r
        done.add(r)


def make_nodes(f):
    """Runs of plain lines folded together, for the whole-program part.
    node = (kind, arg, lines(start, end), succ nodes, cond)"""
    n = len(f.kind)
    lead = [False] * (n + 1)
    if n: lead[0] = True
    for k in range(n):
        if f.kind[k] not in (N, LAB):
            lead[k] = True
            lead[k + 1] = True
        for j in f.succ[k]:
            if j != k + 1: lead[j] = True
    starts = [k for k in range(n) if lead[k]]
    idx = {k: i for i, k in enumerate(starts)}
    nodes = []
    for i, a in enumerate(starts):
        b = starts[i + 1] if i + 1 < len(starts) else n
        nodes.append((f.kind[a] if b - a == 1 or f.kind[a] not in (N, LAB) else N, a, b,
                      tuple(idx[j] for j in f.succ[b - 1] if j in idx)))
    f.nodes = nodes
    return f


def summarize(f):
    """What the whole-program solver needs of one function."""
    out = []
    for kd, a, b, su in f.nodes:
        if kd in (N, LAB):
            # forward H: (H & ~hk) | hr ; r1: ops ; backward: use/kill, plus the saves apart
            hk = hr = 0
            r1 = []
            ops = []
            u = kl = 0
            sv = []           # (register, killed later in the run?) handled by a second use mask
            us = 0
            for k in range(a, b):
                hk |= f.write[k]; hr &= ~f.write[k]
                if f.rest[k]: hr |= f.rest[k]
                if f.r1ops[k] is not None: r1.append(f.r1ops[k]); ops.append(("a", f.r1ops[k]))
                if f.fops[k]: ops.append(f.fops[k])
                elif f.write[k] & (NVG | NVF):
                    w = f.write[k] & (NVG | NVF)
                    if ops and ops[-1][0] == "w": ops[-1] = ("w", ops[-1][1] | w)
                    else: ops.append(("w", w))
            for k in range(b - 1, a - 1, -1):
                sv_b = f.save[k]
                u = (u & ~f.kill[k]) | (f.use[k] & ~sv_b)
                us = (us & ~f.kill[k]) | (f.use[k] & sv_b)
                kl |= f.kill[k]
            out.append((N, tuple(ops), hk, hr, tuple(r1), u, us, kl, su, False))
        else:
            out.append((kd, f.arg[a], f.write[a], 0, (), f.use[a], 0, f.kill[a], su, f.cond[a]))
    falls = any(not nd[8] and nd[0] in (N, KCALL, KICALL, KSYS, KFULL) for nd in out)
    return (f.name, tuple(out), f.used, falls, tuple(f.odd), f.snap)


def parse_file(path):
    text = open(path, "rb").read().decode("latin-1").replace("\r\n", "\n")
    lines = text.split("\n")
    sums = []
    i = 0
    while i < len(lines):
        m = HDR.match(lines[i])
        if not m:
            i += 1; continue
        j = i + 1
        while lines[j] != "}":
            if HDR.match(lines[j]): raise Bad(f"{path}:{j + 1}: nested header")
            j += 1
        sums.append(summarize(make_nodes(parse_fn(m.group(1), lines[i + 1:j]))))
        i = j + 1
    return path, sums


# ---------------------------------------------------------------------------------------------
# Whole-program facts
# ---------------------------------------------------------------------------------------------
def solve(sums):
    fn = {s[0]: s for s in sums}
    callers = collections.defaultdict(set)
    for name, nodes, used, falls, odd, snap in sums:
        for nd in nodes:
            if nd[0] == KCALL: callers[nd[1][0]].add(name)
            elif nd[0] == KTAIL: callers[nd[1]].add(name)
    unknown = {c for c in callers if c not in fn}

    def run(init, step):
        val = {n: init for n in fn}
        work = collections.deque(fn)
        inq = set(fn)
        cnt = 0
        while work:
            n = work.popleft(); inq.discard(n)
            v = step(n, val)
            cnt += 1
            if v != val[n]:
                val[n] = v
                for c in callers.get(n, ()):
                    if c not in inq:
                        inq.add(c); work.append(c)
        return val, cnt

    # r1: what a function adds to it (an int, or TOP)
    def step_r1(n, val, note=False):
        nodes = fn[n][1]
        din = [None] * len(nodes)
        if not nodes: return 0
        din[0] = 0
        work = [0]
        res = None

        def join(a, b): return b if a is None else a if a == b else TOP
        while work:
            i = work.pop()
            kd, arg, hk, hr, r1, u, us, kl, su, co = nodes[i]
            d = din[i]
            if kd == N:
                for o in r1:
                    d = TOP if d == TOP or o == TOP else d + o
            # a call leaves r1 where it was (the ABI)
            if kd == KTAIL:
                if note and d != 0: tail_deep.add(arg)
                x = val.get(arg, TOP)
                if x is not None: res = join(res, TOP if d == TOP or x == TOP else d + x)
            elif kd in (KRET, KHLE, KSWITCH, KCICALLR) or not su or (kd == KFULL and arg):
                res = join(res, d)
            for j in su:
                nv = join(din[j], d)
                if nv != din[j]:
                    din[j] = nv; work.append(j)
        return res

    # A function that never returns (None) is taken as keeping r1.
    tail_deep = set()
    leaves = {n for n in fn if any(nd[0] in (KSWITCH, KCICALLR) for nd in fn[n][1])}
    r1net, c1 = run(None, step_r1)
    for n in fn: step_r1(n, r1net, True)
    tails = {n: {nd[1] for nd in fn[n][1] if nd[0] == KTAIL} for n in fn}
    # chunk: a piece of a bigger function that the lift cut off (entered with that function's frame)
    chunk = {n for n in fn if r1net[n] not in (0, None)} | (tail_deep & set(fn))
    work = list(chunk)
    while work:
        for x in tails[work.pop()]:
            if x in fn and x not in chunk: chunk.add(x); work.append(x)
    # leaves: may go on at an address the lift does not know, with the frame still there
    rtails = collections.defaultdict(set)
    for n, t in tails.items():
        for x in t: rtails[x].add(n)
    work = list(leaves)
    while work:
        for x in rtails[work.pop()]:
            if x not in leaves: leaves.add(x); work.append(x)
    print(f"pieces of cut-up functions: {len(chunk)}; functions with a computed exit: {len(leaves)}")

    keep, entry = kept_regs(fn, chunk, callers, r1net)
    kept = lambda x: keep.get(x, 0)       # preserved registers x is seen to hand back as it got them, all pieces counted
    # A called function hands the preserved registers and r1 back (the ABI), unless it changes one without
    # ever saving it (a register save/restore helper).
    saves = {n: ors({op[2] for nd in fn[n][1] if nd[0] == N and nd[1] for op in nd[1] if op[0] == "s"} | set(fn[n][5])) for n in fn}
    called = {nd[1][0] for n in fn for nd in fn[n][1] if nd[0] == KCALL}
    helper = {n: (NVG | NVF) & ~kept(n) & ~saves[n] for n in called if n in fn and n not in chunk}
    helper = {n: m for n, m in helper.items() if m}
    trust = lambda x: (NVG | NVF | R1) & ~helper.get(x, 0)

    def step_mod(n, val):
        nodes = fn[n][1]
        if not nodes: return 0
        hin = [None] * len(nodes)
        hin[0] = ALL
        work = [0]
        ex = ALL
        while work:
            i = work.pop()
            kd, arg, hk, hr, r1, u, us, kl, su, co = nodes[i]
            h = hin[i]
            if kd == N: h = (h & ~hk) | hr
            elif kd == KCALL: h &= ~(val.get(arg[0], ALL) & ~trust(arg[0]))
            elif kd in (KICALL, KSYS): h &= ~CALL_MOD
            else: h &= ~hk
            if kd == KTAIL: ex &= h & ~val.get(arg, ALL)
            elif kd in (KHLE, KSWITCH, KCICALLR): ex &= h & ~CALL_MOD
            elif kd == KRET or not su: ex &= h
            elif kd == KFULL and arg: ex &= h
            for j in su:
                nv = h if hin[j] is None else hin[j] & h
                if nv != hin[j]:
                    hin[j] = nv; work.append(j)
        m = ALL & ~ex & ~R1
        if r1net[n] not in (0, None): m |= R1
        return m
    mod, c2 = run(0, step_mod)
    cmod = {n: mod[n] & ~trust(n) for n in fn}      # what a caller sees changed

    def step_def(n, val):
        """The volatile registers written on every way through."""
        nodes = fn[n][1]
        if not nodes: return 0
        din = [None] * len(nodes); din[0] = 0
        work = [0]; ex = VOL
        while work:
            i = work.pop()
            kd, arg, hk, hr, r1, u, us, kl, su, co = nodes[i]
            d = din[i] | kl
            if kd == KCALL: d |= val.get(arg[0], 0)
            if kd == KTAIL: ex &= d | val.get(arg, 0)
            elif kd in (KRET, KHLE, KSWITCH, KCICALLR) or not su or kd == KFULL and arg: ex &= d
            for j in su:
                nv = d if din[j] is None else din[j] & d
                if nv != din[j]: din[j] = nv; work.append(j)
        return ex & VOL
    must, c5 = run(VOL, step_def)

    def back(n, readv, exitv):
        """Needed on entry and after every node (see SH); exitv = needed at the returns."""
        nodes = fn[n][1]
        nm = ~mod[n] | (kept(n) & entry[n])
        cnt = len(nodes)
        lin = [0] * cnt
        pred = back.pred.get(n)
        if pred is None:
            pred = [[] for _ in range(cnt)]
            for i, nd in enumerate(nodes):
                for j in nd[8]: pred[j].append(i)
            back.pred[n] = pred
        used = fn[n][2]
        work = list(range(cnt)); inq = [True] * cnt
        louts = [0] * cnt
        while work:
            i = work.pop(); inq[i] = False
            kd, arg, hk, hr, r1, u, us, kl, su, co = nodes[i]
            lo = 0
            for j in su: lo |= lin[j]
            louts[i] = lo
            if not su or kd == KFULL and arg or kd in (KRET, KTAIL, KHLE, KSWITCH, KCICALLR):
                lo |= exitv
            kl = both(kl)
            if kd == N:
                li = u | (us & ~nm) | (lo & ~kl)
            elif kd == KCALL:
                li = past_call(lo) & ~both(must.get(arg[0], 0)) | (ALL if arg[1] in FULL_SITES else readv.get(arg[0], ALL))
            elif kd == KICALL: li = past_call(lo) & ~both(CALL_MOD & ~XR) | UNK_IN
            elif kd == KSYS: li = past_call(lo) | SYS_IN
            elif kd == KFULL: li = ALL
            elif kd == KTAIL: li = u | ((lo & ~both(must.get(arg, 0)) | readv.get(arg, ALL)) & ~kl)
            elif kd in (KHLE, KSWITCH, KCICALLR): li = u | ((lo | (ALL if n in chunk and kd != KHLE else UNK_IN)) & ~kl)
            else: li = u | (lo & ~kl)
            if li != lin[i]:
                lin[i] = li
                for p in pred[i]:
                    if not inq[p]: inq[p] = True; work.append(p)
        return lin, louts
    back.pred = {}

    read, c3 = run(0, lambda n, val: (back(n, val, 0)[0] or [0])[0])

    # OUT: top down. Every function may be called from host code or through a pointer.
    out = {n: RET_IN for n in fn}
    work = collections.deque(fn); inq = set(fn); c4 = 0
    gout = 0
    while work:
        n = work.popleft(); inq.discard(n); c4 += 1
        _, louts = back(n, read, out[n])
        for i, nd in enumerate(fn[n][1]):
            if nd[0] == KCALL: x = nd[1][0]; d = past_call(louts[i])
            elif nd[0] == KTAIL: x = nd[1]; d = out[n]
            elif nd[0] in (KSWITCH, KCICALLR): gout |= out[n] & ALL & ~RET_ABI; continue
            else: continue
            if x not in out: continue
            d &= both(cmod[x] if nd[0] == KCALL else mod[x])
            if d & ~out[x]:
                out[x] |= d
                if x not in inq: inq.add(x); work.append(x)
    print(f"solved: {len(fn)} functions, {len(unknown)} called but not lifted here; visits r1 {c1}, mod {c2}, read {c3}, out {c4}")
    names = lambda m: " ".join(load_of(i)[0] for i in bits(m)) or "-"
    print("needed after a jump-table exit beyond the ABI:", names(gout))
    nv = [n for n in fn if cmod[n] & (NVG | NVF)]
    print("called functions that change a preserved register without saving it:", len(nv), " ".join(nv)[:300])
    print("called functions not proven to hand every preserved register back (taken from the ABI):", sum(1 for n in called if n in fn and (NVG | NVF) & ~kept(n)))
    print("functions that move r1:", sum(1 for n in fn if mod[n] & R1))
    if unknown: print("not lifted here:", " ".join(sorted(unknown)[:12]))
    odd = collections.Counter(o for s in sums for o in s[4])
    print(f"other lines that hand out ctx (everything written back and reloaded): {sum(odd.values())}")
    for o, c in odd.most_common(12): print(f"  {c} {o}")
    return {n: (read[n], mod[n], out[n], n in chunk, n in leaves, cmod[n], kept(n) & entry[n], must[n]) for n in fn}, r1net


def kept_regs(fn, chunk, callers, r1net):
    """For every function: which of r14-r31 / f14-f31 hold, when control gets back to the caller, what they held
    at the call -- followed through the frame slots and through the tail jumps between the pieces of a
    cut-up function. Returns (kept, entry): entry = the registers that still hold the caller's value when
    control enters the function (everything, except for a piece)."""
    NV = NVG | NVF
    root = (NV, frozenset(), 0)
    called = {nd[1][0] for n in fn for nd in fn[n][1] if nd[0] == KCALL}
    st = {n: root if n not in chunk or n in called else None for n in fn}
    ex = {n: NV for n in fn}
    exdep = collections.defaultdict(set)      # function -> functions whose result depends on its ex
    for n in fn:
        for nd in fn[n][1]:
            if nd[0] == KTAIL: exdep[nd[1]].add(n)

    def meet(a, b):
        if a is None: return b
        return (a[0] & b[0], a[1] & b[1], a[2]) if a[2] == b[2] else (a[0] & b[0], frozenset(), TOP)

    work = collections.deque(n for n in fn if st[n] is not None); inq = set(work)
    visits = 0
    while True:
        while work:
            n = work.popleft(); inq.discard(n); visits += 1
            nodes, snap = fn[n][1], fn[n][5]
            if not nodes: continue
            s0 = st[n]
            snp = {r: bool(s0[0] & r) if off is None else (s0[2] != TOP and (s0[2] + off, r) in s0[1]) for r, off in snap.items()}
            sin = [None] * len(nodes)
            sin[0] = s0
            wl = [0]
            res = NV
            tl = {}
            while wl:
                i = wl.pop()
                kd, arg, hk, hr, r1, u, us, kl, su, co = nodes[i]
                h, sl, d = sin[i]
                if kd == N:
                    if arg:
                        sl = set(sl)
                        for op in arg:
                            o = op[0]
                            if o == "w": h &= ~op[1]
                            elif o == "a": d = TOP if d == TOP or op[1] == TOP else d + op[1]
                            elif o == "c": h = h | op[1] if snp.get(op[1]) else h & ~op[1]
                            elif o == "l": h = h | op[2] if d != TOP and (d + op[1], op[2]) in sl else h & ~op[2]
                            elif d == TOP: sl = set()
                            else:
                                a, z = d + op[1], (8 if o == "s" else op[2])
                                if sl: sl = {x for x in sl if x[0] + 8 <= a or a + z <= x[0]}
                                if o == "s" and h & op[2]: sl.add((a, op[2]))
                        sl = frozenset(sl)
                elif kd == KCALL:
                    pass        # the ABI
                elif kd != KTAIL: h &= ~hk
                if kd == KTAIL:
                    if arg in chunk:
                        tl[arg] = meet(tl.get(arg), (h, sl, d)); res &= ex.get(arg, 0)
                    else: res &= h & ex.get(arg, 0)
                elif kd in (KSWITCH, KCICALLR):
                    for x in sl: h |= x[1]
                    res &= h
                elif kd in (KRET, KHLE) or not su or kd == KFULL and arg: res &= h
                for j in su:
                    nv = meet(sin[j], (h, sl, d))
                    if nv != sin[j]:
                        sin[j] = nv; wl.append(j)
            for t, v in tl.items():
                if t not in fn: continue
                nv = meet(st[t], v)
                if nv != st[t]:
                    st[t] = nv
                    if t not in inq: inq.add(t); work.append(t)
            if res & ex[n] != ex[n]:
                ex[n] &= res
                for c in exdep.get(n, ()):
                    if st[c] is not None and c not in inq: inq.add(c); work.append(c)
        left = [n for n in fn if st[n] is None]
        if not left: break
        for n in left: st[n] = root; inq.add(n); work.append(n)      # pieces nothing jumps to
    print(f"preserved registers followed through frames and pieces: {visits} visits")
    return ex, {n: st[n][0] for n in fn}


# ---------------------------------------------------------------------------------------------
# Emission
# ---------------------------------------------------------------------------------------------
STAT = collections.Counter()


def emit_fn(f, facts, r1net, pois):
    unk = (ALL, ALL, ALL, False, True, ALL, 0, 0)
    READ, MOD, OUT, is_chunk, leaves, _, kept, _ = facts[f.name]
    n = len(f.kind)
    nm = ALL & ~MOD
    used = f.used
    # r1 back at its entry value after a pop: a restore, as _cs_ is for the others
    rest = list(f.rest)
    d_in = [None] * n
    if n and any(o is not None for o in f.r1ops):
        d_in[0] = 0; work = [0]
        while work:
            k = work.pop()
            d = d_in[k]
            o = f.r1ops[k]
            if o is not None: d = TOP if d == TOP or o == TOP else d + o
            for j in f.succ[k]:
                nv = d if d_in[j] is None else d if d_in[j] == d else TOP
                if nv != d_in[j]: d_in[j] = nv; work.append(j)
        for k in range(n):
            if isinstance(f.r1ops[k], int) and d_in[k] not in (None, TOP) and d_in[k] + f.r1ops[k] == 0:
                rest[k] |= R1

    # Saves of registers this function puts back everywhere: no read, no store.
    drop = [bool(f.save[k] and not leaves and not (f.save[k] & MOD) and f.save[k] & (f.csg | f.csf)
                 and not f.raw[k].startswith("uint64_t _cs_")) for k in range(n)]
    use = [f.use[k] & ~f.save[k] if f.save[k] & (~MOD | kept) else f.use[k] for k in range(n)]

    # Which registers still hold their entry value (needed to trust a save is a save)
    hold = [None] * n
    if n:
        hold[0] = ALL; work = [0]
        while work:
            k = work.pop(); h = hold[k]; kd = f.kind[k]
            if kd == KCALL: h &= ~facts.get(f.arg[k][0], unk)[5]
            elif kd in (KICALL, KSYS): h &= ~CALL_MOD
            else: h = (h & ~f.write[k]) | rest[k]
            for j in f.succ[k]:
                nv = h if hold[j] is None else hold[j] & h
                if nv != hold[j]: hold[j] = nv; work.append(j)
    for k in range(n):
        if drop[k] and hold[k] is not None and not hold[k] & f.save[k]:
            raise Bad(f"{f.name}: a save after the register changed: {f.raw[k]}")

    # liveness, per line
    pred = [[] for _ in range(n)]
    for k in range(n):
        for j in f.succ[k]: pred[j].append(k)
    lin = [0] * n; lout = [0] * n
    work = list(range(n)); inq = [True] * n
    while work:
        k = work.pop(); inq[k] = False
        lo = 0
        for j in f.succ[k]: lo |= lin[j]
        kd = f.kind[k]
        lout[k] = un(past_call(lo) if kd in (KCALL, KICALL, KSYS) else lo)
        if kd in (KRET, KTAIL, KHLE, KSWITCH, KCICALLR) or k == n - 1 or kd == KFULL and f.arg[k]: lo |= OUT
        kl = both(f.kill[k])
        if kd == KCALL:
            x = facts.get(f.arg[k][0], unk)
            li = past_call(lo) & ~both(x[7]) | (ALL if f.arg[k][1] in FULL_SITES else x[0])
        elif kd == KICALL: li = past_call(lo) & ~both(CALL_MOD & ~XR) | UNK_IN
        elif kd == KSYS: li = past_call(lo) | SYS_IN
        elif kd == KFULL: li = ALL
        elif kd == KTAIL:
            x = facts.get(f.arg[k], unk)
            li = use[k] | ((lo & ~both(x[7]) | x[0]) & ~kl)
        elif kd in (KHLE, KSWITCH, KCICALLR): li = use[k] | ((lo | (ALL if is_chunk and kd != KHLE else UNK_IN)) & ~kl)
        else: li = use[k] | (lo & ~kl)
        if li != lin[k]:
            lin[k] = li
            for p in pred[k]:
                if not inq[p]: inq[p] = True; work.append(p)

    # what each hand-over needs from ctx
    need = [0] * n
    for k in range(n):
        kd = f.kind[k]
        if kd == KCALL:
            x = facts.get(f.arg[k][0], unk); r, m = x[0], x[5]
            need[k] = ALL if f.arg[k][1] in FULL_SITES else un(r) | (m & lout[k] & ~x[7])
        elif kd == KICALL: need[k] = CALL_IN | XR
        elif kd in (KSYS, KFULL, KHLE, KSWITCH, KCICALLR): need[k] = ALL
        elif kd == KTAIL:
            x = facts.get(f.arg[k], unk); need[k] = un(x[0]) | (un(OUT) | nm) & ~x[7]
        elif kd == KRET: need[k] = un(OUT) | nm

    def after(k, d, clean):
        """Dirty set after line k; clean = registers whose restore leaves ctx already right."""
        kd = f.kind[k]
        if kd == KCALL: return d & ~need[k] & ~facts.get(f.arg[k][0], unk)[5]
        if kd == KICALL: return d & ~need[k] & ~CALL_MOD
        if kd in (KSYS, KFULL): return 0
        r = rest[k] & clean
        return (d | f.write[k]) & ~r

    def dirty(clean):
        din = [0] * n; seen = [False] * n
        if n: seen[0] = True
        work = [0] if n else []
        while work:
            k = work.pop(); d = after(k, din[k], clean[k])
            for j in f.succ[k]:
                nv = din[j] | d
                if nv != din[j] or not seen[j]:
                    din[j] = nv; seen[j] = True; work.append(j)
        return din, seen
    din, seen = dirty([0] * n)
    if not pois and any(rest):
        # ctx[r] never touched since entry: restoring r needs no write-back
        ce = [None] * n
        if n:
            ce[0] = ALL; work = [0]
            while work:
                k = work.pop(); c = ce[k]; kd = f.kind[k]
                w = (din[k] | (f.write[k] if kd in (KTAIL, KRET, KCICALLR) else 0)) & need[k]
                c &= ~(w & ~(hold[k] or 0))
                if kd == KCALL: c &= ~facts.get(f.arg[k][0], unk)[5]
                elif kd in (KICALL, KSYS): c &= ~CALL_MOD
                elif kd == KFULL: c = 0
                for j in f.succ[k]:
                    nv = c if ce[j] is None else ce[j] & c
                    if nv != ce[j]: ce[j] = nv; work.append(j)
        din, seen = dirty([c or 0 for c in ce])

    res = []
    for k in range(n):
        kd = f.kind[k]; s = f.raw[k]; d = din[k]
        if kd == LAB:
            res.append(s); continue
        if kd == N:
            res.append("        /* %s: kept by the caller */;" % s.split(";")[0].replace("*/", "") if drop[k] and False
                       else "        ;" if drop[k] else "        " + f.txt[k])
            STAT["save stores dropped"] += drop[k]
            continue
        if kd == KGOTO:
            res.append("        " + (f"if ({f.txt[k]}) " if f.cond[k] else "") + f"goto {f.tgt[k][0]};")
            continue
        if kd == KCALL:
            x, lr, lrs = f.arg[k]
            m = facts.get(x, unk)[5]
            w = d & need[k]; r = used & m & lout[k]
            STAT["calls"] += 1; STAT["call stores"] += bin(w).count('1'); STAT["call loads"] += bin(r).count('1')
            p = poison(d & ~need[k]) if pois else ""
            q = poison_locals(used & m & ~r) if pois else ""
            dr = "" if x in facts else " DRAIN_TRAMPOLINE(ctx);"
            res.append(f"        {wb(w)}{p}ctx->lr = {lrs}; {x}(ctx);{dr} {q}{rl(r)}".rstrip())
            continue
        if kd == KICALL:
            w = d & need[k]; r = used & CALL_MOD & lout[k]
            STAT["indirect calls"] += 1; STAT["indirect stores"] += bin(w).count('1'); STAT["indirect loads"] += bin(r).count('1')
            t = strip_comment(s)
            if t.startswith("if ("): t = t[:-2].rstrip() + " }"
            p = poison(d & ~need[k]) if pois else ""
            q = poison_locals(used & CALL_MOD & ~r) if pois else ""
            res.append(f"        {wb(w)}{p}{t} {q}{rl(r)}".rstrip())
            continue
        if kd == KSYS:
            res.append(f"        {wb(d)}lv2_syscall(ctx); {rl(used & CALL_MOD & lout[k])}".rstrip())
            continue
        if kd == KFULL:
            pre = "" if f.cont[k] else wb(d)
            post = "" if (k + 1 < n and f.cont[k + 1]) else rl(used)
            t = re.sub(r'\bgoto\s+(loc_[0-9A-F]+)\s*;', lambda mm: "{ " + rl(used) + "goto " + mm.group(1) + "; }", s)
            res.append(f"        {pre}{t} {post}".rstrip())
            continue
        if kd == KHLE:
            res.append(f"        {wb(d)}{f.txt[k]}")
            continue
        if kd == KSWITCH:
            res.append("        switch ((uint32_t)rctr_) { %s default: { %sps3_indirect_call(ctx); return; } } return;"
                       % (f.arg[k], wb(d)))
            continue
        # the rest leave the function, maybe on a condition that writes CTR
        d |= f.write[k]
        w = d & need[k]
        p = poison(d & ~need[k]) if pois else ""
        c = f"if ({f.txt[k]}) " if f.cond[k] else ""
        STAT["exits"] += 1; STAT["exit stores"] += bin(w).count('1')
        if kd == KRET: res.append(f"        {c}{{ {wb(w)}{p}return; }}")
        elif kd == KTAIL:
            if f.arg[k] in facts: res.append(f"        {c}{{ {wb(w)}{p}PPU_TAIL({f.arg[k]}); }}")
            else: res.append(f"        {c}{{ {wb(w)}{p}g_trampoline_fn = (void(*)(void*)){f.arg[k]}; return; }}")
        else: res.append(f"        {c}{{ {wb(d)}ps3_indirect_call(ctx); return; }}")
    tail = ""
    if n and f.succ[n - 1] == () and f.kind[n - 1] not in (KRET, KTAIL, KGOTO, KHLE, KSWITCH, KCICALLR) or n and f.cond[n - 1] and f.kind[n - 1] != KFULL:
        k = n - 1
        last = after(k, din[k], 0) if f.kind[k] != KFULL else 0
        tail = wb(last & (un(OUT) | nm))
    def first(i):
        a, b, t = load_of(i)
        if pois and (VOL & ~un(READ)) >> i & 1: b = "-1.2345e+200" if t == "double" else "0xBAD1BAD1u" if i < 32 else "0u"
        return f" {t} {a} = {b};"
    prol = "".join(first(i) for i in bits(used))
    prol += "".join(f" double _cf_{i - 32} = rf_{i - 32};" for i in bits(f.csf))
    return prol, res, tail


DEFINE = ("/* scripts/dev/ppu_regs.py: a tail call is a real one, so no call has to drain a trampoline */\n"
          "#define PPU_TAIL(f) [[clang::musttail]] return f(ctx)\n#include <immintrin.h>\n"
          "#if defined(PPU_FASTMEM)\n#define PPU_STK_READ8 ppu_stk_read8\n#define PPU_STK_READ16 ppu_stk_read16\n"
          "#define PPU_STK_READ32 ppu_stk_read32\n#define PPU_STK_READ64 ppu_stk_read64\n#else\n"
          "#define PPU_STK_READ8 vm_read8\n#define PPU_STK_READ16 vm_read16\n#define PPU_STK_READ32 vm_read32\n"
          "#define PPU_STK_READ64 vm_read64\n#endif")


# The lifter's arithmetic helpers, same results for less (2026-12-21). A NaN operand gives a NaN result, so one test
# of the result stands for the three tests of the operands and the result; the operand order only matters then, out
# of line. Single-precision forms hand back a float: the compiler then keeps a chain of them in single precision
# (no conversion to double and back at every step; a double-rounded +-*/ of two singles IS the single result). A NaN
# loses its low 29 bits that way, as on the PPU (Book I 4.6.5.2: a single-precision NaN result has them zero).
HELPERS = r'''
#define PPU_COLD __attribute__((noinline, cold, unused))
#define PPU_LIKELY(x) __builtin_expect(!!(x), 1)
static PPU_COLD double ppu_nan2(double a, double b)
{ return a != a ? ppu_fp_quiet(a) : b != b ? ppu_fp_quiet(b) : ppu_fp_default_qnan(); }
static PPU_COLD double ppu_nan3(double a, double c, double b)
{ return a != a ? ppu_fp_quiet(a) : b != b ? ppu_fp_quiet(b) : c != c ? ppu_fp_quiet(c) : ppu_fp_default_qnan(); }
static PPU_COLD float ppu_nan2s(double a, double b) { return (float)ppu_nan2(a, b); }
static PPU_COLD float ppu_nan3s(double a, double c, double b) { return (float)ppu_nan3(a, c, b); }
#define PPU_FP2(n, op) \
static inline double ppu_##n##_d(double a, double b) { const double r = a op b; if (PPU_LIKELY(r == r)) return r; return ppu_nan2(a, b); } \
static inline double ppu_##n##_s(double a, double b) { float r = (float)(a op b); if (!PPU_LIKELY(r == r)) r = ppu_nan2s(a, b); return r; }
PPU_FP2(fadd, +) PPU_FP2(fsub, -) PPU_FP2(fmul, *) PPU_FP2(fdiv, /)
static inline double ppu_fmadd_core_d(double a, double c, double b, int neg_b, int neg_res)
{ const double r = fma(a, c, neg_b ? -b : b); if (PPU_LIKELY(r == r)) return neg_res ? -r : r; return ppu_nan3(a, c, b); }
static inline double ppu_fmadd_core_s(double a, double c, double b, int neg_b, int neg_res)
{ float r = (float)fma(a, c, neg_b ? -b : b); if (PPU_LIKELY(r == r)) { r = neg_res ? -r : r; } else r = ppu_nan3s(a, c, b); return r; }
static inline double ppu_frsp_s(double b) { float r = (float)b; if (!PPU_LIKELY(r == r)) r = (float)ppu_fp_quiet(b); return r; }
/* x86 converts out of range (and NaN) to the most negative number; PPC only overflow upwards differs */
static inline uint32_t ppu_f2i32_c(double v, int rn)
{
    const int32_t r = rn ? __builtin_ia32_cvtsd2si((__v2df){v, 0}) : __builtin_ia32_cvttsd2si((__v2df){v, 0});
    if (PPU_LIKELY(r != INT32_MIN)) return (uint32_t)r;
    return v > 0 ? 0x7FFFFFFFu : 0x80000000u;
}
static inline uint64_t ppu_f2i64_c(double v, int rn)
{
    const int64_t r = rn ? __builtin_ia32_cvtsd2si64((__v2df){v, 0}) : __builtin_ia32_cvttsd2si64((__v2df){v, 0});
    if (PPU_LIKELY(r != INT64_MIN)) return (uint64_t)r;
    return v > 0 ? 0x7FFFFFFFFFFFFFFFULL : 0x8000000000000000ULL;
}
#define ppu_fadd ppu_fadd_d
#define ppu_fsub ppu_fsub_d
#define ppu_fmul ppu_fmul_d
#define ppu_fdiv ppu_fdiv_d
#define ppu_fmadd_core ppu_fmadd_core_d
#define ppu_frsp ppu_frsp_s
#define ppu_f2i32 ppu_f2i32_c
#define ppu_f2i64 ppu_f2i64_c
/* byte shuffles for vperm, lvlx and lvrx (registers hold the guest's bytes in order; d may be a source) */
static inline void ppu_vperm(uint8_t* d, const uint8_t* a, const uint8_t* b, const uint8_t* c)
{
    const __m128i s = _mm_and_si128(_mm_loadu_si128((const __m128i*)c), _mm_set1_epi8(31));
    const __m128i x = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)a), _mm_adds_epu8(s, _mm_set1_epi8(0x70)));
    const __m128i y = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)b), _mm_sub_epi8(s, _mm_set1_epi8(16)));
    _mm_storeu_si128((__m128i*)d, _mm_or_si128(x, y));
}
#define PPU_IOTA _mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15)
static inline void ppu_lvlx(uint8_t* d, const uint8_t* m, uint32_t sh)
{
    const __m128i k = _mm_add_epi8(PPU_IOTA, _mm_set1_epi8((char)(0x70 + sh)));
    _mm_storeu_si128((__m128i*)d, _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)m), k));
}
static inline void ppu_lvrx(uint8_t* d, const uint8_t* m, uint32_t sh)
{
    const __m128i k = _mm_add_epi8(PPU_IOTA, _mm_set1_epi8((char)(sh - 16)));
    _mm_storeu_si128((__m128i*)d, _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)m), k));
}
'''


def emit_file(path, outdir, facts, r1net, pois):
    STAT.clear()
    raw = open(path, "rb").read()
    crlf = b"\r\n" in raw
    lines = raw.decode("latin-1").replace("\r\n", "\n").split("\n")
    out = []
    i = 0
    put_def = put_help = False
    while i < len(lines):
        m = HDR.match(lines[i])
        if not m:
            out.append(lines[i])
            if not put_def and lines[i].startswith("} while(0)") and "DRAIN_TRAMPOLINE" in "\n".join(lines[max(0, i - 7):i]):
                out[-1] += "\n" + DEFINE
                put_def = True
            i += 1
            continue
        if not put_def: raise Bad(f"{path}: no DRAIN_TRAMPOLINE before the first function")
        if not put_help:        # after the lifter's own helpers, before the first function
            out[-1] += HELPERS
            put_help = True
        j = i + 1
        while lines[j] != "}": j += 1
        prol, res, tail = emit_fn(parse_fn(m.group(1), lines[i + 1:j]), facts, r1net, pois)
        if len(res) != j - i - 1: raise Bad("line count")
        out.append(lines[i] + prol)
        out.extend(res)
        out.append("    " + tail + "}" if tail else "}")
        i = j + 1
    data = "\n".join(out)
    if crlf: data = data.replace("\n", "\r\n")
    with open(os.path.join(outdir, os.path.basename(path)), "wb") as fh: fh.write(data.encode("latin-1"))
    return os.path.basename(path), dict(STAT)


_ctx = {}


def _init(factfile):
    _ctx["facts"], _ctx["r1"] = pickle.load(open(factfile, "rb"))


def _emit(a):
    return emit_file(a[0], a[1], _ctx["facts"], _ctx["r1"], a[2])


def main():
    a = [x for x in sys.argv[1:] if not x.startswith("--")]
    jobs = int(sys.argv[sys.argv.index("--jobs") + 1]) if "--jobs" in sys.argv else 8
    if "--jobs" in sys.argv: a.remove(str(jobs))
    src, dst = a
    pois = "--poison" in sys.argv
    files = sorted(glob.glob(os.path.join(src, "ppu_recomp_*.cpp")))
    os.makedirs(dst, exist_ok=True)
    t = time.time()
    with cf.ProcessPoolExecutor(jobs) as ex:
        sums = [s for _, ss in ex.map(parse_file, files) for s in ss]
    dup = [n for n, c in collections.Counter(s[0] for s in sums).items() if c > 1]
    if dup: raise SystemExit("defined twice: " + " ".join(dup[:10]))
    print(f"read {len(files)} files, {len(sums)} functions, {time.time() - t:.0f} s")
    facts, r1net = solve(sums)
    del sums
    fp = os.path.join(dst, "facts.pickle")
    pickle.dump((facts, r1net), open(fp, "wb"))
    print(f"facts at {time.time() - t:.0f} s")
    tot = collections.Counter()
    with cf.ProcessPoolExecutor(jobs, initializer=_init, initargs=(fp,)) as ex:
        for name, st in ex.map(_emit, [(f, dst, pois) for f in files]): tot.update(st)
    os.remove(fp)
    print(f"written {len(files)} files, {time.time() - t:.0f} s")
    for k in sorted(tot): print(f"  {k}: {tot[k]}")
    if tot["calls"]:
        print(f"  a call: {tot['call stores'] / tot['calls']:.2f} stores, {tot['call loads'] / tot['calls']:.2f} loads;"
              f" an exit: {tot['exit stores'] / max(1, tot['exits']):.2f} stores")


if __name__ == "__main__":
    main()
