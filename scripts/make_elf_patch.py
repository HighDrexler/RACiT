"""make_elf_patch.py <from.elf> <to.elf> <out.patch>: a patch the launcher uses to turn one release's decrypted
EBOOT.elf into another's (launcher/src/elf_patch.h reads it). Made for Tools of Destruction, whose first USA disc
(01.00) has the same program as the Greatest Hits disc (02.00) but for 39 functions and shifted addresses.

Format (numbers little endian): "RACITEP1", SHA-256 of the from file, SHA-256 of the to file, u32 size of the to
file, then steps until that size is reached: varint n, zigzag varint d, varint m, m bytes. With shift changed by d
first, a step copies n bytes from the from file at (place in the to file + shift), and makes the next m from the from
file's bytes there plus the step's own m bytes (mod 256; past the from file's ends: plus 0). So the patch holds only
differences, not the program's own bytes, wherever the two programs match up.
The patch is applied again here and must give the to file."""
import hashlib, struct, sys

K, STEP = 16, 64


def varint(v):
    o = bytearray()
    while True:
        o.append(v & 127 | (128 if v > 127 else 0)); v >>= 7
        if not v: return bytes(o)


def shifts(a, b):
    """For each STEP bytes of b, the shift into a that matches best."""
    idx = {}
    for i in range(0, len(a) - K, 4): idx.setdefault(a[i:i + K], i)
    score = lambda s, i, n: -1 if i + s < 0 or i + s + n > len(a) else sum(x == y for x, y in zip(a[i + s:i + s + n], b[i:i + n]))
    s, out = 0, []
    for i in range(0, len(b), STEP):
        n = min(STEP, len(b) - i); best = score(s, i, n)
        if best < n * 0.95:
            cand = {p - j for j in range(i, min(i + n + 192, len(b) - K), 4) if (p := idx.get(b[j:j + K])) is not None}
            for c in sorted(cand, key=lambda c: abs(c - s))[:12]:
                t = score(c, i, n)
                if t > best + 4: best, s = t, c
        out.append(s)
    return out


def make(a, b):
    sh = shifts(a, b); out = bytearray(b"RACITEP1" + hashlib.sha256(a).digest() + hashlib.sha256(b).digest() + struct.pack("<I", len(b)))
    ok = lambda i, s: 0 <= i + s < len(a) and a[i + s] == b[i]
    at = lambda k: a[k] if 0 <= k < len(a) else 0
    i, cur = 0, 0
    while i < len(b):
        s = sh[i // STEP]; j = i
        here = lambda k: k < len(b) and sh[k // STEP] == s
        while here(j) and ok(j, s): j += 1
        m = j
        while here(m) and not all(here(m + k) and ok(m + k, s) for k in range(4)): m += 1   # until 4 can be copied again
        d = s - cur; cur = s
        out += varint(j - i) + varint(d << 1 if d >= 0 else (-d << 1) - 1) + varint(m - j) + bytes((b[k] - at(k + s)) & 255 for k in range(j, m)); i = m
    return bytes(out)


def apply(a, p):
    size, = struct.unpack_from("<I", p, 72); q = 76; out = bytearray(); s = 0
    def num():
        nonlocal q
        v = k = 0
        while True:
            c = p[q]; q += 1; v |= (c & 127) << k; k += 7
            if c < 128: return v
    while len(out) < size:
        n, z, m = num(), num(), num(); s += -((z + 1) >> 1) if z & 1 else z >> 1
        at = len(out) + s; assert n + m and (n == 0 or at >= 0 and at + n <= len(a))
        out += a[at:at + n]; at += n
        out += bytes((p[q + k] + (a[at + k] if 0 <= at + k < len(a) else 0)) & 255 for k in range(m)); q += m
    assert q == len(p)
    return bytes(out)


if __name__ == "__main__":
    a, b = open(sys.argv[1], "rb").read(), open(sys.argv[2], "rb").read()
    p = make(a, b)
    if apply(a, p) != b: sys.exit("the patch does not give the to file")
    open(sys.argv[3], "wb").write(p)
    print(len(p), "bytes, gives", hashlib.sha256(b).hexdigest())
