#!/usr/bin/env python3
"""RACiT Android 0.3.44: the Mersenne Twister seeding loop of the visibility / particle job, run natively.

    mt[i] = 0x6C078965 * (mt[i-1] ^ (mt[i-1] >> 30)) + i,  i = 1..623

Quest for Booty's job 358025504b44 (LS 0xFEFC / 0xFF00, one hop a pass) seeds ~33 times a frame = ~20,000 passes at ~117 instructions; Tools of
Destruction's twin 3955ee1a511d (LS 0xFFA8) has the same loop in one function. The generated call does every pass but the last on the local store and
leaves the two counters at the last index; the lifted code then runs the last pass, so every register it leaves is the one it always left. Anything
unexpected in the registers (index, limit, base) = the lifted loop runs whole. Only these two exact loop bodies are touched, in the `_p` functions;
off while SPU_PROMOTE_CHECK compares the twins.
Usage: spu_mt_seed.py <spu_recomp.c> [...] (in place; prints the count per file). Idempotent."""
import re, sys

HELPER = r'''
/* ---- RACiT Android 0.3.44: tools/spu_mt_seed.py ---- */
static __attribute__((noinline)) void spu_mt_seed_run(spu_context* ctx, int rb, int ri, int rm, int rk, int rl) {
    const uint32_t base = ctx->gpr[rb]._u32[0], i0 = ctx->gpr[ri]._u32[0], last = ctx->gpr[rl]._u32[0], mul = ctx->gpr[rm]._u32[0];
    if (i0 != ctx->gpr[rk]._u32[0] || i0 < 1u || last > 623u || i0 >= last || (base & 15u) || base > SPU_LS_SIZE - 4u * 624u) return;
    uint8_t* p = ctx->ls + base + 4u * i0;
    uint32_t x; memcpy(&x, p - 4, 4); x = __builtin_bswap32(x);
    for (uint32_t i = i0; i < last; i++, p += 4) {
        x = mul * (x ^ (x >> 30)) + i;
        const uint32_t be = __builtin_bswap32(x); memcpy(p, &be, 4);
    }
    const uint32_t n = last - i0;
    for (int k = 0; k < 4; k++) ctx->gpr[ri]._u32[k] = ctx->gpr[rk]._u32[k] = ctx->gpr[rk]._u32[k] + n;     /* each pass: ri = rk + 1, rk = ri */
}
'''
CALL = '    if (__builtin_expect(!g_spu_pcheck && ctx->gpr[%d]._u32[0] != ctx->gpr[%d]._u32[0], 0)) spu_mt_seed_run(ctx, %d, %d, %d, %d, %d);   /* spu_mt_seed.py */\n'

# Quest for Booty: r11 / r13 the index, r10 the table, r12 the multiplier, r14 the last index
QFB_HEAD = '    r17 = spu_shli(r11, 2);\n'
QFB_BODY = '''    r27 = spu_il(-4);
    r26 = spu_a(r17, r10);
    r19 = spu_ls_rd(ls, r17._u32[0] + r10._u32[0]);
    r7 = spu_cwx(r17, r10);
    r25 = spu_ai(r26, -4);
    r24 = spu_ls_rd(ls, r26._u32[0] + r27._u32[0]);
    r80 = spu_rotqby(r24, r25);
    r81 = spu_rotmi(r80, -30);
    r23 = spu_xor(r80, r81);
    r86 = spu_mpyh(r23, r12);
    r83 = spu_mpyh(r12, r23);
    r84 = spu_mpyu(r23, r12);
    r22 = spu_a(r86, r83);
    r21 = spu_a(r22, r84);
    r20 = spu_a(r21, r11);
    r11 = spu_ai(r13, 1);
    r18 = spu_shufb(r20, r19, r7);
    r16 = spu_cgt(r11, r14);
    r13 = spu_shlqbyi(r11, 0);
    spu_ls_wr(ls, r17._u32[0] + r10._u32[0], r18);
    if (r16._u32[0] == 0) {
'''
# Tools of Destruction: r12 / r13 the index, r11 the table, r14 the multiplier, r15 the last index (it also writes the new word back a second time)
TOD_BODY = '''    r22 = spu_shli(r12, 2);
    r31 = spu_il(-4);
    r18 = spu_shli(r13, 2);
    r88 = spu_a(r22, r11);
    r86 = spu_ls_rd(ls, r22._u32[0] + r11._u32[0]);
    r23 = spu_cwx(r22, r11);
    r87 = spu_ai(r88, -4);
    r30 = spu_ls_rd(ls, r88._u32[0] + r31._u32[0]);
    r21 = spu_a(r18, r11);
    r10 = spu_cwx(r18, r11);
    r28 = spu_rotqby(r30, r87);
    r29 = spu_rotmi(r28, -30);
    r27 = spu_xor(r28, r29);
    r25 = spu_mpyh(r27, r14);
    r26 = spu_mpyh(r14, r27);
    r24 = spu_mpyu(r27, r14);
    r81 = spu_a(r25, r26);
    r80 = spu_a(r81, r24);
    r83 = spu_a(r80, r12);
    r12 = spu_ai(r13, 1);
    r84 = spu_shufb(r83, r86, r23);
    r17 = spu_cgt(r12, r15);
    r13 = spu_shlqbyi(r12, 0);
    spu_ls_wr(ls, r22._u32[0] + r11._u32[0], r84);
    r20 = spu_ls_rd(ls, r18._u32[0] + r11._u32[0]);
    r19 = spu_rotqby(r20, r21);
    r9 = spu_shufb(r19, r20, r10);
    spu_ls_wr(ls, r18._u32[0] + r11._u32[0], r9);
    if (r17._u32[0] == 0) { SPU_LOOP_BARRIER(); goto loc_'''
FN = re.compile(r'(?m)^void (\w+_p)\(spu_context\* ctx\) \{\n(.*?)^\}\n', re.S)
LS = '    uint8_t* const ls = ctx->ls; (void)ls;\n'


def convert(t):
    fns = {m[1]: m for m in FN.finditer(t)}
    ins = []                                    # (offset in t, text)
    for name, m in fns.items():
        b = m[2]
        if LS not in b:
            continue
        at = m.start(2) + b.index(LS) + len(LS)
        if QFB_BODY in b and '_func_' in name:
            # the pass hops back to its head function: that one gets the call
            back = re.findall(r'ctx->pc = 0x\w+; g_spu_trampoline_fn = (\w+); return;', b[b.index(QFB_BODY):])
            h = fns.get(back[0]) if back else None
            if not h or QFB_HEAD not in h[2] or LS not in h[2] or not re.search(r'g_spu_trampoline_fn = %s;' % re.escape(name), h[2]):
                continue
            ins.append((h.start(2) + h[2].index(LS) + len(LS), CALL % (11, 14, 10, 11, 12, 13, 14)))
        elif re.search(r'(?m)^(loc_\w+):\n' + re.escape(TOD_BODY) + r'(?=\w)', b):
            lab = re.search(r'(?m)^(loc_\w+):\n' + re.escape(TOD_BODY) + r'(\w+); \}', b)
            if not lab or 'loc_' + lab[2] != lab[1]:
                continue
            ins.append((at, CALL % (12, 15, 11, 12, 14, 13, 15)))
    if not ins:
        return t, 0
    for off, s in sorted(ins, reverse=True):
        t = t[:off] + s + t[off:]
    k = '#include "spu_helpers.h"\n'
    assert t.count(k) == 1
    return t.replace(k, k + HELPER), len(ins)


for path in sys.argv[1:]:
    with open(path, 'rb') as f:
        s = f.read().decode('latin1')
    cr = '\r\n' in s
    if 'spu_mt_seed_run' in s:
        print(f"0 {path} (already done)")
        continue
    t, n = convert(s.replace('\r\n', '\n'))
    if n:
        with open(path, 'wb') as f:
            f.write((t.replace('\n', '\r\n') if cr else t).encode('latin1'))
    print(f"{n} {path}")
