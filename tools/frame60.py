#!/usr/bin/env python3
"""frame60.py <EBOOT.ELF> <lifted folder> <game> [--write]    game: tod | qfb | qfb_eu | nexus

Above 60 fps the code that counts FRAMES as time must still see 60 a second (host side: frame60.inc).
The engine's Timer counts frames at +0xD0. Three edits in the lifted code, none adds a branch
(the PGO profiles stay valid), all neutral at 60 fps and below (skew 0, hold 0, scale 256):
  gate  "every Nth frame" ((count + id) % N == 0): count -> count - g_f60_skew (a 60 Hz count), and
        the compare's right side - g_f60_hold (1 on a frame where that count stood still: never equal)
  abs   "more than N frames since the level started": count -> count - g_f60_skew
  dur   "N frames after a stored count": N -> N * g_f60_q8 / 256 (the measured rate / 60)
  tick  after the store of the new count: f60_tick(timer)
Gates and abs are found in the EBOOT by their instructions, dur and tick are listed here.
Run after every lift; a chunk already done is left alone. Stops without writing when a site is not found."""
import sys, os, re, glob, struct, bisect
from array import array
GAMES = {   # timer, tick store, {duration site: constant or 'r<n>'}, how the timer's address is made
 'tod':    (0x10731D00, 0x69B314, {0x3050E8: 300}),
 'qfb':    (0xE67B00,   0x5896E0, {0x23593C: 300}),
 'qfb_eu': (0xE67B00,   0x5897F8, {0x23595C: 300}),
 'nexus':  (0xF940E8,   0x6A0118, {0x12D078: 0x1E, 0x493D10: 0x3C, 0x7709A8: 'r29'}),
}
elf, folder, game = sys.argv[1:4]; write = '--write' in sys.argv
timer, tick, durs = GAMES[game]
d = open(elf, 'rb').read(); ph, n = struct.unpack('>Q', d[32:40])[0], struct.unpack('>H', d[56:58])[0]
seg = [struct.unpack('>IIQQQQQQ', d[ph+i*56:ph+i*56+56]) for i in range(n)]; seg = [s for s in seg if s[0] == 1 and s[5]]
def words(s):
    a = array('I'); a.frombytes(d[s[2]:s[2] + s[5]//4*4]); a.byteswap(); return a
W = {s[3]: words(s) for s in seg}; lo = seg[0][3]; w = W[lo]
def rd(x):
    for b, a in W.items():
        if b <= x < b + len(a)*4 and x % 4 == 0: return a[(x-b)//4]
def s16(x): return (x & 0xffff) - ((x & 0x8000) << 1)
hi = lo + len(w)*4
from collections import Counter
C = Counter(); pairs = {}
for b, a in W.items():
    if b == lo: continue
    for k in range(len(a)-1):
        if lo <= a[k] < hi and a[k] % 4 == 0 and a[k+1] > hi: C[a[k+1]] += 1; pairs[a[k]] = a[k+1]
tocs = [x for x, c in C.most_common(3)]; desc = {k: v for k, v in pairs.items() if v in tocs}; ds = sorted(desc)
def toc(a): return desc[ds[max(0, bisect.bisect_right(ds, a)-1)]]
def reads():
    for i, x in enumerate(w):
        if x & 0xFC00FFFF != 0x800000D0: continue
        ra = (x >> 16) & 31
        for j in range(i-1, max(0, i-500), -1):
            y = w[j]; o = y >> 26
            if y == 0x4E800020: break
            if game == 'nexus':
                if (o in (12, 14)) and (y >> 21) & 31 == ra:
                    if y & 0xffff == timer & 0xffff: yield i
                    break
                if o in (15, 32, 33, 34, 40, 58) and (y >> 21) & 31 == ra: break
            elif (y >> 21) & 31 == ra and o in (32, 33, 34, 40, 14, 15, 58):
                if o == 32 and (y >> 16) & 31 == 2 and rd(toc(lo+j*4) + s16(y)) == timer: yield i
                break
def kind(i):
    a = lo + i*4
    if a in durs: return 'dur'
    rt = (w[i] >> 21) & 31; cur = {rt}; mod = False
    for x in w[i+1:i+13]:
        o = x >> 26; xo = (x >> 1) & 1023
        if o == 10 and (x >> 16) & 31 == rt and not mod and x & 0xffff in range(0x14, 0x40): return 'abs'
        if o == 31 and xo & 511 == 11: mod = True                                  # mulhwu
        if o == 21 and (x >> 21) & 31 in cur and (x >> 11) & 31 == 0 and (x >> 1) & 31 == 31 and 0x1A <= (x >> 6) & 31 <= 0x1E:
            cur.add((x >> 16) & 31); mod = True                                     # clrlwi: % 2..32
        if o == 31 and xo & 511 in (266, 10): cur.add((x >> 21) & 31)               # add / addc
        if mod and (o == 11 or (o == 31 and xo == 0)):                              # cmpwi x,0 / cmpw x,y
            return 'gate' if o == 31 or x & 0xffff == 0 else None
        if o in (10, 11, 16, 18): 
            if o != 16 or (x >> 21) & 0x14 != 0x14: 
                if o in (16, 18): return None
sites = [(lo+i*4, kind(i)) for i in reads()]; sites = [(a, k) for a, k in sites if k] + [(tick, 'tick')]
miss = [hex(a) for a in durs if a not in dict(sites)]
if miss: sys.exit(f'duration sites are not reads of the timer: {miss}')
# ---- the lifted text
DECL = ('extern "C" { extern uint32_t g_f60_skew, g_f60_q8; extern int32_t g_f60_hold; void f60_tick(uint32_t, uint8_t*); } '
        'static inline int64_t f60_frames(uint32_t n) { return (int64_t)(((uint64_t)n * g_f60_q8) >> 8); }   /* tools/frame60.py */')
R = r'(?:rg_|r)'
files = sorted(glob.glob(os.path.join(folder, 'ppu_recomp_*.cpp'))); T = {}; F = []
for f in files:
    L = open(f, encoding='latin-1', newline='').read().split('\n'); T[f] = L
    for k, l in enumerate(L):
        m = re.match(r'void func_([0-9A-F]{8})\w*\(ppu_context\* ctx\) \{', l)
        if m: F.append((int(m[1], 16), f, k))
done = [f for f in files if any('g_f60_' in l or 'f60_tick' in l for l in T[f][:40])]
if done: sys.exit(f'already patched: {len(done)} chunks')
F.sort(); starts = [x[0] for x in F]
def dest(x):   # the register an instruction sets, for the match
    if x == 0x60000000: return None
    o = x >> 26
    if o in (32, 34, 40, 14, 12, 15, 58, 7, 8): return (x >> 21) & 31
    if o in (24, 21, 28): return (x >> 16) & 31
    if o == 31:
        xo = (x >> 1) & 1023
        if xo & 511 in (266, 10, 40, 8, 11, 104, 235): return (x >> 21) & 31
        if xo in (444, 28, 922, 986, 954, 24, 536): return (x >> 16) & 31
def match(f, k, i, store):
    L = T[f]; x = w[i]; rt, ra = (x >> 21) & 31, (x >> 16) & 31
    want = [q for q in (dest(y) for y in w[i+1:i+9]) if q is not None][:4]
    out = []; end = k + 1
    while end < len(L) and not L[end].startswith('}'): end += 1
    pat = re.compile(rf'vm_write32\({R}{ra} \+ 0xD0,.*{R}{rt}\)' if store else rf'^\s*{R}{rt} = vm_read32\({R}{ra} \+ 0xD0\);')
    for j in range(k, end):
        if pat.search(L[j]):
            got = []
            for l in L[j+1:j+24]:
                q = re.match(rf'\s*{R}(\d+) = ', l) or re.search(rf'; {R}(\d+) = _r;| {R}(\d+) = result;', l) 
                if q: got.append(int(next(g for g in q.groups() if g)))
            it = iter(got)
            if all(any(g == v for g in it) for v in want): out.append(j)
    return out
edits = []; bad = 0; stat = Counter()
for a, k in sites:
    i = (a - lo)//4; hits = []
    p = bisect.bisect_right(starts, a) - 1; q = p
    while q >= 0 and starts[q] > a - 0x6000 and p - q < 60:
        s, f, ln = F[q]
        nxt = starts[p]
        for j in match(f, ln, i, k == 'tick'):
            hits.append((s, f, j))
        q -= 1
        if hits and s < nxt - 0x20: break
    near = [h for h in hits if h[0] >= starts[p] - 0x20] or hits
    # the same instruction order when a function holds several alike
    if len({(h[0]) for h in near}) < len(near):
        fn = near[0][0]; same = [b for b, kk in sites if fn <= b and bisect.bisect_right(starts, b) == p+1 and b <= a]
        print(f'  {a:X} {k}: {len(near)} alike in one function', [(hex(h[0]), h[2]) for h in near])
    if not near: print(f'  {a:X} {k}: NOT FOUND (function {starts[p]:X})'); bad += 1; continue
    stat[k] += 1; edits += [(a, k, f, j) for s, f, j in near]
def ed(a, k, f, j):
    L = T[f]; l = L[j]
    if k == 'tick': L[j] = l + f' f60_tick(0x{timer:X}u, vm_base);'; return True
    if k in ('gate', 'abs') and 'g_f60_skew' not in l:
        L[j] = re.sub(rf'(vm_read32\({R}\d+ \+ 0xD0\))', r'(uint32_t)(\1 - g_f60_skew)', l)
    if k == 'abs': return True
    for m in range(j+1, j+22):
        if k == 'gate' and 'cr_val' in L[m]:
            if 'g_f60_hold' in L[m]: return True
            L[m], c = re.subn(r'(int64_t b = )([^;]+);', r'\1(\2) - g_f60_hold;', L[m], count=1); return c == 1
        if k == 'dur':
            v = durs[a]
            if v == 'r29': L[m], c = re.subn(rf'(b = )(\(uint32_t\){R}29);', r'\1f60_frames(\2);', L[m])
            else: L[m], c = re.subn(rf'(?<![\w])(-?)(?:0x{v:X}|{v})(?=[);])', rf'\1f60_frames({v})', L[m]) if ('cr_val' in L[m] or f'(-{v})' in L[m]) else (L[m], 0)
            if c: return c == 1
    return False
for e in sorted(set(edits)):
    if e in edits and not ed(*e): print(f'  {e[0]:X} {e[1]}: text not as expected at {os.path.basename(e[2])}:{e[3]+1}'); bad += 1
print(game, dict(stat), 'edits', len(set(edits)), 'problems', bad)
if '--show' in sys.argv:
    for a, k, f, j in sorted(set(edits)):
        print(f'{a:X} {k} {os.path.basename(f)}:{j+1}'); [print('     ', l.strip()[:170]) for l in T[f][j:j+20] if 'f60' in l]
if bad: sys.exit(1)
if write:
    for f in sorted({e[2] for e in edits}):
        L = T[f]; k = next(i for i, l in enumerate(L) if l.startswith('#include')); L.insert(k+1, DECL + ('\r' if L[k].endswith('\r') else ''))
        open(f + '.f60', 'w', encoding='latin-1', newline='').write('\n'.join(L)); os.replace(f + '.f60', f)
    print('written', len({e[2] for e in edits}), 'chunks')
