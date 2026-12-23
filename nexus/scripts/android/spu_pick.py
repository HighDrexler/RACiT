#!/usr/bin/env python3
"""Chooses the functions that get the register cache: python -I spu_pick.py <plain.json> <all.json> [gain %, default 4]

Both reports are arm64_cost.py's: the SPU modules without the cache, and with "spu_passes.py --out out/spu_rc --regcache all"
(arm64_cost.py --srcdir game/spu=out/spu_rc). A function is taken when the cache makes it run at least that many per cent
fewer instructions, and it runs enough of them to matter. Memory traffic counts double: what the cache removes are stores
and loads of ctx->gpr, dearer than their number. Writes spu_regcache.txt; count again with that list before keeping it."""
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def cost(v):
    return v[1] + sum(v[3].get(k, 0) for k in ("load", "store", "stack load", "stack store"))


def main():
    a, b = (json.load(open(p)) for p in sys.argv[1:3])
    gain = float(sys.argv[3]) if len(sys.argv) > 3 else 4.0
    rows = []
    for k in a:
        m = re.match(r"game/spu/([^/]+)/spu_recomp\.c;(\w+_spu_(?:func|region)_\w+)$", k)
        if not m or k not in b or b[k][0] < 0.98 * a[k][0] or b[k][0] > 1.02 * a[k][0]:
            continue                                     # inlined differently: the two counts are not of the same work
        x, y = cost(a[k]), cost(b[k])
        if x > 2e7 and y < x * (1 - gain / 100):
            rows.append((x - y, m.group(1), m.group(2)))
    rows.sort(reverse=True)
    with open(HERE + "/spu_regcache.txt", "w", newline="\n") as f:
        f.write("# spu_pick.py: functions with their SPU registers in locals (million instructions + memory accesses saved in the training)\n")
        for s, m, n in rows:
            f.write("%s:%s  # %.0f\n" % (m, n, s / 1e6))
    print("%d functions, %.1f G" % (len(rows), sum(r[0] for r in rows) / 1e9))


if __name__ == "__main__":
    main()
