#!/usr/bin/env python3
"""RACiT Android 0.3.9: rewrite countdown-only SPU delay loops in lifted SPU C (spu_recomp.c).

    loc_X:
        rN = spu_ai(rN, -1);
        if (rN._u32[0] != 0) { SPU_LOOP_BARRIER(); goto loc_X; }

becomes the same loop whose taken branch, when spu_delay_elide() says so, computes the end state instead of the rounds
(every lane minus the preferred slot's remaining count). spu_lifter.py emits this form itself for new lifts.
Usage: spu_delay_elide.py <file.c> [...] (in place; prints the count per file). Idempotent."""
import re, sys

PAT = re.compile(r'(?m)^(?P<lab>loc_[0-9A-Fa-f]+):(?P<nl>\r?\n)(?P<i1>[ \t]+)(?P<r>r\d+) = spu_ai\((?P=r), -1\);(?P=nl)'
                 r'(?P<i2>[ \t]+)if \((?P=r)\._u32\[0\] != 0\) \{ SPU_LOOP_BARRIER\(\); goto (?P=lab); \}')

def rewrite(m):
    r = m['r']
    return (f"{m['lab']}:{m['nl']}{m['i1']}{r} = spu_ai({r}, -1);{m['nl']}{m['i2']}if ({r}._u32[0] != 0) {{ "
            f"if (spu_delay_elide()) {{ const uint32_t _dn = {r}._u32[0]; {r}._u32[0] = 0; {r}._u32[1] -= _dn; "
            f"{r}._u32[2] -= _dn; {r}._u32[3] -= _dn; }} else {{ SPU_LOOP_BARRIER(); goto {m['lab']}; }} }}")

for path in sys.argv[1:]:
    with open(path, 'rb') as f:
        s = f.read().decode('utf-8')
    t, n = PAT.subn(rewrite, s)
    if n:
        with open(path, 'wb') as f:
            f.write(t.encode('utf-8'))
    print(f"{n} {path}")
