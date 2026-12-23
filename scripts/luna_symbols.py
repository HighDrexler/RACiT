"""Translate LunaSDK function names into this recompilation's guest addresses.

LunaSDK (https://github.com/VELD-Dev/LunaSDK, MIT) names A Crack in Time's
functions for the PSN release, NPUA80966 01.20. Its addresses are not ours:
the recompilation is built from the disc executable (BCUS98124). Each LunaSDK
symbol carries the masked first instructions of its function (`signature`),
which this script looks for at the start of every function of our executable.

    python -I scripts/luna_symbols.py --luna path/to/LunaSDK \
        --elf input/EBOOT.ELF --functions out/EBOOT.functions.json \
        --out out/luna_symbols.json

Pass 1 matches the signatures (a match must be unique). Pass 2 places the
functions without one between two matched neighbours whose distance is the
same in both executables, checked against the symbol's first instruction.
The output maps each name to our address, which `racit_api.hook` and
`find_function` take. Globals (kind: global) are not translated: list them
with --globals and resolve them from the functions that read them.
"""
import argparse, bisect, collections, json, re, struct, sys


def load_segments(path):
    elf = open(path, 'rb').read()
    if elf[:4] != b'\x7fELF' or elf[4] != 2 or elf[5] != 2:
        sys.exit(f'{path}: not a 64-bit big-endian ELF (a decrypted EBOOT is needed)')
    phoff, = struct.unpack_from('>Q', elf, 0x20)
    phentsize, phnum = struct.unpack_from('>HH', elf, 0x36)
    segs = []
    for i in range(phnum):
        p_type, _, p_off, p_va, _, p_filesz, _, _ = struct.unpack_from('>IIQQQQQQ', elf, phoff + i * phentsize)
        if p_type == 1:
            segs.append((p_va, p_off, p_filesz))

    def word(va):
        for sva, off, sz in segs:
            if sva <= va <= sva + sz - 4:
                return struct.unpack_from('>I', elf, off + va - sva)[0]
        return None
    return word


def load_symbols(path):
    syms, cur = [], None
    for line in open(path, encoding='utf-8'):
        m = re.match(r'^  - name: (\S+)', line)
        if m:
            cur = {'name': m.group(1)}
            syms.append(cur)
            continue
        m = re.match(r'^    (\w+): (.*?)\s*(#.*)?$', line)
        if m and cur is not None:
            cur[m.group(1)] = m.group(2).strip('"')
    return syms


def parse_sig(s):
    out = []
    for t in s.split():
        v, _, mk = t.partition('/')
        out.append((int(v, 16), int(mk, 16) if mk else 0xFFFFFFFF))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--luna', required=True, help='LunaSDK checkout')
    ap.add_argument('--symbols', default='symbols/acit/NPUA80966-01.20.yaml', help='symbol file, relative to --luna')
    ap.add_argument('--elf', default='input/EBOOT.ELF')
    ap.add_argument('--functions', default='out/EBOOT.functions.json')
    ap.add_argument('--out', default='out/luna_symbols.json')
    ap.add_argument('--globals', action='store_true', help='list how each global was resolved')
    ap.add_argument('--inc', help='also write the name table the game compiles in (game/luna_symbols.inc)')
    a = ap.parse_args()

    word = load_segments(a.elf)
    syms = load_symbols(f'{a.luna}/{a.symbols}')
    starts = [int(f['start'], 16) for f in json.load(open(a.functions))]
    start_set = set(starts)
    by_first = collections.defaultdict(list)
    for s in starts:
        w = word(s)
        if w is not None:
            by_first[w].append(s)

    stats = collections.Counter()
    found = {}   # name -> (luna address, our address)
    for sym in syms:
        if sym.get('kind') != 'function' or 'signature' not in sym:
            continue
        sig = parse_sig(sym['signature'])
        v0, m0 = sig[0]
        cands = by_first.get(v0, []) if m0 == 0xFFFFFFFF else starts
        hits = [s for s in cands
                if all((word(s + 4 * i) or 0) & m == v & m for i, (v, m) in enumerate(sig))]
        if len(hits) == 1:
            found[sym['name']] = (int(sym['code'], 16), hits[0])
            stats['signature'] += 1
        else:
            stats['signature_none' if not hits else 'signature_ambiguous'] += 1

    pairs = sorted(found.values())
    keys = [p[0] for p in pairs]
    for sym in syms:
        if sym.get('kind') != 'function' or 'signature' in sym or 'code' not in sym:
            continue
        addr = int(sym['code'], 16)
        i = bisect.bisect_left(keys, addr)
        if 0 < i < len(pairs):
            (lb, ob), (la, oa) = pairs[i - 1], pairs[i]
            ours = ob + (addr - lb)
            first = int(sym['first_insn'], 16) if 'first_insn' in sym else None
            if la - lb == oa - ob and ours in start_set and (first is None or word(ours) == first):
                found[sym['name']] = (addr, ours)
                stats['neighbours'] += 1
                continue
        stats['unplaced'] += 1

    funcs = [s for s in syms if s.get('kind') == 'function']
    out = {name: f'0x{ours:08X}' for name, (_, ours) in sorted(found.items())}

    info = {int(f['start'], 16): f for f in json.load(open(a.functions))}
    globs = resolve_globals([x for x in syms if x.get('kind') == 'global'], found, info, word)
    if a.globals:
        for s in syms:
            if s.get('kind') == 'global':
                r = globs.get(s['name'])
                print(f"  global {s['name']}: NPUA80966 {s.get('address')} -> "
                      + (f'0x{r[0]:08X} ({r[1]})' if r else 'not resolved'))

    json.dump({'source': a.symbols, 'elf': a.elf, 'functions': out,
               'globals': {k: f'0x{v[0]:08X}' for k, v in sorted(globs.items())}},
              open(a.out, 'w'), indent=1)
    print(f'{len(found)} of {len(funcs)} functions translated -> {a.out}', dict(stats))
    print(f'{len(globs)} of {sum(1 for s in syms if s.get("kind") == "global")} globals resolved')
    if a.inc:
        write_inc(a.inc, a.symbols, found, globs, info, word)
        print(f'name table -> {a.inc}')
    return 0 if stats['unplaced'] == 0 and stats['signature_ambiguous'] == 0 else 1


# Globals: LunaSDK names the function that reads each one. Pass 1 takes the
# base addresses that function puts in a register (lis/addi/ori, a pointer
# loaded from the TOC): the one nearest LunaSDK's address, within
# kGlobalReach, unless two globals would get the same one. The shift those
# show (one value for all, or nothing more is resolved) is the shift of the
# data between the builds. Pass 2 accepts a global only when its reader also
# forms LunaSDK's address plus exactly that shift (base + displacement counts).
kGlobalReach = 0x8000
kGlobalReaders = {
    'ClassTable_Sizes': ['Class_SizeOf'],
    'ClassTable_Parents': ['Class_IsA', 'Class_ParentOf', 'Class_RegisterAll'],
    'ClassTable_Vtables': ['Class_VtableOf'],
    'ClassTable_Registered': ['Class_RegisterAll', 'Class_SizeOf'],
    'Moby_Table': ['Moby_FromHandle'],
    'Level_Current': ['Level_GetCurrent'],
    'Pad_Slots': ['Pad_AllocSlot', 'Pad_Update'],
    'Players_Instance': ['sub_49EBF8', 'Hero_Get'],
    'Game_Clocks': ['GameClocks_Tick', 'GameClocks_Init'],
}


def reader_addresses(name, found, info, word):
    for reader in kGlobalReaders.get(name, []):
        if reader in found and found[reader][1] in info:
            f = info[found[reader][1]]
            yield reader, addresses_formed(found[reader][1], int(f['end'], 16), int(f['toc'], 16), word)


def resolve_globals(gsyms, found, info, word):
    first = {}
    for g in gsyms:
        luna, best = int(g['address'], 16), None
        for reader, (bases, _) in reader_addresses(g['name'], found, info, word):
            for v in bases:
                d = abs(v - luna)
                if d <= kGlobalReach and (best is None or d < best[2]):
                    best = (v, reader, d)
        if best:
            first[g['name']] = (best[0], best[1], best[0] - luna)
    shared = collections.Counter(v[0] for v in first.values())
    first = {k: v for k, v in first.items() if shared[v[0]] == 1}
    shifts = {v[2] for v in first.values()}
    out = {k: (v[0], f'base formed by {v[1]}') for k, v in first.items()}
    if len(shifts) != 1:
        return out
    shift = shifts.pop()
    for g in gsyms:
        if g['name'] in out:
            continue
        want = (int(g['address'], 16) + shift) & 0xFFFFFFFF
        for reader, (bases, eas) in reader_addresses(g['name'], found, info, word):
            if want in bases or want in eas:
                out[g['name']] = (want, f'{reader} forms it; data shift {shift:+#x}')
                break
    return out


def addresses_formed(start, end, toc, word):
    reg, seen, eas = {2: toc}, set(), set()
    for pc in range(start, end, 4):
        w = word(pc)
        if w is None:
            break
        op, rd, ra = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        simm = (w & 0xFFFF) - ((w & 0x8000) << 1)
        base = reg.get(ra) if ra else 0
        if op == 15:                                  # addis
            reg[rd] = None if base is None else (base + (simm << 16)) & 0xFFFFFFFF
        elif op == 14:                                # addi
            reg[rd] = None if base is None else (base + simm) & 0xFFFFFFFF
        elif op == 24:                                # ori rA, rS, uimm
            v = reg.get(rd)
            reg[ra] = None if v is None else v | (w & 0xFFFF)
        elif op in (32, 34, 40, 42, 48, 50, 36, 38, 44, 52, 54, 58, 62):   # loads / stores
            if ra and base is not None:
                ea = (base + simm) & 0xFFFFFFFF
                eas.add(ea)
                if op == 32:                          # lwz: follow constant pointers (TOC slots)
                    v = word(ea)
                    reg[rd] = v
                    if v:
                        seen.add(v)
                elif op < 36:
                    reg[rd] = None
            elif op < 36:
                reg[rd] = None
        else:
            if op == 31 or op in (21, 20, 28, 29):
                reg[ra if op != 31 else rd] = None
        for v in reg.values():
            if v:
                seen.add(v)
    return seen, eas


def write_inc(path, source, found, globs, info, word):
    with open(path, 'w', newline='\n') as f:
        f.write('/* Generated by scripts/luna_symbols.py from LunaSDK ' + source + ' (MIT,\n'
                ' * github.com/VELD-Dev/LunaSDK) and input/EBOOT.ELF (BCUS98124 1.00). Do not edit.\n'
                ' * { name, code, opd, first instruction }: luna_compat.cpp drops an entry whose\n'
                ' * first instruction is not in the running game. */\n')
        f.write('static const LunaSym kLunaFunctions[] = {\n')
        for name, (_, ours) in sorted(found.items()):
            opd = int(info[ours]['opd'], 16) if ours in info and info[ours].get('opd') else 0
            f.write(f'    {{ "{name}", 0x{ours:08X}u, 0x{opd:08X}u, 0x{word(ours):08X}u }},\n')
        f.write('};\nstatic const LunaGlobal kLunaGlobals[] = {\n')
        for name, (addr, _) in sorted(globs.items()):
            f.write(f'    {{ "{name}", 0x{addr:08X}u }},\n')
        f.write('    { nullptr, 0 },\n};\n')


if __name__ == '__main__':
    sys.exit(main())
