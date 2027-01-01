#!/usr/bin/env python3
"""pgo_merge.py [--names=<training exe>] [--fe] <out.profdata> <run.pgoraw[:weight]> [...]: the training runs' counters as one profile.

The training build (cmake -DNEXUS_PGO_GEN=ON) writes game/pgo_rt.c's layout. This sums the runs,
writes LLVM's text format and has llvm-profdata index it (LLVM_PROFDATA, default
C:/msvc/llvm_x/LLVM/bin/llvm-profdata.exe; its --write-prev-version output is what zig's clang 21
reads). Also writes <out>.txt, the functions by how often they were entered and how much ran in them.
"""
import hashlib, os, struct, subprocess, sys, zlib


def uleb(b, p):
    v = s = 0
    while True:
        c = b[p]; p += 1
        v |= (c & 0x7F) << s; s += 7
        if not c & 0x80:
            return v, p


def names_of(b):
    p, out = 0, {}
    while p < len(b):
        if b[p] == 0:                       # padding between the objects' name blobs
            p += 1
            continue
        n, q = uleb(b, p)
        z, q = uleb(b, q)
        raw = zlib.decompress(b[q:q + z]) if z else b[q:q + n]
        p = q + (z or n)
        for s in raw.split(b"\x01"):
            out[struct.unpack("<Q", hashlib.md5(s).digest()[:8])[0]] = s.decode("utf-8", "replace")
    return out


def load(path):
    b = open(path, "rb").read()
    assert b[:8] == b"NXPGO1\0\0", path
    n, = struct.unpack_from("<Q", b, 8)
    names = names_of(b[16:16 + n])
    p = 16 + n
    cnt, = struct.unpack_from("<Q", b, p); p += 8
    recs = {}
    for _ in range(cnt):
        nm, h, k = struct.unpack_from("<QQQ", b, p); p += 24
        c = struct.unpack_from("<%dQ" % k, b, p); p += 8 * k
        if (nm, h) in recs:                 # one function in several objects (inline)
            c = tuple(x + y for x, y in zip(recs[nm, h], c))
        recs[nm, h] = c
    return names, recs


def names_in_exe(path):
    """The names straight from the training exe's .lprfn section(s)."""
    b = open(path, "rb").read()
    pe, = struct.unpack_from("<I", b, 0x3C)
    n, = struct.unpack_from("<H", b, pe + 6)
    opt, = struct.unpack_from("<H", b, pe + 20)
    out = {}
    for i in range(n):
        o = pe + 24 + opt + 40 * i
        if b[o:o + 8].rstrip(b"\0") == b".lprfn":
            vsz, _, rsz, off = struct.unpack_from("<IIII", b, o + 8)
            out.update(names_of(b[off:off + min(vsz, rsz)]))
    return out


def main():
    args = sys.argv[1:]
    exe = args.pop(0)[len("--names="):] if args[0].startswith("--names=") else None
    fe = "--fe" in args                     # the counters of a -DNEXUS_PGO_FE=ON build
    if fe:
        args.remove("--fe")
    out, runs = args[0], args[1:]
    names, total = names_in_exe(exe) if exe else {}, {}
    for r in runs:
        path, w = r, 1.0
        head, _, tail = r.rpartition(":")
        try:
            w = float(tail); path = head
        except ValueError:
            pass
        nn, recs = load(path)
        names.update(nn)
        live = 0
        for k, c in recs.items():
            if any(c):
                live += 1
            c = [int(x * w) for x in c] if w != 1 else list(c)
            total[k] = [x + y for x, y in zip(total[k], c)] if k in total else c
        print("%s: %d functions, %d ran (weight %g)" % (path, len(recs), live, w))
    miss = 0
    txt = out + ".proftext"
    with open(txt, "w", newline="\n") as f:
        f.write(":fe\n" if fe else ":ir\n")
        for (nm, h), c in total.items():
            name = names.get(nm)
            if name is None:
                miss += 1
                continue
            f.write("%s\n%d\n%d\n%s\n\n" % (name, h, len(c), "\n".join(map(str, c))))
    print("%d functions, %d ran, %d without a name" % (len(total), sum(any(c) for c in total.values()), miss))
    prof = os.environ.get("LLVM_PROFDATA", "C:/msvc/llvm_x/LLVM/bin/llvm-profdata.exe")
    subprocess.check_call([prof, "merge", "--write-prev-version", "-sparse", txt, "-o", out])
    os.remove(txt)
    rows = sorted(((sum(c), max(c), names.get(nm, "?"), len(c)) for (nm, h), c in total.items() if any(c)), reverse=True)
    with open(out + ".txt", "w", newline="\n") as f:
        f.write("# blocks run, hottest block, function, counters\n")
        for r in rows:
            f.write("%d %d %s %d\n" % r)
    print(out, os.path.getsize(out), "bytes")


main()
