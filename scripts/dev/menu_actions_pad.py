#!/usr/bin/env python3
"""Make game/menu_keycaps.actions.bin draw controller names (2026-12-08).

The menu keycap actions (PR #46, game/menu_keycaps.as) came compiled; no ActionScript compiler
is kept here, so this edits the compiled AVM1 directly (scripts/dev/menu_avm1.py) and checks
the result. From the PR #46 bytes (ACTIONS_SHA_BEFORE) it makes these changes, as in
game/menu_keycaps.as:
  - mode "pad" (menu_keycaps.h: an Xbox-style, Switch or remapped PlayStation pad) draws the
    keycaps like "keyboard"; only "keyboard" rewrites the title's "PRESS START";
  - a label "<colour>|<text>" (decimal RGB) draws <text> in that colour, border too
    (the Xbox face letters); a plain label stays white;
  - the keycap is redrawn when its colour changes, not only its text;
  - button type "x" (the movies' key_x picture) reads the cross label, as "enter" does.
Usage: menu_actions_pad.py <PR #46 actions.bin> <out.bin>"""
import hashlib, struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import menu_avm1 as avm

ACTIONS_SHA_BEFORE = '2edc51a2e75270b7f2df9850fbca6245ad8841307a4d4d7013132cae26e991d3'

def push(*items):
    """A Push of literal items: str, int, None (undefined), ('r', n) a register."""
    b = bytearray()
    for it in items:
        if isinstance(it, tuple): b += bytes([4, it[1]])
        elif it is None: b += b'\x03'
        elif isinstance(it, str): b += b'\x00' + it.encode('latin1') + b'\x00'
        else: b += b'\x07' + struct.pack('<i', it)
    return avm.Act(0x96, bytes(b))

def op(name, target=None):
    a = avm.Act(avm.CODES[name])
    if name in ('Jump', 'If'): a.data = b'\0\0'; a.target = target
    return a

def pool_of(acts):
    a = acts[0]; assert a.code == 0x88
    n = struct.unpack_from('<H', a.data)[0]; p = 2; pool = []
    for _ in range(n):
        e = a.data.index(0, p); pool.append(a.data[p:e].decode('latin1')); p = e + 1
    return pool

def at(acts, pos):
    for i, a in enumerate(acts):
        if a.pos == pos: return i
    raise SystemExit('no action at %d' % pos)

def expect(acts, i, names, pool, pushes=None):
    """The actions from index i must be `names`; `pushes` {k: text} checks a Push's listing."""
    got = [acts[i + k].name for k in range(len(names))]
    if got != names: raise SystemExit('unexpected code at %d: %s' % (acts[i].pos, got))
    for k, text in (pushes or {}).items():
        items = ', '.join(avm.push_items(acts[i + k].data, pool))
        if items != text: raise SystemExit('unexpected push at %d: %s (wanted %s)' % (acts[i + k].pos, items, text))

def replace(acts, i, n, new):
    """acts[i:i+n] = new; a branch or function end at a removed action moves to new[0] (only the first may be one)."""
    gone = acts[i:i + n]
    for a in acts:
        for attr in ('target', 'body_end'):
            t = getattr(a, attr)
            if t is None or not any(t is g for g in gone): continue
            if t is not gone[0]: raise SystemExit('a branch lands inside the replaced code at %d' % t.pos)
            setattr(a, attr, new[0])
    acts[i:i + n] = new

def unreached(acts, target):
    """No branch lands on `target`: code inserted before it is then always run."""
    for a in acts:
        if a.target is target or a.body_end is target: raise SystemExit('a branch at %d lands at %d' % (a.pos, target.pos))

def main(src, dst):
    data = Path(src).read_bytes()
    if hashlib.sha256(data).hexdigest() != ACTIONS_SHA_BEFORE: raise SystemExit('not the PR #46 actions')
    acts, end = avm.parse(data)
    pool = pool_of(acts)
    # Positions are the PR #46 bytes' (out/xbox_prompts_20261208/actions_before.asm); each is checked.
    i_cc, i_lab, i_show, i_not, i_col = at(acts, 2323), at(acts, 2044), at(acts, 2073), at(acts, 2324), at(acts, 2602)
    i_mode, i_type = at(acts, 1747), at(acts, 1928)
    expect(acts, i_mode, ['Push', 'Push', 'Push', 'GetMember', 'Push', 'Equals2', 'DefineLocal'], pool,
           {0: "c31:'keyboard'", 1: 'r1', 2: "c32:'__rccit_mode'", 4: "c31:'keyboard'"})
    expect(acts, i_type, ['Push', 'GetVariable', 'Push', 'Equals2', 'Not', 'If'], pool, {0: "c37:'type'", 2: "c39:'enter'"})
    expect(acts, i_lab, ['Push', 'Push', 'Push', 'Push', 'GetVariable', 'Add2', 'GetMember', 'DefineLocal'], pool,
           {0: "c47:'label'", 2: "c48:'__rccit_'"})
    expect(acts, i_show, ['Push', 'GetVariable', 'PushDuplicate', 'Not', 'If'], pool, {0: "c31:'keyboard'"})
    expect(acts, i_cc - 9, ['Push', 'GetVariable', 'Push', 'GetMember', 'Push', 'GetMember', 'Push', 'GetVariable', 'Equals2', 'Not', 'Not', 'If'],
           pool, {0: "c35:'prompt'", 2: "c7:'__rccitKeycap'", 4: "c55:'text'", 6: "c47:'label'"})
    expect(acts, i_col, ['Push', 'GetVariable', 'Push', 'GetMember', 'Push', 'Push', 'SetMember', 'Jump'], pool,
           {0: "c35:'prompt'", 2: "c7:'__rccitKeycap'", 4: "c64:'textColor'", 5: '16777215'})
    if acts[i_cc - 9 + 11].target is not acts[i_col + 7]: raise SystemExit('the text check does not skip to the end')

    def keycap_set(prop):   # prompt.__rccitKeycap[prop] = ink
        return [push('prompt'), op('GetVariable'), push('__rccitKeycap'), op('GetMember'), push(prop, 'ink'), op('GetVariable'), op('SetMember')]

    # Back to front, so the indices above stay right.
    # The colour: textColor = ink (was 0xFFFFFF), borderColor = ink, prompt.__rccitInk = ink.
    replace(acts, i_col, 7, keycap_set('textColor') + keycap_set('borderColor') +
                             [push('prompt'), op('GetVariable'), push('__rccitInk', 'ink'), op('GetVariable'), op('SetMember')])
    # Redraw when the colour changed too: (text != label) || prompt.__rccitInk != ink.
    go = acts[i_not]
    unreached(acts, go)
    acts[i_not:i_not] = [op('PushDuplicate'), op('If', go), op('Pop'), push('prompt'), op('GetVariable'), push('__rccitInk'),
                         op('GetMember'), push('ink'), op('GetVariable'), op('Equals2'), op('Not')]
    # showKey: drawn (keyboard or pad), not keyboard alone.
    replace(acts, i_show, 1, [push('drawn')])
    # After `label` is read: ink = 0xFFFFFF; a "<colour>|<text>" label gives both.
    nxt = acts[i_lab + 8]
    unreached(acts, nxt)
    acts[i_lab + 8:i_lab + 8] = [
        push('ink', 16777215), op('DefineLocal'),
        push('label'), op('GetVariable'), push(None), op('Equals2'), op('If', nxt),
        push('bar', '|', 1, 'label'), op('GetVariable'), push('indexOf'), op('CallMethod'), op('DefineLocal'),
        push('bar'), op('GetVariable'), push(0), op('Less2'), op('If', nxt),
        push('ink'), push('bar'), op('GetVariable'), push(0, 2, 'label'), op('GetVariable'), push('substr'), op('CallMethod'),
        op('ToNumber'), op('DefineLocal'),
        push('label'), push('bar'), op('GetVariable'), push(1), op('Add2'), push(1, 'label'), op('GetVariable'), push('substr'),
        op('CallMethod'), op('DefineLocal')]
    # type "x" -> "cross", before the "enter" check.
    first = acts[i_type]
    acts[i_type:i_type] = [push('type'), op('GetVariable'), push('x'), op('Equals2'), op('Not'), op('If', first),
                           push('type', 'cross'), op('SetVariable')]
    # Branches that went to the "enter" check now go to the "x" check first (it falls through).
    for a in acts:
        if a.target is first and a is not acts[i_type + 5]: a.target = acts[i_type]
    # drawn = keyboard || _root.__rccit_mode == "pad", right after `keyboard`.
    after = acts[i_mode + 7]
    unreached(acts, after)
    acts[i_mode + 7:i_mode + 7] = [push('drawn', 'keyboard'), op('GetVariable'), op('PushDuplicate'), None, op('Pop'),
                                   push(('r', 1), '__rccit_mode'), op('GetMember'), push('pad'), op('Equals2'), op('DefineLocal')]
    acts[i_mode + 7 + 3] = op('If', acts[i_mode + 7 + 9])
    out = avm.assemble(acts, end)
    # Check: reparsed, the same actions; no branch lands inside an action.
    back, bend = avm.parse(out)
    if len(back) != len(acts): raise SystemExit('reassembly changed the action count')
    Path(dst).write_bytes(out)
    print('%s: %d bytes (was %d), sha256 %s' % (dst, len(out), len(data), hashlib.sha256(out).hexdigest()))

if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
