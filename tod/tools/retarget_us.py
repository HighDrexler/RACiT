#!/usr/bin/env python3
"""retarget_us.py -- move the port's guest code addresses from the European EBOOT (BCES00052 1.00)
to the US disc (BCUS98127, disc v02.00, EBOOT APP_VER 01.00).

How the two EBOOTs relate (measured on the decrypted US ELF, see:
  * Same ELF size (10,923,400 bytes), same segments, same section layout from 0x840000 up:
    every data / bss / TOC / OPD *address* is the same. The OPD table (0x859408, 23,910 entries),
    the TOCs (0x88FF38 / 0x89FF20 / 0x8AFE5C), the SPU images in the data segment and the globals
    the port reads (0x8A73F8 4/3, 0x8A73FC 16/9, 0x8AA558 1/75, 0x10731D00 ...) are where PAL has them.
  * Only the code (.text) moved: a few functions are longer on the US disc, so everything after
    them sits a little higher. The shift is piecewise constant (US = PAL + shift):

        PAL range                 shift    checked with
        0x010000 .. 0x026BD0      +0x000   0x26BC0/0x26BD0 read/write [toc-0x7914]+0x114D3 (sixaxis byte)
        0x0274F8 .. 0x38FD38      +0x030   Lua native tables (is_rumble_on, get_current_level ...),
                                           callers of the limiter stub 0x251D68 (0x38F618, 0x38FD38)
        0x396CD0 .. 0x3B7AA8      +0x230   limiter callers 0x396CD0/0x3982B0/0x398C00, frontend natives
                                           0x39CA10 / 0x39D400 (OPD 0x871228 / 0x8712A0)
        0x3B8998 .. 0x59E3D8      +0x258   decrypter: bl at 0x3B95B8 -> func_003B7AA8 (+0x230 side),
                                           Lua setjmp/longjmp stubs 0x59E3D8 / 0x59DBB8
        0x5A6E28 .. 0x5AC298      +0x260   pad update bl cellPadGetData stub, delay loop, backoff
        0x5AD700 .. end           +0x280   import stubs (.sceStub.text), Lua rawrunprotected/throw,
                                           longjmp; the R-X segment ends 0x280 later (0x83C648)

    Between those ranges (0x26BD0..0x274F8, 0x38FD38..0x396CD0, 0x3B7AA8..0x3B8998 exclusive of
    func_003B7AA8's start, 0x59E3D8..0x5A6E28, 0x5AC298..0x5AD700) lie the functions that changed
    size; an address there has no rule and the script refuses it.

What it rewrites (in place, in the files listed below): func_XXXXXXXX names of PPU functions,
0x literals listed in ADDRS (function starts, return addresses, code ranges), the bare names
given to tod_lift_rename() in CMakeLists.txt, and the lifter's --hook / --code-end notes.
Data addresses are left alone (they are the same). Bare hex in comments (e.g. "645C48") and the
docs/ and tools/analysis/ notes keep the PAL values.

    python tools/retarget_us.py            apply (refuses to run twice: looks for BCUS98127 in iso.cpp)
    python tools/retarget_us.py --dry      list what would change
    python tools/retarget_us.py --verify elf/EBOOT.ELF   check every mapped address in the US ELF
"""
import os
import re
import struct
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

# (first PAL address, last PAL address inclusive, shift)
ZONES = [
    (0x010000, 0x026BD0, 0x000),
    (0x0274F8, 0x38FD38, 0x030),
    (0x396CD0, 0x3B7AA8, 0x230),
    (0x3B8998, 0x59E3D8, 0x258),
    (0x5A6E28, 0x5AC298, 0x260),
    (0x5AD700, 0x83C3C8, 0x280),
]
TEXT_START = 0x10280

# 0x literals in the port that are guest code addresses. F = function start, R = return address
# (the instruction before it is a bl/bctrl), I = some other place inside code (range bound, comment).
ADDRS = {
    # Lua natives replaced or watched (tod_settings_menu.cpp)
    0x2B960: "F", 0x2C848: "F", 0x2F778: "F", 0x30810: "F", 0x337A8: "F", 0x33E38: "F", 0x33F10: "F",
    0x39CA10: "F", 0x39D400: "F",
    # tod_fntrace hooks (main.cpp) and function references
    0x24F4D8: "F", 0x2500F8: "F", 0x2511F8: "F", 0x263120: "F", 0x26D000: "F", 0x28BD60: "F", 0x28D4E8: "F",
    0x48DA58: "F", 0x4891E0: "F", 0x505558: "F", 0x5A78F8: "F", 0x5AC298: "F",
    0x5AD700: "F", 0x5AD7A8: "F", 0x5ADB78: "F", 0x5ADBF8: "F", 0x5ADC70: "F", 0x5ADCB8: "F", 0x5ADD00: "F",
    0x5AE0A8: "F", 0x5AE1C0: "F", 0x5AE558: "F", 0x5AE798: "F", 0x5AEBE8: "F", 0x5AED20: "F", 0x5AF170: "F",
    0x5AF320: "F", 0x5AF458: "F", 0x5B4B10: "F", 0x5E5C08: "F", 0x5E8A78: "F", 0x5E9150: "F", 0x5F4198: "F",
    0x65B468: "F", 0x65CA80: "F", 0x69B590: "F", 0x6F17EC: "F", 0x695780: "F", 0x6C74B8: "F",
    # timeline scopes (patch_ppu_timeline.py, timeline_analyze.py)
    0x2F8AE8: "F", 0x48D980: "F", 0x4A2920: "F", 0x4A3038: "F", 0x4A3288: "F", 0x4A3BF8: "F", 0x4A3E20: "F",
    0x4A52B0: "F", 0x501980: "F", 0x51FB68: "F", 0x51FBD8: "F", 0x534EC0: "F", 0x557C68: "F", 0x5CDAC8: "F",
    0x5F00C0: "F", 0x5F0D78: "F", 0x614FF0: "F", 0x63DBD8: "F", 0x63DCE8: "F", 0x63DEF0: "F", 0x7E5828: "F",
    # Lua error handling (lua_eh.cpp, lift_ppu.ps1 --hook)
    0x671A28: "F", 0x671AB8: "F", 0x826790: "F", 0x8268B4: "F", 0x59DBB8: "F", 0x59E3D8: "F",
    0x7E3D20: "F",
    # return addresses
    0x1E4D24: "R", 0x226008: "R", 0x226020: "R", 0x48C0A8: "R", 0x5BD1C8: "R",
    0x6292F4: "R", 0x629530: "R", 0x671A90: "R", 0x671B14: "R", 0x6F1BA0: "R", 0x7E3DE4: "R",
    # other code places
    0x48975C: "I", 0x4897F8: "I",   # combat_log.cpp comment: the two bl sites (to func_00492E68) in func_004891E0
    0x23EE58: "I", 0x3B95B8: "I", 0x48A000: "I", 0x48DB58: "I", 0x49DAC8: "I", 0x5056E8: "I", 0x616C3C: "I",
    0x61724C: "I", 0x671B1C: "I", 0x7E3DE0: "I",
    0x500000: "I", 0x510000: "I", 0x692000: "I", 0x693000: "I",   # sys_timer.c coarse lr buckets
}
# Verified one by one where the zone rule cannot be used (inside a changed function's range).
OVERRIDES = {}
# func_ names that are not function starts in the US ELF either way (named in comments only).
VERIFY_SKIP = {
    0x2CE21C: "diff_lock.cpp comment: the play clock code, reached by a branch (US 0x2CE24C follows a 'b')",
}

# Files of the port (all func_ names >= 0x10280 in them are PPU functions).
PORT_FILES = [
    "CMakeLists.txt",
    "src/main.cpp", "src/input/tod_bot.cpp", "src/input/tod_cheat.cpp", "src/input/tod_dualsense.cpp",
    "src/kernel/edgezlib_native.cpp", "src/patches/sixaxis_default.cpp", "src/patches/level_streams.cpp",
    "src/stubs/armor_look.cpp", "src/stubs/aspect_hor.cpp", "src/stubs/coll_sync.cpp", "src/stubs/combat_log.cpp",
    "src/stubs/decrypt_fps.cpp", "src/stubs/diff_lock.cpp", "src/stubs/lua_eh.cpp", "src/stubs/tod_zurkon.cpp",
    "src/stubs/ui_sync.cpp", "src/stubs/ui_xform.cpp", "src/ui/tod_overlay.cpp", "src/ui/tod_settings_menu.cpp",
    "tools/armor_look_ppu_patch.cmake", "tools/aspect_proj_ppu_patch.cmake", "tools/coll_sync_ppu_patch.cmake",
    "tools/combat_log_ppu_patch.cmake", "tools/ui_copy_ppu_patch.cmake", "tools/ui_xform_ppu_patch.cmake",
    "tools/patch_ppu_timeline.py", "tools/timeline_analyze.py", "tools/patch_ppu_hints.py", "tools/lift_ppu.ps1",
]
# Files of the ps3recomp submodule with ToD code: only these func_ names are renamed there
# (the runtime also carries other games' function names).
RUNTIME_FILES = [
    "ps3recomp/runtime/spu/anim_hle.c", "ps3recomp/runtime/spu/spu_channels.c", "ps3recomp/runtime/spu/spu_raw.c",
    "ps3recomp/runtime/spu/spu_coll_ring.inc", "ps3recomp/runtime/spu/spu_coll_sync.c",
    "ps3recomp/runtime/syscalls/sys_timer.c", "ps3recomp/runtime/syscalls/timeline.c",
    "ps3recomp/libs/system/cellSaveData.c", "ps3recomp/libs/video/cellGcmSys.c",
]
RUNTIME_FUNCS = {0x48DA58, 0x4A3288, 0x505558, 0x5AC298, 0x692D40, 0x7E5828}


def pal2us(a):
    if a in OVERRIDES:
        return OVERRIDES[a]
    for lo, hi, s in ZONES:
        if lo <= a <= hi:
            return a + s
    raise ValueError("0x%X lies where the US EBOOT changed (no rule): check it by hand and add it to OVERRIDES" % a)


FUNC_RE = re.compile(r"\bfunc_([0-9A-Fa-f]{8})(?=\b|_)")
LIT_RE = re.compile(r"(?<![\w])0x([0-9A-Fa-f]{5,8})(?=[uUlL]*\b)")
RENAME_RE = re.compile(r"(tod_lift_rename\([^\n]*?\s)(00[0-9A-Fa-f]{6})(\s)")
# Hook macros that paste a bare address into func_<addr> (src/stubs/combat_log.cpp TOD_TY_SUB).
# Missed by the first run (2026-12-11, found at link time: func_00252588 defined twice); the four
# lines were fixed by hand, and the pattern is here so --verify checks them.
MACRO_RE = re.compile(r"(\bTOD_TY_SUB\()([0-9A-Fa-f]{8})(\))")


def fmt_like(old, new):
    w = len(old)
    s = ("%0" + str(w) + "X") % new
    if old.lower() == old and any(c in "abcdef" for c in old):
        s = s.lower()
    return s


def convert(text, runtime):
    n = 0

    def f_sub(m):
        nonlocal n
        v = int(m.group(1), 16)
        if v < TEXT_START or (runtime and v not in RUNTIME_FUNCS):
            return m.group(0)
        n += 1
        return "func_" + fmt_like(m.group(1), pal2us(v))

    def l_sub(m):
        nonlocal n
        v = int(m.group(1), 16)
        if v not in ADDRS:
            return m.group(0)
        n += 1
        return "0x" + fmt_like(m.group(1), pal2us(v))

    def r_sub(m):
        nonlocal n
        n += 1
        return m.group(1) + fmt_like(m.group(2), pal2us(int(m.group(2), 16))) + m.group(3)

    text = FUNC_RE.sub(f_sub, text)
    text = LIT_RE.sub(l_sub, text)
    text = RENAME_RE.sub(r_sub, text)
    text = MACRO_RE.sub(r_sub, text)
    return text, n


def apply(dry):
    iso = open(os.path.join(ROOT, "src/install/iso.cpp"), encoding="utf-8").read()
    if "BCUS98127" in iso and not dry:
        sys.exit("retarget_us: this tree is already on BCUS98127 (src/install/iso.cpp); not applying twice")
    total = 0
    for rel, runtime in [(p, False) for p in PORT_FILES] + [(p, True) for p in RUNTIME_FILES]:
        path = os.path.join(ROOT, rel)
        if not os.path.exists(path):
            print("  missing:", rel)
            continue
        raw = open(path, "rb").read()
        text = raw.decode("utf-8")
        new, n = convert(text, runtime)
        if n:
            print("  %-48s %4d" % (rel, n))
            total += n
            if not dry:
                open(path, "wb").write(new.encode("utf-8"))
    # lift_ppu.ps1 / elf_code_end.py notes: the PAL text end and code end
    print("total", total, "(dry run)" if dry else "")


def verify(elf):
    d = open(elf, "rb").read()
    segs = []
    phoff = struct.unpack_from(">Q", d, 0x20)[0]
    for i in range(struct.unpack_from(">H", d, 0x38)[0]):
        t, fl, off, va, pa, fs = struct.unpack_from(">IIQQQQ", d, phoff + i * 0x38)
        if t == 1 and fs:
            segs.append((va, off, fs))

    def u32(va):
        for v, o, s in segs:
            if v <= va < v + s:
                return struct.unpack_from(">I", d, o + va - v)[0]
        raise KeyError(hex(va))

    text_end = 0x839628
    starts = {u32(0x859408 + 8 * i) for i in range(0x2EB30 // 8)}
    for va in range(TEXT_START, text_end, 4):
        w = u32(va)
        if (w >> 26) == 18 and (w & 3) == 1:
            li = w & 0x03FFFFFC
            if li & 0x02000000:
                li -= 0x04000000
            starts.add((va + li) & 0xFFFFFFFF)
    bad = 0
    # every func_ name in the port files and every F/R address
    names = set()
    for rel in PORT_FILES:
        p = os.path.join(ROOT, rel)
        if os.path.exists(p):
            names |= {int(m.group(1), 16) for m in FUNC_RE.finditer(open(p, encoding="utf-8").read())}
            for m in RENAME_RE.finditer(open(p, encoding="utf-8").read()):
                names.add(int(m.group(2), 16))
            for m in MACRO_RE.finditer(open(p, encoding="utf-8").read()):
                names.add(int(m.group(2), 16))
    applied = "BCUS98127" in open(os.path.join(ROOT, "src/install/iso.cpp"), encoding="utf-8").read()
    for a in sorted(x for x in names if x >= TEXT_START):
        u = a if applied else pal2us(a)
        if u not in starts and a not in VERIFY_SKIP and u not in {pal2us(k) for k in VERIFY_SKIP}:
            print("  func_%08X -> %08X: not a function start in the US ELF" % (a, u)); bad += 1
    for a, k in sorted(ADDRS.items()):
        u = pal2us(a)
        if k == "F" and u not in starts:
            print("  0x%X -> 0x%X: not a function start" % (a, u)); bad += 1
        if k == "R":
            w = u32(u - 4)
            if not (((w >> 26) == 18 and (w & 3) == 1) or w == 0x4E800421):
                print("  0x%X -> 0x%X: no bl/bctrl before it (%08X)" % (a, u, w)); bad += 1
    print("verify:", "OK" if not bad else "%d problem(s)" % bad, "(%d names, %d addresses)" % (len(names), len(ADDRS)))
    return bad


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[:1] == ["--verify"]:
        sys.exit(1 if verify(a[1] if len(a) > 1 else os.path.join(ROOT, "elf", "EBOOT.ELF")) else 0)
    apply("--dry" in a)
