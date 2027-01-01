"""mix_hook.py [spu_recomp.c]: the NEON forms of the sound mixer's loops (racacit_native_mix.h) in front of the lifted ones of
spu_0001_at_00D13000. In place, idempotent; run it again after a new lift (after the other passes)."""
import os, sys
MOD = 'spu_0001_at_00D13000'
MARK = '/* mix_hook: racacit_native_mix.h in func_00004980 / 4C00 / 4CC0 / 5288 */'
LOOPS = (('00004980', 'racacit_mix_4980(ctx, %s);'), ('00004C00', 'racacit_mix_4c00(ctx);'),
         ('00004CC0', 'racacit_mix_4cc0(ctx);'), ('00005288', 'racacit_mix_5288(ctx);'))
def main():
    p = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'game', 'spu', MOD, 'spu_recomp.c')
    s = open(p, 'rb').read().decode('utf-8')
    nl = '\r\n' if '\r\n' in s else '\n'
    L = s.split(nl)
    if MARK in L[:8]:
        print('already done'); return 0
    L.insert(L.index('#include "spu_helpers.h"') + 1, '#include "racacit_native_mix.h"')
    for a, call in LOOPS:
        fn, lift = '%s_spu_func_%s' % (MOD, a), '%s_spu_lift_%s' % (MOD, a)
        head = 'void %s(spu_context* SPU_RESTRICT ctx) {' % fn
        if L.count(head) != 1:
            sys.exit('no ' + head)
        i = L.index(head); k = L.index('}', i)
        if any(fn + '(' in l for l in L[i + 1:k]):
            sys.exit(fn + ' calls itself')
        L[i] = 'static ' + head.replace(fn, lift)
        L[k + 1:k + 1] = [head, '    ' + (call % lift if '%s' in call else call), '    __attribute__((musttail)) return %s(ctx);' % lift, '}']
    L.insert(0, MARK)
    open(p, 'wb').write(nl.join(L).encode('utf-8'))
    print('hooked', p); return 0
sys.exit(main())
