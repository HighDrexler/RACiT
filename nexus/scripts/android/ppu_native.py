"""Native versions of lifted game code (a step of arm64_lift.py).

WHOLE   a function that game/ppu_native.cpp does in one go when its arguments allow it (plain memory, no overlap); the
        lifted body stays beside it for the rest, and the Windows test build can run both and compare
        (NEXUS_PPU_NATIVE_CHECK=1).
SKIP    a search loop that looks at one bit or one word a pass: a line at its head moves the loop's own counters to the next
        pass that does something, and the lifted code goes on from there. Nothing else changes: what the loop finds, writes
        or leaves in its registers is still the lifted code's work.
Every piece of text is matched exactly and must be there once: a new lift that differs stops the run.
Addresses are Into the Nexus's (BCES01949 1.00); nothing here comes from another game.
"""

DECL = "extern \"C\" int nexus_ppu_native_%s(ppu_context* ctx);   /* game/ppu_native.cpp */\n"
AFTER = ("#if defined(__ANDROID__)\n#define NEXUS_PPU_NATIVE_AFTER(ctx, k) ((void)0)\n#else\n"
         "extern \"C\" void nexus_ppu_native_after(ppu_context* ctx, int which);\n"
         "#define NEXUS_PPU_NATIVE_AFTER(ctx, k) nexus_ppu_native_after(ctx, k)\n#endif\n")
WHOLE = {
    "func_009FDD10": ("memcpy", 0),      # the C library's memcpy(r3, r4, r5): 7 % of all lifted instructions
    "func_00588180": ("copy64", 1),      # copy r5 / 64 blocks of 64 bytes, both ends 16-aligned
}
SKIP = {
    # the next voice in use from r4 on: a bit set of 192 in words, SCREAM's (r3 + 0x14)
    "func_00A8BEE0": [("        rctr_ = (uint32_t)rg_0;\n        goto loc_00A8BF54;\n",
                       "        rctr_ = (uint32_t)rg_0;\n"
                       "        while (rctr_ > 1) {   /* NEXUS-NATIVE: whole words of clear bits */\n"
                       "            const uint32_t i_ = (uint32_t)rg_4, w_ = (uint32_t)ppu_brd32(rg_3 + (uint64_t)((i_ >> 5) * 4), 0x14) >> (i_ & 31);\n"
                       "            uint32_t k_ = w_ ? (uint32_t)__builtin_ctz(w_) : 32 - (i_ & 31);\n"
                       "            if (!k_) break;\n"
                       "            if (k_ > rctr_ - 1) k_ = rctr_ - 1;\n"
                       "            rg_4 += k_; rctr_ -= k_;\n"
                       "        }\n"
                       "        goto loc_00A8BF54;\n")],
    # is r31 in the table of 0x4000 pointers, and which slot is free
    "func_00504E3C": [("loc_00504E84:\n",
                       "loc_00504E84:\n"
                       "        if (!(rg_11 & 15) && rg_11 < 0x3FF0) {   /* NEXUS-NATIVE: sixteen at a time */\n"
                       "            const uint32_t k_ = nexus_ppu_native_find((uint32_t)rg_8 + (uint32_t)rg_9, (0x3FF0 - (uint32_t)rg_11) / 16, (uint32_t)rg_31, (int32_t)rg_7 == -1);\n"
                       "            rg_11 += 16 * k_; rg_9 += 64 * (uint64_t)k_;\n"
                       "        }\n"),
                      ("loc_00504F44:\n",
                       "loc_00504F44:\n"
                       "        if (!(rg_5 & 15) && rg_5 < 0x3FE0) {   /* NEXUS-NATIVE */\n"
                       "            const uint32_t k_ = nexus_ppu_native_find((uint32_t)rg_29 + (uint32_t)rg_6, (0x3FF0 - (uint32_t)rg_5) / 16, 0, 0);\n"
                       "            rg_5 += 16 * k_; rg_6 += 64 * (uint64_t)k_;\n"
                       "        }\n")],
    # the render thread: which light of 64 (r4) that a mask names casts a shadow
    "func_006C2410": [("loc_006C4130:\n",
                       "loc_006C4130:\n"
                       "        if (rg_4 < 63) {   /* NEXUS-NATIVE: to the mask's next bit */\n"
                       "            const uint64_t m_ = vm_read64(((uint64_t)ppu_brd32(rg_22, 0x47C) + rg_8)) >> rg_4;\n"
                       "            rg_4 = m_ ? rg_4 + (uint64_t)__builtin_ctzll(m_) : 63;\n"
                       "        }\n")],
}
SKIP_DECL = {"func_00504E3C": "extern \"C\" uint32_t nexus_ppu_native_find(uint32_t ea, uint32_t groups, uint32_t what, int zero_too);\n"}


def apply(out):
    """out: file name -> text, changed in place -> how many places"""
    n = 0
    for fn in list(WHOLE) + list(SKIP):
        head = "\nvoid %s(ppu_context* ctx) {" % fn
        at = [f for f, t in out.items() if f.endswith(".cpp") and head in t]
        if len(at) != 1 or out[at[0]].count(head) != 1:
            raise SystemExit("ppu_native: %s found in %d files" % (fn, len(at)))
        s = out[at[0]]
        i = s.index(head) + 1
        e = s.index("\n}\n", i) + 3
        body = s[i:e]
        if fn in WHOLE:
            nm, k = WHOLE[fn]
            body = ("static void %s_lifted(ppu_context* ctx) {" % fn + body[len(head) - 1:] + DECL % nm
                    + ("" if "define NEXUS_PPU_NATIVE_AFTER" in s else AFTER)
                    + "void %s(ppu_context* ctx) { if (nexus_ppu_native_%s(ctx)) return; %s_lifted(ctx); NEXUS_PPU_NATIVE_AFTER(ctx, %d); }\n" % (fn, nm, fn, k))
            n += 1
        else:
            for a, b in SKIP[fn]:
                if body.count(a) != 1:
                    raise SystemExit("ppu_native: %s: expected once, found %d times:\n%s" % (fn, body.count(a), a))
                body = body.replace(a, b)
                n += 1
            body = SKIP_DECL.get(fn, "") + body
        out[at[0]] = s[:i] + body + s[e:]
    return n
