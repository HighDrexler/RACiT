"""spu_ddiv_cut.py <spu_0001's spu_recomp.c> <out.h>: the lifted double division and what it calls, for spu_ddiv_test.c"""
import re
import sys
s = open(sys.argv[1], encoding="utf-8").read().replace("\r\n", "\n")
fn = {m.group(1): m.group(0) for m in re.finditer(r"^(?:static )?void (\w+_spu_(?:func|region)_\w+)\(spu_context\* SPU_RESTRICT ctx(?:, uint32_t entry)?\) \{\n.*?\n\}\n", s, re.S | re.M)}
root = "spu_0001_at_00D13000_spu_func_0000F708"
want, todo = [], [root]
while todo:
    f = todo.pop()
    if f in want or f not in fn:
        continue
    want.append(f)
    todo += re.findall(r"\b(\w+_spu_(?:func|region)_\w+)\b", fn[f])
head = "".join("%s;\n" % fn[f].split(" {\n")[0] for f in want)
open(sys.argv[2], "w").write(head + "".join(fn[f] for f in want) + "#define lifted_ddiv " + root + "\n")
print(len(want), "functions")
