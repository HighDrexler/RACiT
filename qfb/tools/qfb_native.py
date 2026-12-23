"""Find a Lua native's code by its name: the name string, the u32 pointers to it in the data, and the OPD next to
each pointer (the registration tables pair a name with a function descriptor).

    python -I tools/qfb_native.py <EBOOT.ELF> name [name ...]

Prints, per name: string address, each reference and the code address of the OPD found beside it. Read only.
"""
import struct, sys


def load(path):
    d = open(path, "rb").read()
    phoff = struct.unpack_from(">Q", d, 0x20)[0]
    pe, pn = struct.unpack_from(">HH", d, 0x36)
    segs = []
    for i in range(pn):
        t, fl, off, va, pa, fs, ms, al = struct.unpack_from(">IIQQQQQQ", d, phoff + i * pe)
        if t == 1 and fs:
            segs.append((va, off, fs, fl))
    return d, segs


def va_of(segs, off):
    for va, so, fs, fl in segs:
        if so <= off < so + fs:
            return va + off - so
    return None


def rd32(d, segs, va):
    for sva, so, fs, fl in segs:
        if sva <= va < sva + fs - 3:
            return struct.unpack_from(">I", d, so + va - sva)[0]
    return None


def is_code(segs, va):
    return any(sva <= va < sva + fs and (fl & 1) for sva, so, fs, fl in segs)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    d, segs = load(sys.argv[1])
    data = [(va, so, fs) for va, so, fs, fl in segs if not (fl & 1)]
    for name in sys.argv[2:]:
        pat = b"\x00" + name.encode() + b"\x00"
        pos = d.find(pat)
        found = False
        while pos >= 0:
            sva = va_of(segs, pos + 1)
            if sva is not None:
                found = True
                refs = []
                key = struct.pack(">I", sva)
                for va, so, fs in data:
                    blob = d[so:so + fs]
                    i = blob.find(key)
                    while i >= 0:
                        if i % 4 == 0:
                            refs.append(va + i)
                        i = blob.find(key, i + 1)
                print("%s: string 0x%X, %d refs" % (name, sva, len(refs)))
                for r in refs[:6]:
                    near = []
                    for k in (-8, -4, 4, 8):
                        p = rd32(d, segs, r + k)
                        if p is not None and not is_code(segs, p):
                            code = rd32(d, segs, p)
                            if code is not None and is_code(segs, code):
                                near.append("%+d: OPD 0x%X -> code 0x%X (toc 0x%X)" % (k, p, code, rd32(d, segs, p + 4) or 0))
                    print("   ref 0x%X  %s" % (r, "; ".join(near) if near else "(no OPD beside it)"))
            pos = d.find(pat, pos + 1)
        if not found:
            print("%s: not found" % name)


if __name__ == "__main__":
    main()
