"""Cut the TOC-switch linker stubs out of Quest for Booty's function list.

The EBOOT holds 2,349 seven-instruction stubs
    std r2,0x28(r1); addis r2,r2,X; addi r2,r2,Y; lis r11,..; addi r11,r11,..; mtctr r11; bctr
that ppu_loader does not list as functions. The lifter turns every stub it
finds into a function that runs to the end of the surrounding range, so about
3,600 functions of ~6,000 lines each are lifted for nothing. This writes a
functions.json where each range that holds stubs stops at its first stub and
every stub is a function of its own (start, start+0x1C).

usage: python -I tools/qfb_split_stubs.py <EBOOT.ELF> <functions.json in> <functions.json out>
"""
import json
import struct
import sys


def load_segments(path):
    data = open(path, "rb").read()
    assert data[:4] == b"\x7fELF" and data[4] == 2 and data[5] == 2
    phoff = struct.unpack_from(">Q", data, 0x20)[0]
    phentsize, phnum = struct.unpack_from(">HH", data, 0x36)
    segs = []
    for i in range(phnum):
        o = phoff + i * phentsize
        p_type, p_flags, p_offset, p_vaddr, _p_paddr, p_filesz = struct.unpack_from(">IIQQQQ", data, o)
        if p_type == 1 and p_filesz and (p_flags & 1):
            segs.append((p_vaddr, data[p_offset:p_offset + p_filesz]))
    return segs


def is_stub(w):
    # w: 7 big-endian words
    return (w[0] == 0xF8410028                      # std r2,0x28(r1)
            and (w[1] >> 16) == 0x3C42              # addis r2,r2,X
            and (w[2] >> 16) == 0x3842              # addi r2,r2,Y
            and (w[3] >> 16) == 0x3D60              # lis r11,..
            and (w[4] >> 16) == 0x396B              # addi r11,r11,..
            and w[5] == 0x7D6903A6                  # mtctr r11
            and w[6] == 0x4E800420)                 # bctr


def main():
    elf, fin, fout = sys.argv[1:4]
    stubs = []
    for base, blob in load_segments(elf):
        n = len(blob) // 4
        words = struct.unpack(">%dI" % n, blob[:n * 4])
        for k in range(n - 6):
            if words[k] == 0xF8410028 and is_stub(words[k:k + 7]):
                stubs.append(base + k * 4)
    stubs.sort()
    funcs = json.load(open(fin))
    starts = {int(e["start"], 16) for e in funcs}
    cut = 0
    out = []
    import bisect
    for e in funcs:
        s, t = int(e["start"], 16), int(e["end"], 16)
        i = bisect.bisect_left(stubs, s)
        if i < len(stubs) and stubs[i] < t:
            first = stubs[i]
            if first == s:
                # The range itself starts with a stub: keep only the stub.
                e = dict(e, end=hex(s + 0x1C))
            else:
                e = dict(e, end=hex(first))
            cut += 1
        out.append(e)
    added = 0
    for a in stubs:
        if a in starts:
            continue
        out.append({"start": hex(a), "end": hex(a + 0x1C)})
        added += 1
    out.sort(key=lambda e: int(e["start"], 16))
    json.dump(out, open(fout, "w"), indent=1)
    print("stubs %d (0x%X..0x%X), ranges cut %d, stub functions added %d, total %d"
          % (len(stubs), stubs[0], stubs[-1], cut, added, len(out)))


if __name__ == "__main__":
    main()
