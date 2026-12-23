"""Symbolise the [stall-host] lines of a run log with llvm-symbolizer (exe RVAs -> function names).
usage: python -I stallsym.py LOG EXE"""
import re, subprocess, sys
log, exe = sys.argv[1], sys.argv[2]
SYM = r"C:\msvc\llvm_x\LLVM\bin\llvm-symbolizer.exe"
BASE = 0x140000000
lines = [l.rstrip("\n") for l in open(log, errors="replace") if l.startswith(("[stall", "[STALL", "[CHAIN"))]
rvas = set()
for l in lines:
    if l.startswith("[stall-host]"):
        for m in re.finditer(r"exe\+([0-9A-F]+)", l): rvas.add(int(m.group(1), 16))
        tail = l.split(":", 2)[-1]
        for m in re.finditer(r"(?<![+\w])([0-9A-F]{4,8})(?![\w+])", tail): rvas.add(int(m.group(1), 16))
rvas = sorted(rvas)
names = {}
if rvas:
    inp = "\n".join("0x%x" % (BASE + r) for r in rvas) + "\n"
    out = subprocess.run([SYM, "--obj=" + exe, "--functions=short", "--no-inlines", "--relative-address"] if False else
                         [SYM, "--obj=" + exe, "--functions=short", "--no-inlines"], input=inp, capture_output=True, text=True).stdout
    blocks = [b for b in out.split("\n\n") if b.strip()]
    for r, b in zip(rvas, blocks):
        names[r] = b.splitlines()[0]
for l in lines:
    if not l.startswith("[stall-host]"):
        print(l[:300]); continue
    head, _, tail = l.partition(": ")
    rip = re.search(r"exe\+([0-9A-F]+)", tail)
    frames = [int(m.group(1), 16) for m in re.finditer(r"(?<![+\w])([0-9A-F]{4,8})(?![\w+])", tail.split(" ", 1)[1] if " " in tail else "")]
    chain = ([names.get(int(rip.group(1), 16), "?")] if rip else [tail.split(" ")[0]]) + [names.get(f, "%X" % f) for f in frames[:8]]
    print(head + ": " + " < ".join(chain))
