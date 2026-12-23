#!/usr/bin/env python3
"""link_prx.py -- links PowerPC64 (ELFv1) objects into a PS3 module, for the tests.

    python link_prx.py out.prx a.o b.o ...

LunaSDK builds modules with ppu-ld and its own prxgen.py; neither runs here, so
this does the same job for the objects zig's clang makes: the segments of
sdk/prx/prx.ld, module info and exports of sdk/prx/prx_module.S, relocations of
docs/prx-format.md. Standard library only."""
import struct
import sys

SHF_WRITE, SHF_ALLOC, SHF_EXEC, SHF_TLS = 1, 2, 4, 0x400
NOBITS = 8


class Sec:
    def __init__(self, obj, idx, name, typ, flags, data, size, align):
        self.obj, self.idx, self.name, self.type, self.flags = obj, idx, name, typ, flags
        self.data, self.size, self.align = data, size, max(align, 1)
        self.rel, self.addr = [], None


def cstr(b, o):
    return b[o:b.index(b"\0", o)].decode()


def read(path):
    b = open(path, "rb").read()
    assert b[:6] == b"\x7fELF\x02\x02", path
    shoff, = struct.unpack_from(">Q", b, 40)
    shnum, shstr = struct.unpack_from(">HH", b, 60)
    raw = [struct.unpack_from(">IIQQQQIIQQ", b, shoff + 64 * i) for i in range(shnum)]
    secs = [Sec(path, i, cstr(b, raw[shstr][4] + r[0]), r[1], r[2], b"" if r[1] == NOBITS else b[r[4]:r[4] + r[5]], r[5], r[8])
            for i, r in enumerate(raw)]
    syms = []
    for i, r in enumerate(raw):
        if r[1] == 2:
            stro = raw[r[6]][4]
            for o in range(0, r[5], 24):
                nm, info, _other, shn, val, _sz = struct.unpack_from(">IBBHQQ", b, r[4] + o)
                syms.append((cstr(b, stro + nm), info >> 4, info & 15, shn, val))
    for r in raw:
        if r[1] == 4:
            for o in range(0, r[5], 24):
                off, info, add = struct.unpack_from(">QQq", b, r[4] + o)
                secs[r[7]].rel.append((off, info & 0xFFFFFFFF, info >> 32, add))
    return secs, syms


def main(out, paths):
    objs = [read(p) for p in paths]
    glob = {}   # name -> (section or None, value, weak)
    for secs, syms in objs:
        for name, bind, _typ, shn, val in syms:
            if bind == 0 or shn == 0:
                continue
            weak = bind == 2
            if name not in glob or (glob[name][2] and not weak):
                glob[name] = (secs[shn] if shn < 0xFF00 else None, val, weak)

    # Sections, in the order of prx.ld. A second copy of an inline function's
    # section (COMDAT) is kept: it is only unused.
    keep = [s for secs, _ in objs for s in secs
            if s.flags & SHF_ALLOC and s.size and not s.flags & SHF_TLS and not s.name.startswith((".eh_frame", ".note", ".comment"))]
    for s in keep:
        if s.name.startswith((".init_array", ".ctors")):
            sys.exit(f"{s.obj}: {s.name}: a module runs no constructors")
    text = [s for s in keep if s.flags & SHF_EXEC]
    data = [s for s in keep if not s.flags & SHF_EXEC]

    def group(s):
        if s.type == NOBITS: return 9
        if s.name.startswith((".toc", ".got")): return 8
        if s.name.startswith(".opd"): return 7
        if s.name.startswith(".luna.hookreg"): return 5
        return 2 if s.flags & SHF_WRITE else 1
    data.sort(key=group)

    at = 0
    for s in text:
        at = -(-at // s.align) * s.align
        s.addr = at
        at += s.size
    info = -(-at // 16) * 16                       # module info, exports, NIDs, addresses
    seg0_size = info + 0x34 + 0x1C + 8 + 8
    base1 = -(-seg0_size // 0x10000) * 0x10000
    at = base1
    toc = hook0 = hook1 = file_end = None
    for s in data:
        if s.type == NOBITS and file_end is None: file_end = at
        at = -(-at // s.align) * s.align
        s.addr = at
        if group(s) == 8 and toc is None: toc = at + 0x8000
        if group(s) == 5:
            hook0 = at if hook0 is None else hook0
            hook1 = at + s.size
        at += s.size
    if file_end is None: file_end = at
    if hook0 is None: hook0 = hook1 = base1
    if toc is None: toc = base1 + 0x8000
    # The two lv2 descriptors go after the bss-free data: reserve them at the end.
    lv2 = -(-at // 8) * 8
    end = lv2 + 16
    img = bytearray(end)
    for s in keep:
        img[s.addr:s.addr + len(s.data)] = s.data
    prx = []   # (offset, value segment, patched segment, type, value)

    def seg(a): return 1 if a >= base1 else 0
    def absolute(a, typ, v, null=False):
        p = seg(a)
        vs = 0xFF if null else seg(v)
        prx.append((a - base1 * p, vs, p, typ, v - (0 if null else base1 * vs)))

    special = {"__luna_hookreg_start": hook0, "__luna_hookreg_end": hook1, ".TOC.": toc}

    def sym(obj, i):
        name, bind, _typ, shn, val = obj[1][i]
        if bind == 0 and shn:
            return obj[0][shn].addr + val if obj[0][shn].addr is not None else None
        if name in glob:
            s, v, _ = glob[name]
            return v if s is None else s.addr + v
        if name in special: return special[name]
        if bind == 2: return None   # weak and undefined: null
        sys.exit(f"undefined symbol {name}")

    opd = {}   # descriptor address -> code address
    for obj in objs:
        for s in obj[0]:
            if s.addr is not None and s.name.startswith(".opd"):
                for off, typ, i, add in s.rel:
                    if typ == 38 and off % 24 == 0: opd[s.addr + off] = sym(obj, i) + add

    def put(a, n, v): img[a:a + n] = (v & ((1 << 8 * n) - 1)).to_bytes(n, "big")
    def get(a, n): return int.from_bytes(img[a:a + n], "big")
    for obj in objs:
        for s in obj[0]:
            if s.addr is None: continue
            for off, typ, i, add in s.rel:
                a = s.addr + off
                if typ == 51: put(a, 8, toc); absolute_toc = (a - base1 * seg(a), 1, seg(a), 38, toc - base1); prx.append(absolute_toc); continue
                v = sym(obj, i)
                null = v is None
                v = 0 if null else v + add
                if typ == 38: put(a, 8, v); absolute(a, 38, v, null)
                elif typ == 1: put(a, 4, v); absolute(a, 1, v, null)
                elif typ == 10:
                    v = opd.get(v, v) - a
                    assert -0x2000000 <= v < 0x2000000 and seg(a) == 0
                    put(a, 4, (get(a, 4) & ~0x03FFFFFC) | (v & 0x03FFFFFC))
                elif typ == 11: put(a, 4, (get(a, 4) & ~0xFFFC) | ((v - a) & 0xFFFC))
                elif typ == 44:
                    assert seg(a) == seg(v)
                    put(a, 8, v - a)
                elif typ == 26:
                    assert seg(a) == seg(v)
                    put(a, 4, v - a)
                elif typ in (47, 48): put(a, 2, v - toc)
                elif typ == 49: put(a, 2, (v - toc) >> 16)
                elif typ == 50: put(a, 2, (v - toc + 0x8000) >> 16)
                elif typ in (63, 64): put(a, 2, (get(a, 2) & 3) | ((v - toc) & 0xFFFC))
                elif typ in (110,): pass                       # tls: none
                else: sys.exit(f"{s.obj} {s.name}+0x{off:x}: relocation type {typ}")

    # Module info and the management export.
    exp, nids, addrs = info + 0x34, info + 0x50, info + 0x58
    img[info:info + 32] = b"\0\0\1\1" + b"test_module".ljust(28, b"\0")
    put(info + 0x20, 4, toc); prx.append((info + 0x20, 1, 0, 1, toc - base1))
    for o, v in ((0x24, exp), (0x28, exp + 0x1C), (0x2C, exp + 0x1C), (0x30, exp + 0x1C)): put(info + o, 4, v); absolute(info + o, 1, v)
    put(exp, 1, 0x1C); put(exp + 4, 2, 0x8000); put(exp + 6, 2, 2)
    put(exp + 0x14, 4, nids); absolute(exp + 0x14, 1, nids)
    put(exp + 0x18, 4, addrs); absolute(exp + 0x18, 1, addrs)
    put(nids, 4, 0xBC9A0086); put(nids + 4, 4, 0xAB779874)
    for k, name in enumerate(("module_start", "module_stop")):
        put(addrs + 4 * k, 4, lv2 + 8 * k); absolute(addrs + 4 * k, 1, lv2 + 8 * k)
        if name not in glob: continue
        s, v, _ = glob[name]
        put(lv2 + 8 * k, 4, opd[s.addr + v]); absolute(lv2 + 8 * k, 1, opd[s.addr + v])
        put(lv2 + 8 * k + 4, 4, toc); prx.append((lv2 + 8 * k + 4 - base1, 1, 1, 1, toc - base1))

    # Every address must come from its relocation: what the file holds there is junk.
    rel = b"".join(struct.pack(">QHBBIQ", o, 0, vs, ps, t, v) for o, vs, ps, t, v in prx)
    for o, _vs, ps, t, _v in prx:
        put(o + base1 * ps, 8 if t == 38 else 4, 0xDEADBEEFDEADBEEF)
    f0, f1 = 0x100, 0x100 + seg0_size
    f2 = f1 + (end - base1)
    ph = struct.pack(">IIQQQQQQ", 1, 5, f0, 0, f0 + info, seg0_size, seg0_size, 0x10000)
    ph += struct.pack(">IIQQQQQQ", 1, 6, f1, base1, 0, end - base1, end - base1, 0x10000)
    ph += struct.pack(">IIQQQQQQ", 0x700000A4, 0, f2, 0, 0, len(rel), 0, 16)
    eh = b"\x7fELF\x02\x02\x01\x66" + bytes(8) + struct.pack(">HHIQQQIHHHHHH", 0xFFA4, 21, 1, 0, 64, 0, 0, 64, 56, 3, 64, 0, 0)
    open(out, "wb").write((eh + ph).ljust(f0, b"\0") + bytes(img[:seg0_size]) + bytes(img[base1:end]) + rel)
    print(f"{out}: {len(text)}+{len(data)} sections, code 0x{seg0_size:x}, data 0x{end - base1:x}, {len(prx)} relocations")


main(sys.argv[1], sys.argv[2:])
