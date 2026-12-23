"""Find PPU code that loads the given data addresses: lis/addis + a d-form use within 8 words, or r2 (TOC) relative.
usage: python -I tools/qfb_refs.py <EBOOT.ELF> <functions.json> 0xADDR ... (e.g. a ToD global, then tools/qfb_match.py on its readers)"""
import json, struct, sys, bisect
elf, fj = sys.argv[1], sys.argv[2]; targets = [int(a, 16) for a in sys.argv[3:]]
d = open(elf, 'rb').read()
phoff = struct.unpack_from('>Q', d, 0x20)[0]; pe, pn = struct.unpack_from('>HH', d, 0x36)
segs = []
for i in range(pn):
    t, fl, off, va, pa, fs, ms, al = struct.unpack_from('>IIQQQQQQ', d, phoff + i * pe)
    if t == 1 and fs and (fl & 1): segs.append((va, d[off:off + fs]))
funcs = json.load(open(fj)); starts = sorted(int(f['start'], 16) for f in funcs)
tocs = sorted({int(f['toc'], 16) for f in funcs if f.get('toc')})
def fn(a):
    i = bisect.bisect_right(starts, a) - 1; return starts[i] if i >= 0 else 0
def s16(x): return x - 0x10000 if x & 0x8000 else x
for va, blob in segs:
    n = len(blob) // 4; w = struct.unpack('>%dI' % n, blob[:n * 4])
    for k in range(n):
        op = w[k] >> 26
        if op == 15 and ((w[k] >> 16) & 31) == 0:   # lis rD
            rd = (w[k] >> 21) & 31; hi = s16(w[k] & 0xFFFF) << 16
            for j in range(k + 1, min(n, k + 9)):
                o2 = w[j] >> 26; ra = (w[j] >> 16) & 31
                if ra == rd and o2 in (14, 32, 34, 36, 38, 40, 44, 48, 50, 52, 54, 58, 62):
                    ea = (hi + s16(w[j] & 0xFFFF)) & 0xFFFFFFFF
                    if o2 in (58, 62): ea = (hi + s16(w[j] & 0xFFFC)) & 0xFFFFFFFF
                    if ea in targets: print('lis 0x%08X ea 0x%08X in func 0x%X (+0x%X)' % (va + 4 * j, ea, fn(va + 4 * j), va + 4 * j - fn(va + 4 * j)))
        if op in (32, 58, 14) and ((w[k] >> 16) & 31) == 2:   # r2-relative
            disp = s16(w[k] & (0xFFFC if op == 58 else 0xFFFF))
            for t in tocs:
                ea = (t + disp) & 0xFFFFFFFF
                if ea in targets: print('toc 0x%08X (toc 0x%X) ea 0x%08X in func 0x%X (+0x%X)' % (va + 4 * k, t, ea, fn(va + 4 * k), va + 4 * k - fn(va + 4 * k)))
