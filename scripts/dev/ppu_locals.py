"""Registers-in-locals post-pass over one lifted PPU file (prototype).

Each lifted function keeps r0-r31 (rg_N), f0-f31 (rf_N), CR (rcr_), XER
(rxer_) and CTR (rctr_) in C locals instead of ctx. The locals are the truth; ctx is brought up
to date (write-back of the registers that may have changed since the last sync)
before every line that hands ctx to other code (calls, trampolines, indirect
calls, syscalls, HLE) and before every return, and the locals are reloaded
after every such line. lr, vr, reservations stay in ctx.

Soundness rests on the lifted code's shape, which the script checks and
refuses to transform otherwise: one statement per line with balanced braces
and parentheses, literal register indexes, every goto on a line that
hands out ctx parsed (it gets a reload first), goto targets in the function.

usage: py -I ppu_locals.py <in.cpp> <out.cpp> [--check]
"""
import re
import sys

HDR = re.compile(r'^void (func_[0-9A-F]+)\(ppu_context\* ctx\) \{$')
ESC = re.compile(r'\bctx\b(?!\s*->)')
NONLIT = re.compile(r'ctx->(gpr|fpr)(?!\[\d+\])')
GPR = re.compile(r'ctx->gpr\[(\d+)\]')
FPR = re.compile(r'ctx->fpr\[(\d+)\]')
CR = re.compile(r'ctx->cr\b')
XER = re.compile(r'ctx->xer\b')
CTR = re.compile(r'ctx->ctr\b')
LOCAL = re.compile(r'\b(rg_(\d+)|rf_(\d+)|rcr_|rxer_|rctr_)')
WRITE = re.compile(r'(?:&\s*\b(rg_\d+|rf_\d+|rcr_|rxer_|rctr_)\b)|'
                   r'(?:\b(rg_\d+|rf_\d+|rcr_|rxer_|rctr_)\b\s*(?:=(?!=)|\+=|-=|\*=|/=|%=|\|=|&=|\^=|<<=|>>=|\+\+|--))|'
                   r'(?:(?:\+\+|--)\s*\b(rg_\d+|rf_\d+|rcr_|rxer_|rctr_)\b)')
GOTO = re.compile(r'\bgoto\s+(loc_[0-9A-F]+)\s*;')
LABEL = re.compile(r'^(loc_[0-9A-F]+):\s*$')
RET = re.compile(r'\breturn\s*;')
# The emitter's rewrites skip a return/goto already written as `{ return; }` /
# `{ goto L; }` (the form it leaves when there is nothing to sync; the lifter
# never writes either), so a second pass over a converted file changes
# nothing: converted headers no longer match HDR, and a function with no
# register use comes out the same.
def wrapped(mm):
    s = mm.string
    return s[max(0, mm.start() - 2):mm.start()] == "{ " and s[mm.end():mm.end() + 2] == " }"
CLASH = re.compile(r'\b(rg_\d+|rf_\d+|rcr_|rxer_|rctr_)\b')


def reg_index(name):
    if name.startswith("rg_"):
        return int(name[3:])
    if name.startswith("rf_"):
        return 32 + int(name[3:])
    return {"rcr_": 64, "rxer_": 65, "rctr_": 66}[name]


def name_of(i):
    if i < 32:
        return f"rg_{i}"
    if i < 64:
        return f"rf_{i - 32}"
    return {64: "rcr_", 65: "rxer_", 66: "rctr_"}[i]


def field_of(i):
    if i < 32:
        return f"ctx->gpr[{i}]"
    if i < 64:
        return f"ctx->fpr[{i - 32}]"
    return {64: "ctx->cr", 65: "ctx->xer", 66: "ctx->ctr"}[i]


def ctype(i):
    if i < 32:
        return "uint64_t"
    if i < 64:
        return "double"
    return "uint64_t" if i == 66 else "uint32_t"


def bits(mask):
    i = 0
    while mask:
        if mask & 1:
            yield i
        mask >>= 1
        i += 1


def wb(mask):
    return "".join(f"{field_of(i)} = {name_of(i)}; " for i in bits(mask))


def rl(mask):
    return "".join(f"{name_of(i)} = {field_of(i)}; " for i in bits(mask))


def strip_cs(line):
    s = re.sub(r'/\*.*?\*/', '', line)
    s = re.sub(r'//.*$', '', s)
    s = re.sub(r'"(?:\\.|[^"\\])*"', '""', s)
    s = re.sub(r"'(?:\\.|[^'\\])*'", "''", s)
    return s


def transform_fn(name, body):
    """body: list of lines between the header and the closing brace."""
    n = len(body)
    esc = [False] * n
    out_txt = [None] * n
    writes = [0] * n
    used = 0
    labels = {}
    # cont[k]: line k is an `else` continuing line k-1's `if` (the lua-jmp
    # patch's setjmp site). The pair is one unit: written back before the `if`,
    # reloaded after the `else`, both on ctx memory -- a guest longjmp lands in
    # the `else` with the registers it restored in ctx.
    cont = [False] * n
    for k in range(1, n):
        if strip_cs(body[k]).lstrip().startswith("else"):
            cont[k] = True
    for k, line in enumerate(body):
        s = strip_cs(line)
        if CLASH.search(line):
            raise SystemExit(f"{name}: name clash: {line[:120]}")
        if s.count("{") != s.count("}") or s.count("(") != s.count(")"):
            raise SystemExit(f"{name}: unbalanced line: {line[:120]}")
        # The reload is appended at the end of a line: a // comment would eat it.
        if "//" in re.sub(r'"(?:\\.|[^"\\])*"', '""', re.sub(r'/\*.*?\*/', '', line)):
            raise SystemExit(f"{name}: // comment on a body line: {line[:120]}")
        m = LABEL.match(line)
        if m:
            labels[m.group(1)] = k
        # Hand patches (patch_lift_nexus.py marks every line NEXUS-PATCH) are
        # treated as lines that hand ctx out: their hooks are not lifted code,
        # and one (racacit_longjmp) leaves the function without returning, so
        # ctx must be current before them.
        forced = "NEXUS-PATCH" in line or cont[k] or (k + 1 < n and cont[k + 1])
        if forced or ESC.search(s) or NONLIT.search(s):
            # A ctx line runs after the write-back, so ctx is current all
            # through it: a `return` on it needs nothing, and each `goto` on it
            # (the jump-table switch on ctr) gets the reload in front of it.
            if len(GOTO.findall(s)) != len(re.findall(r'\bgoto\b', s)):
                raise SystemExit(f"{name}: unparsed goto on a ctx line: {line[:120]}")
            esc[k] = True
            out_txt[k] = line
            continue
        t = GPR.sub(lambda mm: f"rg_{mm.group(1)}", line)
        t = FPR.sub(lambda mm: f"rf_{mm.group(1)}", t)
        t = CR.sub("rcr_", t)
        t = XER.sub("rxer_", t)
        t = CTR.sub("rctr_", t)
        out_txt[k] = t
        ts = strip_cs(t)
        for mm in LOCAL.finditer(ts):
            used |= 1 << reg_index(mm.group(1))
        w = 0
        for mm in WRITE.finditer(ts):
            nm = mm.group(1) or mm.group(2) or mm.group(3)
            w |= 1 << reg_index(nm)
        writes[k] = w

    # Successors: fall through unless the line starts with goto/return; plus
    # every goto target. Extra fall-through edges only make dirty sets larger.
    succ = [[] for _ in range(n)]
    for k, line in enumerate(body):
        s = strip_cs(line).strip()
        if not (s.startswith("goto ") or s.startswith("return")):
            if k + 1 < n:
                succ[k].append(k + 1)
        for g in GOTO.findall(strip_cs(line)):
            if g not in labels:
                raise SystemExit(f"{name}: goto to unknown label {g}")
            succ[k].append(labels[g])

    # Forward may-dirty dataflow.
    din = [0] * n
    seen = [False] * n
    work = [0] if n else []
    seen_in = [False] * n
    if n:
        seen_in[0] = True
    while work:
        k = work.pop()
        o = 0 if esc[k] else (din[k] | writes[k])
        for j in succ[k]:
            nv = din[j] | o
            if nv != din[j] or not seen_in[j]:
                din[j] = nv
                seen_in[j] = True
                work.append(j)
    dout_last = 0
    if n:
        dout_last = 0 if esc[n - 1] else (din[n - 1] | writes[n - 1])

    res = []
    for k in range(n):
        if esc[k]:
            txt = GOTO.sub(lambda mm: mm.group(0) if wrapped(mm) else
                           "{ " + rl(used) + "goto " + mm.group(1) + "; }", out_txt[k].strip())
            pre = "" if cont[k] else wb(din[k])
            post = "" if (k + 1 < n and cont[k + 1]) else rl(used)
            res.append(f"{pre}{txt} {post}".rstrip())
            res[-1] = "        " + res[-1]
        else:
            t = out_txt[k]
            if RET.search(t):
                m = din[k] | writes[k]
                t = RET.sub(lambda mm: mm.group(0) if wrapped(mm) else "{ " + wb(m) + "return; }", t)
            res.append(t)
    prologue = "".join(f" {ctype(i)} {name_of(i)} = {field_of(i)};" for i in bits(used))
    tail = wb(dout_last)
    return prologue, res, tail


def main():
    src_path, dst_path = sys.argv[1], sys.argv[2]
    raw = open(src_path, "rb").read()
    crlf = b"\r\n" in raw
    text = raw.decode("latin-1").replace("\r\n", "\n")
    lines = text.split("\n")
    out = []
    i = 0
    nfn = 0
    nesc = 0
    while i < len(lines):
        m = HDR.match(lines[i])
        if not m:
            out.append(lines[i])
            i += 1
            continue
        j = i + 1
        while j < len(lines) and lines[j] != "}":
            if HDR.match(lines[j]):
                raise SystemExit(f"nested header at line {j + 1}")
            j += 1
        body = lines[i + 1:j]
        prologue, res, tail = transform_fn(m.group(1), body)
        nesc += sum(1 for b in body if ESC.search(strip_cs(b)))
        out.append(lines[i] + prologue)
        out.extend(res)
        out.append(("    " + tail + "}") if tail else "}")
        nfn += 1
        i = j + 1
    if len(out) != len(lines):
        raise SystemExit(f"line count changed {len(lines)} -> {len(out)}")
    data = "\n".join(out)
    if crlf:
        data = data.replace("\n", "\r\n")
    if "--check" not in sys.argv:
        open(dst_path, "wb").write(data.encode("latin-1"))
    print(f"functions {nfn}, ctx lines {nesc}, lines {len(out)}, crlf {crlf}")


main()
