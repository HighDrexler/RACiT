"""Find Tools of Destruction functions in the Quest for Booty EBOOT (same engine, built a year later).

    python -I tools/qfb_match.py <ToD EBOOT.ELF> <ToD functions.json> <QfB EBOOT.ELF> <QfB functions.json> 0xADDR [0xADDR ...]

Each ToD address (a function start, or an address inside a function: the match then names the same
offset in the QfB function) is matched by the function's normalised code: branch displacements, TOC
offsets (r2-relative loads/stores/addi) and lis immediates are masked, everything else must be equal.
Exact matches print "=", otherwise the closest QfB functions of a similar length print with their
share of equal normalised words (difflib ratio). Read only; prints, writes nothing.
"""
import bisect, difflib, json, struct, sys


def load_elf(path):
    d = open(path, "rb").read()
    phoff = struct.unpack_from(">Q", d, 0x20)[0]
    pe, pn = struct.unpack_from(">HH", d, 0x36)
    segs = []
    for i in range(pn):
        t, fl, off, va, pa, fs, ms, al = struct.unpack_from(">IIQQQQQQ", d, phoff + i * pe)
        if t == 1 and fs:
            segs.append((va, off, fs))
    return d, segs


def words(img, va, n):
    d, segs = img
    for sva, off, fs in segs:
        if sva <= va and va + 4 * n <= sva + fs:
            o = off + va - sva
            return list(struct.unpack_from(">%dI" % n, d, o))
    raise SystemExit("0x%X not file-backed" % va)


LOADSTORE = {32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 58, 62}


def norm(w):
    op = w >> 26
    if op == 18:                       # b / bl
        return w & 0xFC000003
    if op == 16:                       # bc
        return w & 0xFFFF0003
    ra = (w >> 16) & 31
    if op == 15:                       # addis / lis
        return w & 0xFFFF0000
    if op in (14, 24, 25) and ra in (0, 2):   # li / addi r,r2 / ori (low half of an address)
        return w & 0xFFFF0000
    if op in LOADSTORE and ra == 2:    # TOC-relative
        return w & 0xFFFF0000
    if op == 14:                       # addi rX,rY,lo (low half after a lis): mask too
        return w & 0xFFFF0000
    return w


def funcs(path):
    out = []
    for f in json.load(open(path)):
        s, e = int(f["start"], 16), int(f["end"], 16)
        if e > s:
            out.append((s, e))
    out.sort()
    return out


def containing(fl, a):
    i = bisect.bisect_right([s for s, _ in fl], a) - 1
    if i >= 0 and fl[i][0] <= a < fl[i][1]:
        return fl[i]
    return None


def main():
    if len(sys.argv) < 6:
        sys.exit(__doc__)
    timg, tfl, qimg, qfl = load_elf(sys.argv[1]), funcs(sys.argv[2]), load_elf(sys.argv[3]), funcs(sys.argv[4])
    qnorm = {}
    qbody = {}
    for s, e in qfl:
        try:
            b = tuple(norm(w) for w in words(qimg, s, (e - s) // 4))
        except SystemExit:
            continue
        qbody[s] = b
        qnorm.setdefault(b, []).append(s)
    for arg in sys.argv[5:]:
        a = int(arg, 16)
        f = containing(tfl, a)
        if not f:
            print("%s: not inside a ToD function" % arg)
            continue
        s, e = f
        off = a - s
        b = tuple(norm(w) for w in words(timg, s, (e - s) // 4))
        hit = qnorm.get(b)
        if hit:
            print("%s: ToD func 0x%06X+0x%X (%d words) = QfB %s" % (arg, s, off, len(b), ", ".join("0x%06X" % (h + off) for h in hit)))
            continue
        n = len(b)
        cands = []
        for qs, qb in qbody.items():
            if abs(len(qb) - n) <= max(4, n // 8):
                cands.append((qs, qb))
        best = []
        sm = difflib.SequenceMatcher(autojunk=False)
        sm.set_seq2(b)
        for qs, qb in cands:
            sm.set_seq1(qb)
            if sm.real_quick_ratio() < 0.6 or sm.quick_ratio() < 0.6:
                continue
            best.append((sm.ratio(), qs, len(qb)))
        best.sort(reverse=True)
        print("%s: ToD func 0x%06X+0x%X (%d words): no exact match; closest: %s" % (
            arg, s, off, n, ", ".join("0x%06X (%.3f, %d w)" % (q, r, l) for r, q, l in best[:4]) or "none"))


if __name__ == "__main__":
    main()
