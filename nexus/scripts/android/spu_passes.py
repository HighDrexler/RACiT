#!/usr/bin/env python3
"""The arm64 speed passes over the lifted SPU jobs: python -I spu_passes.py [--source DIR] [--regcache LIST] [--no-passes] [--no-native]

out/spu_src (rac-nexus/game/spu as it came, make it a fresh copy after every new lift) -> game/spu:
  1. spu_fast.py   block-to-block jumps as tail calls, a computed jump to the function's own start as a loop
  2. spu_fast2.py  one-table byte shuffles, loops the compiler can work on (their odd entries in a cold copy)
  3. native        the loops of NATIVE below call game/spu_native.c first, the lifted code runs if it returns 0
  4. --regcache    the SPU registers of the named functions in locals, by what is live and what is dirty
                   (tools/ps3recomp/tools/spu_regcache_live.py; every function it changes is checked again by the tool
                   itself). "module:function" lines; default scripts/android/spu_regcache.txt, chosen by spu_pick.py with
                   real run counts; "all" for every function it can take
The passes come from A Crack in Time's Android version, where 1 and 2 are measured on the Thor. Every module is worked on in
a temporary folder and written only when it changed, so a build recompiles no more than it must. --no-passes: the plain copy.
"""
import importlib.util
import os
import re
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))


def load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(HERE, name + ".py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


# module -> function -> (its name in game/spu_native.c, its number there)
NATIVE = {"job_C7CA00": {"job_C7CA00_spu_func_00000120": ("xform", 0), "job_C7CA00_spu_func_000003C0": ("cull", 1)},
          "spu_0001_at_00D13000": {"spu_0001_at_00D13000_spu_func_0000F708": ("ddiv", None)}}
# Not a loop of its own (None above): the function's lifted text begins like this.
NATIVE_BODY = {"ddiv": """        /* branch hint (ignored) */;
        spu_ls_write128(ctx, ctx->gpr[1]._u32[0] + 0x10, ctx->gpr[0]);
        spu_ls_write128(ctx, ctx->gpr[1]._u32[0] + -0x10, ctx->gpr[80]);
        spu_ls_write128(ctx, ctx->gpr[1]._u32[0] + -0x20, ctx->gpr[81]);
        spu_ls_write128(ctx, ctx->gpr[1]._u32[0] + -0x30, ctx->gpr[82]);
        spu_ls_write128(ctx, ctx->gpr[1]._u32[0] + -0x40, ctx->gpr[126]);
        ctx->gpr[9] = spu_ila(0xF728);
"""}
NATIVE_DECL = """int nexus_spu_native_%s(spu_context* ctx);   /* game/spu_native.c */
"""
NATIVE_AFTER = """#if defined(__ANDROID__)
#define NEXUS_SPU_NATIVE_AFTER(ctx, k) ((void)0)
#else
void nexus_spu_native_after(spu_context* ctx, int which);
#define NEXUS_SPU_NATIVE_AFTER(ctx, k) nexus_spu_native_after(ctx, k)
#endif
"""


def native(path, funcs):
    s = open(path, "rb").read().decode("utf-8", "surrogateescape").replace("\r\n", "\n")
    for f, (nm, k) in funcs.items():
        head = "void %s(spu_context* SPU_RESTRICT ctx) {\n" % f
        i = s.index("\n" + head) + 1 + len(head)
        j = s.index("\n}\n", i) + 1
        body = s[i:j]
        if k is None:
            if not body.startswith(NATIVE_BODY[nm]):
                raise SystemExit("spu_passes: %s is not the function the native version was written for" % f)
            s = s[:i] + "    if (nexus_spu_native_%s(ctx)) SPU_RET(ctx);\n" % nm + s[i:]
            continue
        if not re.fullmatch(r"\s*\w+_spu_region_\w+\(ctx, 0x[0-9A-F]+u\);\n", body):
            raise SystemExit("%s: not the plain entry of a region any more" % f)
        s = s[:i] + "    if (nexus_spu_native_%s(ctx)) SPU_RET(ctx);\n%s    NEXUS_SPU_NATIVE_AFTER(ctx, %d);\n" % (nm, body, k) + s[j:]
    at = s.index('#include "spu_helpers.h"\n') + len('#include "spu_helpers.h"\n')
    s = s[:at] + NATIVE_AFTER + "".join(NATIVE_DECL % nm for nm, k in funcs.values()) + s[at:]
    open(path, "wb").write(s.encode("utf-8", "surrogateescape"))
    return len(funcs)


SIG = re.compile(r"^(?:static )?void (\w+_spu_(?:func|region)_\w+)\(spu_context\* SPU_RESTRICT ctx(?:, uint32_t entry)?\) \{$")


def cache(path, only, live):
    """the live register cache on the functions of only (None: all): -> names taken, names refused"""
    L = open(path, "rb").read().decode("utf-8", "surrogateescape").replace("\r\n", "\n").split("\n")
    out, taken, refused, i = [], [], [], 0
    while i < len(L):
        m = SIG.match(L[i])
        if not m or (only is not None and m.group(1) not in only):
            out.append(L[i])
            i += 1
            continue
        j = L.index("}", i)
        body, head = L[i + 1:j], []
        if body and body[0].strip().startswith("switch (entry)"):
            k = body.index("    }") + 1
            head, body = body[:k], body[k:]
        r = live.transform(head, body)
        if r is None:
            refused.append(m.group(1))
            out += L[i:j + 1]
        else:
            live.check(*r)
            taken.append(m.group(1))
            out += [L[i], *r[0], *r[1], *r[2], "}"]
        i = j + 1
    if taken:
        open(path, "wb").write(("/* spu_passes: live register cache */\n" + "\n".join(out)).encode("utf-8", "surrogateescape"))
    return taken, refused


def opt(a, name, dflt):
    if name in a:
        i = a.index(name)
        v = a[i + 1]
        del a[i:i + 2]
        return v
    return dflt


def main():
    a = sys.argv[1:]
    src = opt(a, "--source", ROOT + "/out/spu_src")
    dst = opt(a, "--out", ROOT + "/game/spu")
    lst = opt(a, "--regcache", HERE + "/spu_regcache.txt")
    plain = "--no-passes" in a
    nonative = plain or "--no-native" in a
    f1, f2 = load("spu_fast"), load("spu_fast2")
    want = {}
    if not plain and lst != "all" and os.path.exists(lst):
        for ln in open(lst, encoding="utf-8"):
            ln = ln.split("#")[0].strip()
            if ln:
                m, f = ln.split(":")
                want.setdefault(m, set()).add(f)
    spec = importlib.util.spec_from_file_location("live", ROOT + "/tools/ps3recomp/tools/spu_regcache_live.py")
    live = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(live)
    ref = nat = 0
    t, n, wrote = [0] * 7, 0, 0
    tmp = dst.rstrip("/\\") + "_tmp.c"
    for m in sorted(os.listdir(src)):
        d = os.path.join(src, m)
        for f in (os.listdir(d) if os.path.isdir(d) else [""]):
            p, q = os.path.join(src, m, f).rstrip("\\/"), os.path.join(dst, m, f).rstrip("\\/")
            if f == "spu_recomp.c" and not plain:
                n += 1
                shutil.copyfile(p, tmp)
                r = f1.module(tmp, set(), None)
                r2 = f2.module(tmp, False)
                if want.get(m) or lst == "all":
                    k, no = cache(tmp, want.get(m), live)
                    r = (r[0], r[1], len(k))
                    ref += len(no)
                if m in NATIVE and not nonative:
                    nat += native(tmp, NATIVE[m])
                for k in range(3):
                    t[k] += r[k]
                for k in range(4):
                    t[3 + k] += r2[k]
                p = tmp
            d = open(p, "rb").read()
            if not os.path.exists(q) or open(q, "rb").read() != d:
                os.makedirs(os.path.dirname(q), exist_ok=True)
                open(q, "wb").write(d)
                wrote += 1
    if os.path.exists(tmp):
        os.remove(tmp)
    print("%d modules, %d files written: %d tail calls, %d self-loops, %d register caches, %d regions split (%d entries, %d "
          "lines), %d one-table shuffles, %d loops with a native version" % (n, wrote, *t, nat))
    left = ref if lst == "all" else sum(len(v) for v in want.values()) - t[2]
    if left:
        print("%d functions did not get the cache" % left)


if __name__ == "__main__":
    main()
