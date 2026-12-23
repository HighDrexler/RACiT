"""tod.default.ini for the Android app (the launcher copies it to <files>/tod/data/tod.ini before the first start).

Made from the Windows template (../tod.ini), comments kept, with the values an Android device wants:
  RSX_SCALE 1 (720p), anti-aliasing off, anisotropic 4x  -- phone and handheld GPUs, the RACiT Android presets' level
  RSX_DISPLAY commented out                               -- the game always fills the screen on Android
Run: python -I make_default_ini.py <rac-tod tod.ini> <out tod.default.ini>
"""
import sys

HEADER = """# tod.ini -- Ratchet & Clank Future: Tools of Destruction on Android (RACiT app).
#
# Format: KEY = VALUE, one per line. '#' or ';' start a comment. A commented-out line = the default.
# The launcher's ToD Settings page and the game's own Options menu change this file; launch.env (written
# by the launcher before each start) wins over it. Window, VSync, ray tracing, DualSense and Discord
# rows below are Windows features and do nothing here.
"""

CHANGES = {
    "RSX_DISPLAY = borderless": "# RSX_DISPLAY = borderless",
    "RSX_SCALE = 1.5": "RSX_SCALE = 1",
    "RSX_AA = msaa4": "RSX_AA = off",
    "# RSX_ANISO = 16": "RSX_ANISO = 4",
}

def main(src, dst):
    text = open(src, encoding="utf-8").read().replace("\r\n", "\n")
    lines = text.split("\n")
    # the Windows header: the comment block before the first blank line
    first_blank = lines.index("")
    out, seen = [], set()
    for l in lines[first_blank:]:
        k = l.strip()
        if k in CHANGES:
            out.append(CHANGES[k]); seen.add(k)
        else:
            out.append(l)
    missing = set(CHANGES) - seen
    if missing:
        sys.exit("not found in the template: " + ", ".join(sorted(missing)))
    body = HEADER + "\n".join(out)
    if not body.endswith("\n"):
        body += "\n"
    open(dst, "w", encoding="utf-8", newline="\n").write(body)
    print(f"{dst}: {len(body.splitlines())} lines")

if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
