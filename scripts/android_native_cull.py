#!/usr/bin/env python3
"""Hook the plain (not software-pipelined) forms of the hottest lifted SPU loops into their modules (0.2.0.45,
2026-12-06). Run after scripts/android_spu_fast.py and android_spu_fast2.py (or the lifter) rewrite a module.
A module already done (its MARK) is left alone; line endings are kept.

  job_AFA200 (the triangle culler): game/spu/job_AFA200/racacit_native_cull.h -- func_00000120 / func_000003D0 first
    try racacit_cull_120 / racacit_cull_3d0 (RACACIT_NATIVE_CULL=0: off).
  job_B8A980 (CollNarrow): game/spu/job_B8A980/racacit_native_coll.h -- func_00000380 first tries racacit_coll_380
    (RACACIT_NATIVE_COLL=0: off).

Each returns 1 when it did the routine's whole work (local store, r3), and the function then returns as the region's
SPU_RET does; otherwise (ranges that overlap or wrap, interrupts on, the switch off) the lifted region runs.

--check: report what would change, write nothing."""
import os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SPU = os.path.join(os.path.dirname(HERE), 'game', 'spu')
INCLUDE_AFTER = '#include "spu_helpers.h"'
MODULES = [
    ('job_AFA200', 'racacit_native_cull.h',
     '/* android_native_cull: racacit_native_cull.h in func_00000120 / func_000003D0 */', [
        ('void job_AFA200_spu_func_00000120(spu_context* SPU_RESTRICT ctx) {',
         '    job_AFA200_spu_region_00000120(ctx, 0x120u);',
         '    if (racacit_cull_120(ctx)) SPU_RET(ctx);   /* android_native_cull */'),
        ('void job_AFA200_spu_func_000003D0(spu_context* SPU_RESTRICT ctx) {',
         '    job_AFA200_spu_region_000003D0(ctx, 0x3D0u);',
         '    if (racacit_cull_3d0(ctx)) SPU_RET(ctx);   /* android_native_cull */'),
    ]),
    ('job_B8A980', 'racacit_native_coll.h',
     '/* android_native_cull: racacit_native_coll.h in func_00000380 */', [
        ('void job_B8A980_spu_func_00000380(spu_context* SPU_RESTRICT ctx) {',
         '    job_B8A980_spu_region_00000380(ctx, 0x380u);',
         '    if (racacit_coll_380(ctx)) SPU_RET(ctx);   /* android_native_cull */'),
    ]),
]

def hook(job, header, mark, hooks, check):
    src = os.path.join(SPU, job, 'spu_recomp.c')
    data = open(src, 'rb').read().decode('utf-8')
    nl = '\r\n' if '\r\n' in data else '\n'
    lines = data.split(nl)
    if any(l == mark for l in lines[:8]):
        print('already done: %s' % src)
        return
    try:
        i = lines.index(INCLUDE_AFTER)
    except ValueError:
        sys.exit('no %r line in %s' % (INCLUDE_AFTER, src))
    lines.insert(i + 1, '#include "%s"' % header)
    for head, body, line in hooks:
        try:
            j = lines.index(head)
        except ValueError:
            sys.exit('no %r in %s' % (head, src))
        if lines[j + 1] != body:
            sys.exit('unexpected body after %r: %r' % (head, lines[j + 1]))
        lines.insert(j + 1, line)
    lines.insert(0, mark)
    if check:
        print('would hook %s' % src)
        return
    open(src, 'wb').write(nl.join(lines).encode('utf-8'))
    print('hooked %s' % src)

def main():
    check = '--check' in sys.argv
    for job, header, mark, hooks in MODULES:
        hook(job, header, mark, hooks, check)
    return 0

if __name__ == '__main__':
    sys.exit(main())
