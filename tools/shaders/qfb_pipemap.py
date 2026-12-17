#!/usr/bin/env python3
"""qfb_pipemap.py - Quest for Booty's pipeline maps (rsx_pipemap.inc): carry a map recorded with one release to the other.

A map is numbers only (see merge_cache.py): for every pipeline, where its vertex and fragment programs are in the EBOOT's
data segment, hashes that verify them, and the decompilers' other inputs. QfB's two releases (NPUA80145 USA,
BCES00301 Europe) hold the same programs a few bytes apart, so a map recorded with one release is made usable with the
other by finding each program in the other EBOOT. Each found program is checked by the same hashes the game checks
(the FNV of the vertex program's microcode, the fragment program's structural hash); a record whose programs are not
both found is left out.

Usage:
  python -I qfb_pipemap.py translate IN.bin FROM_EBOOT.elf TO_EBOOT.elf OUT.bin
  python -I qfb_pipemap.py info MAP.bin [EBOOT.elf]       counts; with an EBOOT: how many records it resolves

The EBOOT.elf files are the decrypted ones RPCS3 makes (USRDIR\\EBOOT.elf). They are only read.
"""
import struct
import sys

HDR = struct.Struct("<IIIIIIQ")
MAGIC = 0x50414D50
FNV0, FNVP = 1469598103934665603, 1099511628211
M64 = (1 << 64) - 1
# map_rec: key, vp_fnv, fp_struct, vs_text, ps_text (u64); vp_addr, vp_instrs, fp_addr, fp_size (u32) ...
REC_HEAD = struct.Struct("<QQQQQIIII")
OFF_VP_ADDR, OFF_FP_ADDR = 40, 48


def fnv(data, h=FNV0):
    for b in data:
        h = ((h ^ b) * FNVP) & M64
    return h


def load_map(path):
    b = open(path, "rb").read()
    magic, ver, sz_rec, sz_rs, sz_layout, keyrev, _ = HDR.unpack_from(b, 0)
    if magic != MAGIC:
        sys.exit("%s: not a pipeline map" % path)
    recs = [bytearray(b[o:o + sz_rec]) for o in range(HDR.size, len(b) - sz_rec + 1, sz_rec)]
    return b[:HDR.size], recs


class Eboot:
    """The file-backed data segment of a PS3 ELF (PT_LOAD with the write flag): guest address <-> bytes."""

    def __init__(self, path):
        self.b = open(path, "rb").read()
        phoff = struct.unpack_from(">Q", self.b, 0x20)[0]
        phentsize, phnum = struct.unpack_from(">HH", self.b, 0x36)
        self.segs = []
        for i in range(phnum):
            t, fl, off, va, _, fsz, _, _ = struct.unpack_from(">IIQQQQQQ", self.b, phoff + i * phentsize)
            if t == 1 and fsz and (fl & 2):
                self.segs.append((va, off, fsz))
        if not self.segs:
            sys.exit("%s: no writable segment" % path)

    def read(self, va, n):
        for sva, off, fsz in self.segs:
            if sva <= va and va + n <= sva + fsz:
                return self.b[off + va - sva: off + va - sva + n]
        return None

    def find_all(self, pat):
        for sva, off, fsz in self.segs:
            k = self.b.find(pat, off, off + fsz)
            while k >= 0:
                yield sva + k - off
                k = self.b.find(pat, k + 1, off + fsz)


# The fragment program's structural hash (rsx_fp_decompiler.c rsx_fp_structural_hash): its instructions, not the inline
# constants the game patches per draw, then the instruction and constant counts.
def fp_word(b, o):
    be = int.from_bytes(b[o:o + 4], "big")
    return ((be << 16) | (be >> 16)) & 0xFFFFFFFF


def fp_struct(ucode, max_bytes):
    h = fnv(struct.pack("<I", 0x31535046))
    off = ni = nc = 0
    while off + 16 <= max_bytes:
        w0, w1, w2, w3 = (fp_word(ucode, off + 4 * k) for k in range(4))
        h = fnv(ucode[off:off + 16], h)
        ni += 1
        off += 16
        if (w1 & 3) == 2 or (w2 & 3) == 2 or (w3 & 3) == 2:
            if off + 16 > max_bytes or nc >= 256:
                return 0
            nc += 1
            off += 16
        if w0 & 1:
            return fnv(struct.pack("<I", nc), fnv(struct.pack("<I", ni), h))
    return 0


def vp_fnv_guest(guest):
    """the engine hashes the vertex program as host-order words; the EBOOT holds big-endian ones"""
    host = b"".join(guest[i:i + 4][::-1] for i in range(0, len(guest), 4))
    return fnv(host)


def check(eb, rec):
    key, vfnv, fps, _, _, vaddr, vinstrs, faddr, fsize = REC_HEAD.unpack_from(rec, 0)
    v = eb.read(vaddr, vinstrs * 16)
    f = eb.read(faddr, fsize)
    return v is not None and f is not None and vp_fnv_guest(v) == vfnv and fp_struct(f, fsize) == fps


def nearest(cands, want):
    return min(cands, key=lambda a: abs(a - want)) if cands else None


def translate(inp, src_path, dst_path, out):
    hdr, recs = load_map(inp)
    src, dst = Eboot(src_path), Eboot(dst_path)
    deltas = {}
    kept, bad_src, lost = [], 0, 0
    memo = {}
    for rec in recs:
        key, vfnv, fps, _, _, vaddr, vinstrs, faddr, fsize = REC_HEAD.unpack_from(rec, 0)
        if not check(src, rec):
            bad_src += 1
            continue
        new = []
        for addr, n, kind in ((vaddr, vinstrs * 16, "vp"), (faddr, fsize, "fp")):
            if (kind, addr) in memo:
                new.append(memo[(kind, addr)])
                continue
            body = src.read(addr, n)
            cands = [a for a in dst.find_all(body[:16])
                     if (dst.read(a, n) == body if kind == "vp" else fp_struct(dst.read(a, n) or b"", n) == fps)]
            d = sorted(deltas.items(), key=lambda kv: -kv[1])
            hit = nearest(cands, addr + (d[0][0] if d else 0))
            memo[(kind, addr)] = hit
            if hit is not None:
                deltas[hit - addr] = deltas.get(hit - addr, 0) + 1
            new.append(hit)
        if None in new:
            lost += 1
            continue
        r = bytearray(rec)
        struct.pack_into("<I", r, OFF_VP_ADDR, new[0])
        struct.pack_into("<I", r, OFF_FP_ADDR, new[1])
        if not check(dst, r):
            lost += 1
            continue
        kept.append(bytes(r))
    with open(out, "wb") as f:
        f.write(hdr)
        f.writelines(kept)
    print("%s: %d records; %d written to %s, %d not found in the target EBOOT, %d did not verify in the source EBOOT"
          % (inp, len(recs), len(kept), out, lost, bad_src))
    print("address shifts (target - source):", ", ".join("%+d x%d" % kv for kv in sorted(deltas.items(), key=lambda kv: -kv[1])[:6]))


def info(path, eboot=None):
    hdr, recs = load_map(path)
    magic, ver, sz_rec, sz_rs, sz_layout, keyrev, _ = HDR.unpack(hdr)
    keys = {bytes(r[:8]) for r in recs}
    vps = {REC_HEAD.unpack_from(r, 0)[5] for r in recs}
    fps = {REC_HEAD.unpack_from(r, 0)[7] for r in recs}
    print("%s: version %d, record %d bytes (render state %d, layout %d), %d records, %d keys, %d vertex / %d fragment programs"
          % (path, ver, sz_rec, sz_rs, sz_layout, len(recs), len(keys), len(vps), len(fps)))
    if eboot:
        eb = Eboot(eboot)
        ok = sum(1 for r in recs if check(eb, r))
        print("  %d of %d resolve in %s" % (ok, len(recs), eboot))


if __name__ == "__main__":
    a = sys.argv[1:]
    if len(a) == 5 and a[0] == "translate":
        translate(*a[1:])
    elif a and a[0] == "info" and len(a) in (2, 3):
        info(*a[1:])
    else:
        sys.exit(__doc__)
