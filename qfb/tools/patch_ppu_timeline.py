#!/usr/bin/env python3
"""Post-lift patch: TOD_TIMELINE hooks in the lifted PPU code (idempotent; ~no cost when g_tl_on == 0).

 - TlScope guard (B/E span with r3 / lr / r4 at entry) at the top of the wait-type guest functions
 - func_005AC4F8 (poll-loop backoff): tl_ppu_backoff(lr) coalesces the ~100k calls/frame into wait spans
 - func_007E5AA8 (poll of a job group counter): tl_ppu_poll(r3) remembers the group pointer
Usage: patch_ppu_timeline.py recompiled/ppu_recomp_*.cpp   (only files that define a target are touched)
"""
import re, sys
SCOPE = [0x4A3290,0x4A2B78,0x4A34E0,0x4A4078,0x4A3E50,0x4A5508,0x63E170,0x63DF68,0x63DE58,
         0x535118,0x48DBD8,0x615270,0x501BD8,0x5057B0,
         0x51FE30,0x51FDC0,0x5F0FF8,0x5F0340,0x5CDD48,0x557EC0,0x2F8B18]
HDR = ('extern "C" volatile int g_tl_on; extern "C" void tl_ppu_ev(int, uint32_t, uint64_t, uint64_t, uint32_t);\n'
       'extern "C" void tl_ppu_backoff(uint64_t, uint32_t); extern "C" void tl_ppu_poll(uint64_t);\n'
       'struct TlScope { uint32_t fn; uint32_t tid; uint8_t on;\n'
       '  inline TlScope(uint32_t f, ppu_context* c) : fn(f), tid((uint32_t)c->thread_id), on((uint8_t)g_tl_on) { if (on) tl_ppu_ev(0, f, c->gpr[3], (c->lr & 0xFFFFFFFFull) | ((uint64_t)(uint32_t)c->gpr[4] << 32), tid); }\n'
       '  inline ~TlScope() { if (on) tl_ppu_ev(1, fn, 0, 0, tid); } };\n')
for p in sys.argv[1:]:
    s = open(p, encoding='latin1', newline='').read()
    if 'TlScope' in s:
        print(p, 'already patched'); continue
    nl = '\r\n' if '\r\n' in s else '\n'
    n = 0
    def hit(addr, extra):
        global s, n
        d = 'void func_%08X(ppu_context* ctx) {' % addr
        i = s.find(d + nl)
        if i < 0: return
        j = i + len(d) + len(nl)
        s = s[:j] + '        ' + extra + nl + s[j:]; n += 1
    for a in SCOPE: hit(a, 'TlScope _tl(0x%X, ctx);' % a)
    hit(0x5AC4F8, 'if (g_tl_on) tl_ppu_backoff(ctx->lr, (uint32_t)ctx->thread_id);')
    hit(0x7E5AA8, 'if (g_tl_on) tl_ppu_poll(ctx->gpr[3]);')
    if n:
        k = s.index('#include "ppu_recomp.h"') + len('#include "ppu_recomp.h"')
        s = s[:k] + nl + HDR.replace('\n', nl).rstrip(nl) + s[k:]
        open(p, 'w', encoding='latin1', newline='').write(s)
    print(p, 'patched', n, 'functions')
