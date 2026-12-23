"""Map Quest for Booty addresses from one release's EBOOT to another's (EU BCES00301 1.01 -> US NPUA80145 1.00).

    python -I tools/qfb_eu2us.py <A EBOOT.ELF> <A functions.json> <B EBOOT.ELF> <B functions.json> 0xADDR [0xADDR ...]

The two builds are the same code with small shifts (functions aligned by their sizes, difflib). For each address:
  code (inside a function): the same offset in the aligned function; the function's normalised code (branch
       displacements, TOC offsets and lis/addi immediates masked) must be equal, else "?" and the share equal.
  data: every instruction that reaches it (r2-relative with the function's TOC, or lis + a d-form within 8 words) is
       found in A, moved to B as above, decoded there; the B addresses found are listed with their vote counts.
Read only; prints, writes nothing.
"""
import bisect, collections, difflib, json, struct, sys


def load_elf(path):
    d = open(path, "rb").read()
    phoff = struct.unpack_from(">Q", d, 0x20)[0]
    pe, pn = struct.unpack_from(">HH", d, 0x36)
    segs = []
    for i in range(pn):
        t, fl, off, va, pa, fs, ms, al = struct.unpack_from(">IIQQQQQQ", d, phoff + i * pe)
        if t == 1 and fs:
            segs.append((va, off, fs, fl))
    return d, segs


def word(img, va):
    d, segs = img
    for sva, off, fs, _ in segs:
        if sva <= va < sva + fs:
            return struct.unpack_from(">I", d, off + va - sva)[0]
    return None


def s16(x):
    return x - 0x10000 if x & 0x8000 else x


LOADSTORE = {32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 58, 62}
DFORM = (14, 32, 34, 36, 38, 40, 44, 48, 50, 52, 54, 58, 62)


def norm(w):
    op = w >> 26
    if op == 18:
        return w & 0xFC000003
    if op == 16:
        return w & 0xFFFF0003
    ra = (w >> 16) & 31
    if op == 15 or op == 14 or (op in (24, 25) and ra in (0, 2)) or (op in LOADSTORE and ra == 2):
        return w & 0xFFFF0000
    return w


def funcs(path):
    out = []
    for f in json.load(open(path)):
        s, e = int(f["start"], 16), int(f["end"], 16)
        if e > s:
            out.append((s, e, int(f.get("toc") or "0", 16)))
    out.sort()
    return out


def main():
    if len(sys.argv) < 6:
        sys.exit(__doc__)
    ai, af, bi, bf = load_elf(sys.argv[1]), funcs(sys.argv[2]), load_elf(sys.argv[3]), funcs(sys.argv[4])
    sm = difflib.SequenceMatcher(None, [e - s for s, e, _ in af], [e - s for s, e, _ in bf], autojunk=False)
    amap = {}
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == "equal" or (tag == "replace" and i2 - i1 == j2 - j1):
            for k in range(i2 - i1):
                amap[i1 + k] = j1 + k
    astarts = [s for s, _, _ in af]

    def fidx(a):
        i = bisect.bisect_right(astarts, a) - 1
        return i if i >= 0 and af[i][0] <= a < af[i][1] else None

    def code_map(a):
        i = fidx(a)
        if i is None or i not in amap:
            return None, 0.0
        (s, e, _), (bs, be, _) = af[i], bf[amap[i]]
        n = min(e - s, be - bs) // 4
        wa = [norm(word(ai, s + 4 * k) or 0) for k in range(n)]
        wb = [norm(word(bi, bs + 4 * k) or 0) for k in range(n)]
        eq = sum(x == y for x, y in zip(wa, wb)) / max(n, 1)
        return bs + (a - s), (eq if (e - s) == (be - bs) else min(eq, 0.99))

    def bfunc(b):
        starts = [s for s, _, _ in bf]
        i = bisect.bisect_right(starts, b) - 1
        return bf[i] if i >= 0 else None

    def data_refs(target):
        """(A instruction address, its d-form address, kind) for every reach of target in A's code."""
        out = []
        for s, e, toc in af:
            n = (e - s) // 4
            ws = [word(ai, s + 4 * k) for k in range(n)]
            for k, w in enumerate(ws):
                if w is None:
                    continue
                op, ra = w >> 26, (w >> 16) & 31
                if op in DFORM and ra == 2 and toc:
                    ea = (toc + s16(w & (0xFFFC if op in (58, 62) else 0xFFFF))) & 0xFFFFFFFF
                    if ea == target:
                        out.append((s + 4 * k, None, "toc"))
                if op == 15 and ra == 0:
                    rd, hi = (w >> 21) & 31, s16(w & 0xFFFF) << 16
                    for j in range(k + 1, min(n, k + 9)):
                        w2 = ws[j]
                        if w2 is None:
                            continue
                        o2 = w2 >> 26
                        if ((w2 >> 16) & 31) == rd and o2 in DFORM:
                            ea = (hi + s16(w2 & (0xFFFC if o2 in (58, 62) else 0xFFFF))) & 0xFFFFFFFF
                            if ea == target:
                                out.append((s + 4 * k, s + 4 * j, "lis"))
                            break
        return out

    for arg in sys.argv[5:]:
        a = int(arg, 16)
        if fidx(a) is not None:
            b, eq = code_map(a)
            if b is None:
                print("0x%08X code -> no aligned function" % a)
            else:
                print("0x%08X code -> 0x%08X %s (fn equal %.1f%%)" % (a, b, "=" if eq == 1.0 else "?", eq * 100))
            continue
        votes = collections.Counter()
        for ia, ja, kind in data_refs(a):
            ib, _ = code_map(ia)
            if ib is None:
                continue
            w = word(bi, ib)
            if kind == "toc":
                f = bfunc(ib)
                op = w >> 26
                if (w >> 16) & 31 == 2 and op in DFORM and f and f[2]:
                    votes[(f[2] + s16(w & (0xFFFC if op in (58, 62) else 0xFFFF))) & 0xFFFFFFFF] += 1
            else:
                jb, _ = code_map(ja)
                w2 = word(bi, jb)
                if w >> 26 == 15 and w2 is not None:
                    o2 = w2 >> 26
                    votes[((s16(w & 0xFFFF) << 16) + s16(w2 & (0xFFFC if o2 in (58, 62) else 0xFFFF))) & 0xFFFFFFFF] += 1
        if not votes:
            print("0x%08X data -> no references found" % a)
        else:
            tot = sum(votes.values())
            print("0x%08X data -> %s" % (a, ", ".join("0x%08X (%d/%d)" % (v, c, tot) for v, c in votes.most_common(4))))


if __name__ == "__main__":
    main()
