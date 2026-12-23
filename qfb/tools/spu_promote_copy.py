#!/usr/bin/env python3
"""spu_promote_copy.py -- register-promoted copy of one lifted SPU image (Android build step).

    python -I tools/spu_promote_copy.py <ps3recomp/tools dir> <in spu_recomp.c> <out spu_recomp.c>

The job modules carry promoted twins (<fn>_p, SPU registers in C locals) since tools/lift_spu.ps1 step 5; the
dynamic overlays (tools/lift_dynovl.py) were lifted after that step and never got them, so their code kept every
SPU register in ctx->gpr[] -- with -fno-strict-aliasing each local-store access then stores and reloads them.
This writes ps3recomp/tools/promote_spu_c.py's result for one image to <out> (the shared rac-tod/spu sources stay
as they are). Exit 0: <out> written; 3: nothing to promote (the build keeps the original).

RACiT Android 2026-12-20: the audio synth's overlay dynovl_008A9B80635E2FAA, spu_func_00004980 (its resample/mix
loop): 2136 -> 842 arm64 instructions, 00005288: 771 -> 269.
"""
import os
import sys


def main():
    if len(sys.argv) != 4:
        print(__doc__)
        return 1
    tools, src_path, out_path = sys.argv[1:]
    sys.path.insert(0, tools)
    from promote_spu_c import promote_text  # noqa: E402
    src = open(src_path, encoding='utf-8', newline='').read()
    new, info = promote_text(src)
    if new is None:
        print(f'{os.path.basename(os.path.dirname(src_path))}: {info}')
        return 3
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    tmp = out_path + '.tmp'
    open(tmp, 'w', encoding='utf-8', newline='').write(new)
    os.replace(tmp, out_path)
    print(f'{os.path.basename(os.path.dirname(src_path))}: {info}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
