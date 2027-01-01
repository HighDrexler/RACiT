package com.racacit.recomp;

import java.io.IOException;

/**
 * Turns one release's decrypted EBOOT.elf into another's with a patch made by scripts/make_elf_patch.py of the Windows
 * tree (the format is described there; its launcher's elf_patch.h does the same). For a game whose discs carry two
 * near-identical programs: one library then plays both, always running the program it was lifted from. Every number in
 * the patch is checked before it is used; the caller checks the SHA-256 of what comes out.
 */
final class ElfPatch {
    private static final int HEAD = 76, MAX = 64 << 20;
    private final byte[] p;
    private int q = HEAD;
    final String from, to;   /* SHA-256, lowercase hex */
    final int size;          /* of the program it makes */

    ElfPatch(byte[] patch) throws IOException {
        p = patch;
        if (p.length < HEAD || !new String(p, 0, 8, java.nio.charset.StandardCharsets.US_ASCII).equals("RACITEP1")) throw new IOException("it is not a program patch");
        from = hex(p, 8, 32); to = hex(p, 40, 32); size = Store.le32(p, 72);
        if (size <= 0 || size > MAX) throw new IOException("it is not a program patch");
    }

    static String hex(byte[] b, int o, int n) {
        StringBuilder s = new StringBuilder(2 * n);
        for (int i = o; i < o + n; i++) s.append("0123456789abcdef".charAt(b[i] >> 4 & 15)).append("0123456789abcdef".charAt(b[i] & 15));
        return s.toString();
    }

    private long num() throws IOException {
        long v = 0;
        for (int k = 0; k < 35 && q < p.length; k += 7) {
            int c = p[q++];
            v |= (long) (c & 127) << k;
            if (c >= 0) return v;
        }
        throw new IOException("it is damaged");
    }

    /** Copies from the old program, then a run of bytes added to it, until the new one is whole. */
    byte[] apply(byte[] old) throws IOException {
        byte[] out = new byte[size];
        int done = 0;
        long shift = 0;
        q = HEAD;
        while (done < size) {
            long n = num(), z = num(), m = num();
            shift += (z & 1) != 0 ? -((z + 1) >> 1) : z >> 1;
            long at = done + shift;
            if (n + m == 0 || n + m > size - done || m > p.length - q || (n != 0 && (at < 0 || at > old.length || n > old.length - at)))
                throw new IOException("it is damaged");
            if (n != 0) System.arraycopy(old, (int) at, out, done, (int) n);
            done += (int) n;
            for (long f = at + n; m > 0; m--, f++) out[done++] = (byte) (p[q++] + (f >= 0 && f < old.length ? old[(int) f] : 0));
        }
        if (q != p.length) throw new IOException("it is damaged");
        return out;
    }
}
