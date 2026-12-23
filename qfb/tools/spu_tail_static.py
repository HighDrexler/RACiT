#!/usr/bin/env python3
"""spu_tail_static.py -- static hops of one lifted SPU image as guarded tail calls (Android build step).

    python -I tools/spu_tail_static.py <in spu_recomp.c> <out spu_recomp.c>

A lifted function that jumps into another one (a loop split at a branch target, a shared exit) leaves through the trampoline:
    { ctx->pc = 0x4B80; g_spu_trampoline_fn = FN; return; }
back to the nearest drain loop, which calls FN: a return, a load, an indirect call the branch predictor has to guess, per hop.
SPU_TAIL (ps3recomp/runtime/spu/spu_context.h) jumps to FN directly unless a hook is armed or an interrupt is pending.
Only static targets: an indirect branch still goes through the drain loop, which knows its return address. A target of LS 0 stays
(the drain loop ends a job there). SPU_TAIL=0 (qfb.ini / tod.ini) = the trampoline at run time.
Exit 0: <out> written; 3: no static hop in this image (the build keeps the input)."""
import os
import re
import sys

RX = re.compile(r'ctx->pc = (0x[0-9A-Fa-f]+u?); g_spu_trampoline_fn = ([A-Za-z_][A-Za-z0-9_]*); return;')


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 1
    src = open(sys.argv[1], encoding='latin1', newline='').read()
    n = 0

    def sub(m):
        nonlocal n
        if int(m.group(1).rstrip('uU'), 16) == 0 or m.group(2) == 'spu_indirect_branch':
            return m.group(0)
        n += 1
        return 'SPU_TAIL(ctx, %s, %s);' % (m.group(1), m.group(2))

    out = RX.sub(sub, src)
    name = os.path.basename(os.path.dirname(sys.argv[1]))
    if not n:
        print(f'{name}: no static hop')
        return 3
    os.makedirs(os.path.dirname(sys.argv[2]), exist_ok=True)
    tmp = sys.argv[2] + '.tmp'
    open(tmp, 'w', encoding='latin1', newline='').write(out)
    os.replace(tmp, sys.argv[2])
    print(f'{name}: {n} static hops')
    return 0


if __name__ == '__main__':
    sys.exit(main())
