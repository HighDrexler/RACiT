"""spu_mix_hook.py <spu_recomp.c>: the NEON forms of the sound mixer's loops (racacit_native_mix.h) in front of the lifted, register-promoted
ones of dynovl_008A9B80635E2FAA. In place, idempotent. Exit 0 = hooked (or was), 1 = the file is not as expected (left as it was)."""
import re, sys
MOD = 'dynovl_008A9B80635E2FAA'
MARK = '/* spu_mix_hook: racacit_native_mix.h in func_00004980 / 4C00 / 4CC0 / 5288 (_p) */'
LOOPS = (('00004980', 'racacit_mix_4980(ctx, %s);'), ('00004C00', 'racacit_mix_4c00(ctx);'),
         ('00004CC0', 'racacit_mix_4cc0(ctx);'), ('00005288', 'racacit_mix_5288(ctx);'))
def main():
    p = sys.argv[1]
    s = open(p, encoding='utf-8', newline='').read()
    nl = '\r\n' if '\r\n' in s else '\n'
    L = s.split(nl)
    if MARK in L[:4]:
        return 0
    inc = '#include "spu_helpers.h"'
    if L.count(inc) != 1:
        print('no include line'); return 1
    L.insert(L.index(inc) + 1, '#include "racacit_native_mix.h"')
    for a, call in LOOPS:
        fn = '%s_spu_func_%s_p' % (MOD, a); lift = '%s_spu_lift_%s_p' % (MOD, a)
        head = 'void %s(spu_context* ctx) {' % fn
        if L.count(head) != 1:
            print('no', head); return 1
        i = L.index(head); k = L.index('}', i)
        L[i] = 'static ' + head.replace(fn, lift)
        L[k + 1:k + 1] = [head, '    ' + (call % lift if '%s' in call else call), '    __attribute__((musttail)) return %s(ctx);' % lift, '}']
    L.insert(0, MARK)
    open(p, 'w', encoding='utf-8', newline='').write(nl.join(L))
    return 0
sys.exit(main())
