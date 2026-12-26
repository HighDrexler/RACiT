#!/usr/bin/env python3
"""Hook the plain (not software-pipelined) forms of the hottest lifted SPU loops into their modules (0.2.0.45,
2026-12-06). Run after scripts/android_spu_fast.py and android_spu_fast2.py (or the lifter) rewrite a module.
A module already done (its MARK) is left alone; line endings are kept.

  job_AFA200 (the triangle culler): game/spu/job_AFA200/racacit_native_cull.h -- func_00000120 / func_000003D0 first
    try racacit_cull_120 / racacit_cull_3d0 (RACACIT_NATIVE_CULL=0: off).
  job_B8A980 (CollNarrow): game/spu/job_B8A980/racacit_native_coll.h -- func_00000380 first tries racacit_coll_380
    (RACACIT_NATIVE_COLL=0: off).

  job_B9B580 (the collision job the main thread asks, 2026-12-24): game/spu/job_B9B580/racacit_native_broad.h -- eight
    small functions first try racacit_broad_... (RACACIT_NATIVE_BROAD=0: off).
  job_B68E80 (effects, 2026-12-24): game/spu/job_B68E80/racacit_native_rand.h -- the random numbers, func_0001A518 and
    func_0001AA48, first try racacit_rand_... (RACACIT_NATIVE_RAND=0: off).

  sub_BFD480_04000 (the sound mixer, 2026-12-24): game/spu/sub_BFD480_04000/racacit_native_mix.h -- the lifted loops
    00004980, 00004C00, 00004CC0 and 00005288 get the name ..._lift_..., and a function of the old name runs
    racacit_mix_... (all passes but the last) before them (RACACIT_NATIVE_MIX=0: off).

Each of the first five returns 1 when it did the routine's whole work (local store, r3), and the function then returns as the region's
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
    ('job_B9B580', 'racacit_native_broad.h',
     '/* android_native_cull: racacit_native_broad.h in func_00003E38 / 3F18 / 3FF0 / 4260 / 4650 / 47E0 / 4960 / 5FCC */', [
        ('void job_B9B580_spu_func_%08X(spu_context* SPU_RESTRICT ctx) {' % a,
         '    job_B9B580_spu_region_%08X(ctx, 0x%Xu);' % (region, a) if region else '        ctx->gpr[2] = spu_il(0);',
         '    if (racacit_broad_%x(ctx)) SPU_RET(ctx);   /* android_native_cull */' % a)
        for a, region in ((0x3E38, 0x3E38), (0x3F18, 0x3F18), (0x3FF0, 0x3FF0), (0x4260, 0x4260), (0x4650, 0x4650),
                          (0x47E0, 0x4650), (0x4960, 0x4650), (0x5FCC, 0))
    ]),
    ('job_B68E80', 'racacit_native_rand.h',
     '/* android_native_cull: racacit_native_rand.h in func_0001A518 / 0001AA48 */', [
        ('void job_B68E80_spu_func_%08X(spu_context* SPU_RESTRICT ctx) {' % a,
         '    job_B68E80_spu_region_%08X(ctx, 0x%Xu);' % (a, a),
         '    if (racacit_rand_%x(ctx)) SPU_RET(ctx);   /* android_native_cull */' % a)
        for a in (0x1A518, 0x1AA48)
    ]),
]

# (job, header, mark, [(loop address, call)]): the lifted loop is renamed and called behind the native passes
LOOPS = [
    ('sub_BFD480_04000', 'racacit_native_mix.h',
     '/* android_native_cull: racacit_native_mix.h in func_00004980 / 00004C00 / 00004CC0 / 00005288 */', [
        ('00004980', 'racacit_mix_4980(ctx, %s);'), ('00004C00', 'racacit_mix_4c00(ctx);'),
        ('00004CC0', 'racacit_mix_4cc0(ctx);'), ('00005288', 'racacit_mix_5288(ctx);'),
    ]),
]

def hook_loops(job, header, mark, loops, check):
    src = os.path.join(SPU, job, 'spu_recomp.c')
    data = open(src, 'rb').read().decode('utf-8')
    nl = '\r\n' if '\r\n' in data else '\n'
    lines = data.split(nl)
    if any(l == mark for l in lines[:8]):
        print('already done: %s' % src)
        return
    if INCLUDE_AFTER not in lines:
        sys.exit('no %r line in %s' % (INCLUDE_AFTER, src))
    lines.insert(lines.index(INCLUDE_AFTER) + 1, '#include "%s"' % header)
    for addr, call in loops:
        fn, lift = '%s_spu_func_%s' % (job, addr), '%s_spu_lift_%s' % (job, addr)
        head = 'void %s(spu_context* SPU_RESTRICT ctx) {' % fn
        if lines.count(head) != 1:
            sys.exit('no %r in %s' % (head, src))
        j = lines.index(head)
        k = lines.index('}', j)
        if any(fn + '(' in l for l in lines[j + 1:k]):
            sys.exit('%s calls itself' % fn)
        lines[j] = 'static ' + head.replace(fn, lift)
        lines[k + 1:k + 1] = [head, '    ' + (call % lift if '%s' in call else call) + '   /* android_native_cull */',
                              '    __attribute__((musttail)) return %s(ctx);' % lift, '}']
    lines.insert(0, mark)
    if check:
        print('would hook %s' % src)
        return
    open(src, 'wb').write(nl.join(lines).encode('utf-8'))
    print('hooked %s' % src)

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
    for job, header, mark, loops in LOOPS:
        hook_loops(job, header, mark, loops, check)
    return 0

if __name__ == '__main__':
    sys.exit(main())
