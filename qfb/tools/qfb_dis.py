"""Disassemble PPU code from an EBOOT.ELF (capstone, big-endian PPC64).

    python -I tools/qfb_dis.py <EBOOT.ELF> 0xSTART [n_words=64]

Prints address, word and the instruction; bl/b targets are absolute. Read only.
"""
import struct, sys
from capstone import Cs, CS_ARCH_PPC, CS_MODE_64, CS_MODE_BIG_ENDIAN


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    d = open(sys.argv[1], "rb").read()
    va = int(sys.argv[2], 16)
    n = int(sys.argv[3], 0) if len(sys.argv) > 3 else 64
    phoff = struct.unpack_from(">Q", d, 0x20)[0]
    pe, pn = struct.unpack_from(">HH", d, 0x36)
    off = None
    for i in range(pn):
        t, fl, o, sva, pa, fs, ms, al = struct.unpack_from(">IIQQQQQQ", d, phoff + i * pe)
        if t == 1 and fs and sva <= va < sva + fs:
            off = o + va - sva
    if off is None:
        sys.exit("0x%X not file-backed" % va)
    md = Cs(CS_ARCH_PPC, CS_MODE_64 | CS_MODE_BIG_ENDIAN)
    code = d[off:off + 4 * n]
    for k in range(n):
        w = struct.unpack_from(">I", code, 4 * k)[0]
        a = va + 4 * k
        ins = list(md.disasm(code[4 * k:4 * k + 4], a))
        txt = "%s %s" % (ins[0].mnemonic, ins[0].op_str) if ins else ".long 0x%08X" % w
        print("%08X  %08X  %s" % (a, w, txt))


if __name__ == "__main__":
    main()
